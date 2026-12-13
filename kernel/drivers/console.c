/* console.c — VGA 文本控制台（80x25，滚屏 + 滚屏回看 + 硬件光标）
 *
 * 屏幕上是"最后 25 行"，被滚出去的行以前直接丢掉了。现在留一份 **128 行**的
 * 历史环：PageUp/PageDown 可以往回翻，任何新输出都会自动跳回实时视图。
 *
 * 实现上刻意分两层：
 *   shadow[25][80]   屏幕上那 25 行的影子（每写一个字符同时更新它和显存）
 *   history[128][80] 已经滚出屏幕的行（环形）
 *
 * 于是"实时视图" = 把 shadow 拷到显存；"往回 k 行" = 把 history 的尾巴 + shadow
 * 的开头拼成 25 行再拷过去。不需要重新打印任何东西，也不用为回看改动上层。
 *
 * 回看时第 25 行会画一条状态条（反色），否则用户不知道自己不在实时视图里。
 */
#include "console.h"
#include "io.h"
#include "string.h"

#define VGA_WIDTH   80
#define VGA_HEIGHT  25
#define VGA_MEMORY  ((volatile uint16_t *)0xB8000)

#define SCROLLBACK_LINES  256          /* 40 KiB 的 .bss：约 10 屏 */
#define SCROLLBACK_MAX    256

#define CRTC_INDEX_PORT 0x3D4
#define CRTC_DATA_PORT  0x3D5

static uint8_t cursor_row;
static uint8_t cursor_col;
static uint8_t text_attr;

static uint16_t shadow[VGA_HEIGHT * VGA_WIDTH];
static uint16_t history[SCROLLBACK_LINES * VGA_WIDTH];
static uint32_t history_total;         /* 曾经滚出去多少行（环形取模用） */
static int32_t  view_offset;           /* 0 = 实时；>0 = 往回看 view_offset 行 */
static uint32_t new_lines;             /* 回看期间又产生了多少行输出 */

static uint16_t make_cell(char ch, uint8_t attr)
{
    return (uint16_t)((uint8_t)ch | ((uint16_t)attr << 8));
}

static void set_cursor_visible(int visible)
{
    outb(CRTC_INDEX_PORT, 0x0A);
    outb(CRTC_DATA_PORT, visible ? 0x0D : 0x20);
}

static void update_hardware_cursor(void)
{
    uint16_t position;

    if (view_offset != 0) {
        /* 回看时把光标停在状态条上，并且藏起来 */
        position = (uint16_t)((VGA_HEIGHT - 1) * VGA_WIDTH);
        set_cursor_visible(0);
    } else {
        position = (uint16_t)(cursor_row * VGA_WIDTH + cursor_col);
        set_cursor_visible(1);
    }
    outb(CRTC_INDEX_PORT, 0x0F);
    outb(CRTC_DATA_PORT, (uint8_t)(position & 0xFF));
    outb(CRTC_INDEX_PORT, 0x0E);
    outb(CRTC_DATA_PORT, (uint8_t)((position >> 8) & 0xFF));
}

static void blit_shadow(void)
{
    volatile uint16_t *video = VGA_MEMORY;

    for (uint32_t i = 0; i < (uint32_t)VGA_WIDTH * VGA_HEIGHT; i++) {
        video[i] = shadow[i];
    }
}

/* 一行文字直接画进显存（不进 shadow）：回看时的状态条用，回到实时视图就没了 */
static void draw_status_line(const char *text)
{
    volatile uint16_t *video = VGA_MEMORY;
    const uint16_t attr = (uint16_t)((VGA_LIGHT_GREY << 4) | VGA_BLACK);
    uint32_t i = 0;

    for (; i < VGA_WIDTH && text[i] != '\0'; i++) {
        video[(uint32_t)(VGA_HEIGHT - 1) * VGA_WIDTH + i] = make_cell(text[i], (uint8_t)attr);
    }
    for (; i < VGA_WIDTH; i++) {
        video[(uint32_t)(VGA_HEIGHT - 1) * VGA_WIDTH + i] = make_cell(' ', (uint8_t)attr);
    }
}

/* 把 k 行文字写进一个小缓冲（无 printf，免得递归进 console_putc） */
static void status_text(char *out, int32_t back)
{
    static const char prefix[] = "-- scrollback: ";
    static const char middle[] = " lines back, PgDn to return --";
    int at = 0;

    for (int i = 0; prefix[i] != '\0'; i++) {
        out[at++] = prefix[i];
    }
    char digits[12];
    int count = 0;
    do {
        digits[count++] = (char)('0' + back % 10);
        back /= 10;
    } while (back > 0 && count < 11);
    while (count > 0) {
        out[at++] = digits[--count];
    }
    for (int i = 0; middle[i] != '\0'; i++) {
        out[at++] = middle[i];
    }
    out[at] = '\0';
}

