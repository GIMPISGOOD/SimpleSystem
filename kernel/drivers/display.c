/* display.c — 显示后端：VGA 文本 或 dispi framebuffer
 *
 * 只有两个概念：**字符单元**（u16：低字节字符 + 高字节属性）和**一屏 2000 个
 * 单元**。上层的 console 只管维护 shadow/history 并把这些单元交下来，不知道
 * 屏幕究竟是 25 行文本还是 3 MiB 像素。
 *
 * 像素后端把 8x16 字形画成 640x400，居中放在 1024x768 里（左边 192、上边 184）。
 * 两种后端都维护一份字符网格镜像 g_display_mirror（普通 .bss 符号）：VBE 模式下
 * 0xB8000 不再是普通内存，回归脚本改为从 build/layout.json 取镜像地址再用
 * `pmemsave` 读屏，换显示后端不必重写断言。
 */
#include "display.h"
#include "font.h"
#include "io.h"
#include "paging.h"
#include "string.h"
#include "vbe.h"

#define CRTC_INDEX_PORT 0x3D4
#define CRTC_DATA_PORT  0x3D5

#define DISPLAY_FB_BPP   32u
#define DISPLAY_FB_BYTES ((uint32_t)DISPLAY_FB_WIDTH * DISPLAY_FB_HEIGHT * (DISPLAY_FB_BPP / 8u))
#define DISPLAY_FB_PAGES (DISPLAY_FB_BYTES / PAGE_BYTES)

/* 静态断言：窗口高端的那 768 个槽位必须装得下 framebuffer */
typedef char display_lfb_fits_window[
    (DISPLAY_FB_PAGES <= WINDOW_SLOTS - WINDOW_LFB_SLOT) ? 1 : -1];

static int      kind;
static uint32_t cursor_row;
static uint32_t cursor_col;
static int      cursor_wanted;                  /* 上层希望光标可见（回看时藏起来） */
static int      blink_on;                       /* 闪烁相位：1 = 现在画出来 */
static uint32_t blink_phase;
static uint32_t cursor_painted = DISPLAY_CELLS;  /* 已经画在屏上的位置（= 没画） */

static volatile uint16_t *const vga = (volatile uint16_t *)DISPLAY_VGA_MEMORY;

/* 字符网格镜像：普通 .bss 全局符号，地址由链接布局决定（不要写死地址，测试脚本
 * 从 build/layout.json 读符号地址，check_layout.py 校验大小与位置）。 */
volatile uint16_t g_display_mirror[DISPLAY_CELLS];

/* 静态断言：数组字节数必须和测试脚本读的长度一致 */
typedef char display_mirror_size_matches[
    (sizeof(g_display_mirror) == DISPLAY_MIRROR_BYTES) ? 1 : -1];

/* 两种后端都写这份镜像：测试脚本读它，人看的是 vga 或 framebuffer */
static void mirror_cell(uint32_t index, uint16_t cell)
{
    DISPLAY_MIRROR[index] = cell;
}

/* ---------------- 文本后端 ---------------- */

static void text_cursor_visible(int visible)
{
    outb(CRTC_INDEX_PORT, 0x0A);
    outb(CRTC_DATA_PORT, visible ? 0x0D : 0x20);
}

static void text_move_cursor(uint32_t row, uint32_t col, int visible)
{
    uint16_t position = (uint16_t)(row * DISPLAY_COLS + col);

    text_cursor_visible(visible);
    outb(CRTC_INDEX_PORT, 0x0F);
    outb(CRTC_DATA_PORT, (uint8_t)(position & 0xFF));
    outb(CRTC_INDEX_PORT, 0x0E);
    outb(CRTC_DATA_PORT, (uint8_t)((position >> 8) & 0xFF));
}

static void text_blit(const uint16_t *cells)
{
    for (uint32_t i = 0; i < DISPLAY_CELLS; i++) {
        vga[i] = cells[i];
        mirror_cell(i, cells[i]);
    }
}

static void text_blit_line(uint32_t row, const uint16_t *cells)
{
    for (uint32_t col = 0; col < DISPLAY_COLS; col++) {
        uint32_t index = row * DISPLAY_COLS + col;
        vga[index] = cells[col];
        mirror_cell(index, cells[col]);
    }
}