/* 回看期间有新输出时，状态条上追加 " (+N new)" */
static void status_append_new(char *out, uint32_t fresh)
{
    static const char prefix[] = " (+";
    static const char suffix[] = " new)";
    int at = (int)strlen(out);

    if (fresh == 0) {
        return;
    }
    for (int i = 0; prefix[i] != '\0'; i++) {
        out[at++] = prefix[i];
    }
    char digits[12];
    int count = 0;
    do {
        digits[count++] = (char)('0' + fresh % 10);
        fresh /= 10;
    } while (fresh > 0 && count < 11);
    while (count > 0) {
        out[at++] = digits[--count];
    }
    for (int i = 0; suffix[i] != '\0'; i++) {
        out[at++] = suffix[i];
    }
    out[at] = '\0';
}

/* 往回 k 行的那一屏：history 的尾巴 + shadow 的开头。
 *
 * 全局行号：history 是 [0, history_total)，shadow 接在后面。往回 k 行时
 * 第 row 行显示的是全局第 (history_total - k + row) 行。 */
static void render_view(void)
{
    volatile uint16_t *video = VGA_MEMORY;
    int32_t oldest = (int32_t)history_total - SCROLLBACK_LINES;

    if (view_offset == 0) {
        blit_shadow();
        update_hardware_cursor();
        return;
    }

    for (int row = 0; row < VGA_HEIGHT; row++) {
        int32_t global = (int32_t)history_total - view_offset + row;
        const uint16_t *source = 0;

        if (global >= (int32_t)history_total) {
            int32_t shadow_row = global - (int32_t)history_total;
            if (shadow_row >= 0 && shadow_row < VGA_HEIGHT) {
                source = &shadow[(uint32_t)shadow_row * VGA_WIDTH];
            }
        } else if (global >= 0 && global >= oldest) {
            source = &history[(uint32_t)global % SCROLLBACK_LINES * VGA_WIDTH];
        }

        for (int col = 0; col < VGA_WIDTH; col++) {
            video[(uint32_t)row * VGA_WIDTH + col] =
                (source != 0) ? source[col] : make_cell(' ', text_attr);
        }
    }

    char status[64];
    status_text(status, view_offset);
    status_append_new(status, new_lines);
    draw_status_line(status);
    update_hardware_cursor();
}

static int32_t history_available(void)
{
    return (int32_t)((history_total < SCROLLBACK_MAX) ? history_total : SCROLLBACK_MAX);
}

void console_scroll_view(int lines)
{
    view_offset += lines;
    if (view_offset < 0) {
        view_offset = 0;
    }
    if (view_offset > history_available()) {
        view_offset = history_available();
    }
    if (view_offset == 0) {
        new_lines = 0;
    }
    render_view();
}

void console_scroll_to_top(void)
{
    view_offset = history_available();
    render_view();
}

void console_scroll_to_bottom(void)
{
    view_offset = 0;
    new_lines = 0;
    render_view();
}

void console_view_reset(void)
{
    if (view_offset != 0 || new_lines != 0) {
        view_offset = 0;
        new_lines = 0;
        blit_shadow();
        update_hardware_cursor();
    }
}

/* 有输出就回到实时视图：用户敲的字符会立刻把画面拉回来 */
/* 输出**不**抢屏：回看时视图保持不动，只把新行记进历史并让状态条记一笔。
 * 真正的"回到实时视图"由键盘驱动在用户敲别的键时调 console_view_reset()。 */
static void keep_view_anchor(void)
{
    if (view_offset != 0) {
        int32_t maximum = history_available();

        view_offset++;
        if (view_offset > maximum) {
            view_offset = maximum;
        }
        new_lines++;
        /* 视图本身不用重画（内容没变），但状态条要更新出 "(+N new)" */
        render_view();
    }
}

static void scroll_one_line(void)
{
    /* 最上面一行进历史环 */
    for (int col = 0; col < VGA_WIDTH; col++) {
        history[(history_total % SCROLLBACK_LINES) * VGA_WIDTH + (uint32_t)col] =
            shadow[col];
    }
    history_total++;

    /* shadow 整体上移一行，最后一行清空 */
    for (uint32_t i = 0; i < (uint32_t)VGA_WIDTH * (VGA_HEIGHT - 1); i++) {
        shadow[i] = shadow[i + VGA_WIDTH];
    }
    for (uint32_t i = (uint32_t)VGA_WIDTH * (VGA_HEIGHT - 1);
         i < (uint32_t)VGA_WIDTH * VGA_HEIGHT; i++) {
        shadow[i] = make_cell(' ', text_attr);
    }
    keep_view_anchor();
    if (view_offset == 0) {
        blit_shadow();
    }
}