static void text_put_cell(uint32_t index, uint16_t cell)
{
    vga[index] = cell;
    mirror_cell(index, cell);
}

static void text_clear(uint16_t cell)
{
    for (uint32_t i = 0; i < DISPLAY_CELLS; i++) {
        vga[i] = cell;
        mirror_cell(i, cell);
    }
}

/* ---------------- 像素后端 ---------------- */

static uint8_t *fb;
static uint32_t fb_pitch;
static uint32_t layout_x;
static uint32_t layout_y;

/* 标准 VGA 16 色 → 0x00RRGGBB（与文本模式的观感一致） */
static const uint32_t vga_palette[16] = {
    0x000000u, 0x0000AAu, 0x00AA00u, 0x00AAAAu,
    0xAA0000u, 0xAA00AAu, 0xAA5500u, 0xAAAAAAu,
    0x555555u, 0x5555FFu, 0x55FF55u, 0x55FFFFu,
    0xFF5555u, 0xFF55FFu, 0xFFFF55u, 0xFFFFFFu
};

static const uint8_t blank_glyph[FONT_GLYPH_BYTES] = { 0 };

static const uint8_t *glyph_bits(uint8_t ch)
{
    if (ch < FONT_ASCII_FIRST || ch > FONT_ASCII_LAST) {
        return blank_glyph;
    }
    return &font_8x16_ascii[(uint32_t)(ch - FONT_ASCII_FIRST) * FONT_GLYPH_BYTES];
}

static void fb_fill(uint32_t color)
{
    for (uint32_t y = 0; y < DISPLAY_FB_HEIGHT; y++) {
        uint32_t *line = (uint32_t *)(fb + (uintptr_t)y * fb_pitch);
        for (uint32_t x = 0; x < DISPLAY_FB_WIDTH; x++) {
            line[x] = color;
        }
    }
}

/* 只画像素，不碰镜像：光标反色时不能把反色单元写进镜像，否则回归脚本
 * 读到的是"带光标"的屏幕，和文本后端的行为就不一致了。 */
static void fb_paint(uint32_t index, uint16_t cell)
{
    uint32_t row = index / DISPLAY_COLS;
    uint32_t col = index % DISPLAY_COLS;
    const uint8_t *bits = glyph_bits((uint8_t)(cell & 0xFFu));
    /* 单元布局：低字节字符、高字节属性（低半字节前景、高半字节背景） */
    uint32_t fg = vga_palette[(cell >> 8) & 0x0Fu];
    uint32_t bg = vga_palette[(cell >> 12) & 0x0Fu];
    uintptr_t base = (uintptr_t)fb + ((uintptr_t)layout_y + row * DISPLAY_CELL_HEIGHT) * fb_pitch +
                     ((uintptr_t)layout_x + col * DISPLAY_CELL_WIDTH) * 4u;

    for (uint32_t gy = 0; gy < DISPLAY_CELL_HEIGHT; gy++) {
        uint32_t *line = (uint32_t *)(base + (uintptr_t)gy * fb_pitch);
        uint8_t pattern = bits[gy];

        for (uint32_t gx = 0; gx < DISPLAY_CELL_WIDTH; gx++) {
            line[gx] = ((pattern << gx) & 0x80u) ? fg : bg;
        }
    }
}

static void fb_draw_cell(uint32_t index, uint16_t cell)
{
    fb_paint(index, cell);
    mirror_cell(index, cell);
}

/* 把 LFB 映射进高内存窗口的保留槽位 */
static int map_lfb(uint32_t physical)
{
    if (physical == 0 || (physical & (PAGE_BYTES - 1u)) != 0) {
        return -1;
    }
    for (uint32_t page = 0; page < DISPLAY_FB_PAGES; page++) {
        paging_window_map(WINDOW_LFB_SLOT + page, physical + page * PAGE_BYTES);
    }
    fb = (uint8_t *)paging_window_map(WINDOW_LFB_SLOT, physical);
    return 0;
}