static void newline(void)
{
    cursor_col = 0;
    if (cursor_row + 1 >= VGA_HEIGHT) {
        scroll_one_line();
    } else {
        cursor_row++;
    }
}

void console_init(void)
{
    text_attr = (uint8_t)((VGA_BLACK << 4) | VGA_LIGHT_GREY);
    history_total = 0;
    view_offset = 0;
    console_clear();
}

void console_clear(void)
{
    for (uint32_t i = 0; i < (uint32_t)VGA_WIDTH * VGA_HEIGHT; i++) {
        shadow[i] = make_cell(' ', text_attr);
    }
    history_total = 0;
    view_offset = 0;
    new_lines = 0;
    cursor_row = 0;
    cursor_col = 0;
    blit_shadow();
    update_hardware_cursor();
}

void console_set_color(uint8_t fg, uint8_t bg)
{
    text_attr = (uint8_t)(((bg & 0x0F) << 4) | (fg & 0x0F));
}

void console_putc(char c)
{
    switch (c) {
    case '\n':
        newline();
        break;
    case '\r':
        cursor_col = 0;
        break;
    case '\b':
        if (cursor_col > 0) {
            cursor_col--;
            uint32_t at = (uint32_t)cursor_row * VGA_WIDTH + cursor_col;
            shadow[at] = make_cell(' ', text_attr);
            VGA_MEMORY[at] = shadow[at];
        }
        break;
    case '\t':
        do {
            console_putc(' ');
        } while (cursor_col % 4 != 0);
        return;
    default: {
        uint32_t at = (uint32_t)cursor_row * VGA_WIDTH + cursor_col;
        shadow[at] = make_cell(c, text_attr);
        VGA_MEMORY[at] = shadow[at];
        if (++cursor_col >= VGA_WIDTH) {
            newline();
        }
        break;
    }
    }
    update_hardware_cursor();
}

void console_write(const char *text)
{
    while (*text != '\0') {
        console_putc(*text++);
    }
}

/* 打一段文字再补空格到 width 列。列表、表格、help 都要它，所以放在这里而不是
 * 每个模块各写一份（以前 shell/proc/paging 各有一份一模一样的）。 */
void console_write_padded(const char *text, int width)
{
    int length = (int)strlen(text);

    console_write(text);
    int padding = (width > length) ? (width - length) : 1;
    for (int i = 0; i < padding; i++) {
        console_putc(' ');
    }
}

/* 以 base 进制输出无符号数，左侧用 fill 填充到 width 位 */
static void print_number(uint32_t value, uint32_t base, int width, char fill)
{
    char digits[32];
    int  count = 0;

    do {
        uint32_t digit = value % base;
        digits[count++] = (char)((digit < 10) ? ('0' + digit) : ('a' + digit - 10));
        value /= base;
    } while (value != 0);

    for (int i = count; i < width; i++) {
        console_putc(fill);
    }
    for (int i = count - 1; i >= 0; i--) {
        console_putc(digits[i]);
    }
}

void kprintf(const char *fmt, ...)
{
    __builtin_va_list args;
    __builtin_va_start(args, fmt);

    while (*fmt != '\0') {
        if (*fmt != '%') {
            console_putc(*fmt++);
            continue;
        }
        fmt++;                                  /* 跳过 '%' */
        if (*fmt == '\0') {
            console_putc('%');
            break;
        }

        char fill  = ' ';
        int  width = 0;
        if (*fmt == '0') {
            fill = '0';
            fmt++;
        }
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10 + (*fmt - '0');
            fmt++;
        }
        if (*fmt == '\0') {
            break;
        }

        switch (*fmt) {
        case 'c':
            console_putc((char)__builtin_va_arg(args, int));
            break;
        case 's': {
            const char *text = __builtin_va_arg(args, const char *);
            console_write((text != NULL) ? text : "(null)");
            break;
        }
        case 'd': {
            int value = __builtin_va_arg(args, int);
            if (value < 0) {
                console_putc('-');
                print_number((uint32_t)(-value), 10, width, fill);
            } else {
                print_number((uint32_t)value, 10, width, fill);
            }
            break;
        }
        case 'u':
            print_number(__builtin_va_arg(args, uint32_t), 10, width, fill);
            break;
        case 'x':
            print_number(__builtin_va_arg(args, uint32_t), 16, width, fill);
            break;
        case 'p':
            console_write("0x");
            print_number(__builtin_va_arg(args, uint32_t), 16, 8, '0');
            break;
        case '%':
            console_putc('%');
            break;
        default:
            console_putc('%');
            console_putc(*fmt);
            break;
        }
        fmt++;
    }

    __builtin_va_end(args);
}