static void fb_blit(const uint16_t *cells)
{
    for (uint32_t i = 0; i < DISPLAY_CELLS; i++) {
        fb_draw_cell(i, cells[i]);
        mirror_cell(i, cells[i]);
    }
}

static void fb_blit_line(uint32_t row, const uint16_t *cells)
{
    for (uint32_t col = 0; col < DISPLAY_COLS; col++) {
        uint32_t index = row * DISPLAY_COLS + col;
        fb_draw_cell(index, cells[col]);
        mirror_cell(index, cells[col]);
    }
}

static void fb_put_cell(uint32_t index, uint16_t cell)
{
    fb_draw_cell(index, cell);
    mirror_cell(index, cell);
}

static void fb_clear(uint16_t cell)
{
    for (uint32_t i = 0; i < DISPLAY_CELLS; i++) {
        mirror_cell(i, cell);
    }
    fb_fill(vga_palette[(cell >> 12) & 0x0Fu]);
}

/* 反色：把属性的前后景对调（块状光标就是把整个字符单元反起来） */
static uint16_t invert_cell(uint16_t cell)
{
    uint32_t attr = (cell >> 8) & 0xFFu;
    uint32_t swapped = ((attr & 0x0Fu) << 4) | ((attr >> 4) & 0x0Fu);

    return (uint16_t)((cell & 0x00FFu) | (swapped << 8));
}

/* 擦掉已经画在屏上的光标单元：用镜像里的原始内容重画那一格 */
static void fb_cursor_erase(void)
{
    if (cursor_painted < DISPLAY_CELLS) {
        fb_paint(cursor_painted, DISPLAY_MIRROR[cursor_painted]);
        cursor_painted = DISPLAY_CELLS;
    }
}

static void fb_cursor_draw(void)
{
    uint32_t index;

    fb_cursor_erase();
    if (!cursor_wanted || !blink_on) {
        return;
    }
    index = cursor_row * DISPLAY_COLS + cursor_col;
    if (index >= DISPLAY_CELLS) {
        return;
    }
    fb_paint(index, invert_cell(DISPLAY_MIRROR[index]));
    cursor_painted = index;
}

/* ---------------- 对外接口 ---------------- */

void display_init(void)
{
    kind = DISPLAY_TEXT;
    cursor_row = 0;
    cursor_col = 0;
    cursor_wanted = 1;
    blink_on = 1;
    blink_phase = 0;
    cursor_painted = DISPLAY_CELLS;
    fb = 0;
    fb_pitch = 0;
}

int display_kind(void)
{
    return kind;
}

const char *display_name(void)
{
    return (kind == DISPLAY_FRAMEBUFFER) ? "framebuffer" : "text";
}

int display_try_framebuffer(void)
{
    if (kind != DISPLAY_TEXT) {
        return kind;
    }
    if (!paging_enabled()) {
        return kind;
    }
    if (vbe_probe() != 0) {
        return kind;
    }
    if (vbe_set_mode((uint16_t)DISPLAY_FB_WIDTH, (uint16_t)DISPLAY_FB_HEIGHT,
                     (uint16_t)DISPLAY_FB_BPP) != 0) {
        vbe_disable();                  /* 失败就把卡交回文本模式 */
        return kind;
    }

    fb_pitch = vbe_pitch();
    if (fb_pitch == 0 ||
        map_lfb(vbe_framebuffer()) != 0) {
        vbe_disable();
        return kind;
    }

    /* 字形网格居中：640x400 放进 1024x768 */
    layout_x = (DISPLAY_FB_WIDTH - DISPLAY_COLS * DISPLAY_CELL_WIDTH) / 2u;
    layout_y = (DISPLAY_FB_HEIGHT - DISPLAY_ROWS * DISPLAY_CELL_HEIGHT) / 2u;

    kind = DISPLAY_FRAMEBUFFER;
    fb_fill(vga_palette[0]);
    return kind;
}

void display_blit(const uint16_t *cells)
{
    if (kind == DISPLAY_FRAMEBUFFER) {
        fb_blit(cells);
    } else {
        text_blit(cells);
    }
}

void display_blit_line(uint32_t row, const uint16_t *cells)
{
    if (kind == DISPLAY_FRAMEBUFFER) {
        fb_blit_line(row, cells);
    } else {
        text_blit_line(row, cells);
    }
}

void display_put_cell(uint32_t index, uint16_t cell)
{
    if (index >= DISPLAY_CELLS) {
        return;
    }
    if (kind == DISPLAY_FRAMEBUFFER) {
        fb_put_cell(index, cell);
    } else {
        text_put_cell(index, cell);
    }
}

void display_clear(uint16_t cell)
{
    if (kind == DISPLAY_FRAMEBUFFER) {
        fb_cursor_erase();
        fb_clear(cell);
    } else {
        text_clear(cell);
    }
}

/* 整屏上移 rows 行（滚屏）：只搬字符区，比按单元重画 2000 个字形快得多 */
void display_scroll_up(uint32_t rows, uint16_t fill_cell)
{
    uint32_t shift;
    uint32_t keep;

    if (rows == 0) {
        return;
    }
    if (rows >= DISPLAY_ROWS) {
        display_clear(fill_cell);
        return;
    }
    shift = rows * DISPLAY_COLS;
    keep = DISPLAY_CELLS - shift;

    if (kind == DISPLAY_FRAMEBUFFER) {
        uint32_t left = layout_x * 4u;
        uint32_t width = DISPLAY_COLS * DISPLAY_CELL_WIDTH * 4u;
        uint32_t lines = (DISPLAY_ROWS - rows) * DISPLAY_CELL_HEIGHT;
        uint32_t height = DISPLAY_ROWS * DISPLAY_CELL_HEIGHT;
        uint32_t color = vga_palette[(fill_cell >> 12) & 0x0Fu];

        fb_cursor_erase();
        for (uint32_t y = 0; y < lines; y++) {
            uint8_t *dst = fb + ((uintptr_t)layout_y + y) * fb_pitch + left;
            const uint8_t *src = dst + (uintptr_t)rows * DISPLAY_CELL_HEIGHT * fb_pitch;
            memcpy(dst, src, width);
        }
        for (uint32_t y = lines; y < height; y++) {
            uint32_t *line = (uint32_t *)(fb + ((uintptr_t)layout_y + y) * fb_pitch + left);
            for (uint32_t x = 0; x < DISPLAY_COLS * DISPLAY_CELL_WIDTH; x++) {
                line[x] = color;
            }
        }
    } else {
        for (uint32_t i = 0; i < keep; i++) {
            vga[i] = vga[i + shift];
        }
        /* 文本后端也必须清底行：mirror 清掉了不代表 0xB8000 清掉了。
         * 只搬不填会把旧底行留在硬件显存里，下一次滚屏再把它复制到上一行，
         * 屏幕上就会出现重复/残留的底行（欢迎提示和命令行会在最下面刷屏）。 */
        for (uint32_t i = keep; i < DISPLAY_CELLS; i++) {
            vga[i] = fill_cell;
        }
    }

    /* 镜像：两种后端都要搬（回归脚本读的是它） */
    for (uint32_t i = 0; i < keep; i++) {
        DISPLAY_MIRROR[i] = DISPLAY_MIRROR[i + shift];
    }
    for (uint32_t i = keep; i < DISPLAY_CELLS; i++) {
        DISPLAY_MIRROR[i] = fill_cell;
    }
}

/* 100 Hz 节拍里调用：像素后端的块状光标每 500 ms 翻转一次。
 * 文本后端的光标闪烁由 VGA 硬件负责，这里直接返回。 */
void display_tick(void)
{
    if (kind != DISPLAY_FRAMEBUFFER) {
        return;
    }
    if (++blink_phase < DISPLAY_BLINK_TICKS) {
        return;
    }
    blink_phase = 0;
    blink_on = !blink_on;
    fb_cursor_draw();
}

void display_set_cursor(int row, int col, int visible)
{
    cursor_row = (uint32_t)row;
    cursor_col = (uint32_t)col;
    cursor_wanted = (visible != 0);

    /* 像素后端没有硬件光标：自己画一个反色的字符单元 */
    if (kind == DISPLAY_FRAMEBUFFER) {
        fb_cursor_draw();
        return;
    }
    text_move_cursor(cursor_row, cursor_col, cursor_wanted);
}
