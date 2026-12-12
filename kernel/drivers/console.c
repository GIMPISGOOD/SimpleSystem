/* console.c — VGA 文本控制台（80x25，带滚屏与硬件光标） */
#include "console.h"
#include "io.h"
#include "string.h"

#define VGA_WIDTH   80
#define VGA_HEIGHT  25
#define VGA_MEMORY  ((volatile uint16_t *)0xB8000)

#define CRTC_INDEX_PORT 0x3D4
#define CRTC_DATA_PORT  0x3D5

static uint8_t cursor_row;
static uint8_t cursor_col;
static uint8_t text_attr;

static uint16_t make_cell(char ch, uint8_t attr)
{
    return (uint16_t)((uint8_t)ch | ((uint16_t)attr << 8));
}

static void update_hardware_cursor(void)
{
    uint16_t position = (uint16_t)(cursor_row * VGA_WIDTH + cursor_col);

    outb(CRTC_INDEX_PORT, 0x0F);
    outb(CRTC_DATA_PORT, (uint8_t)(position & 0xFF));
    outb(CRTC_INDEX_PORT, 0x0E);
    outb(CRTC_DATA_PORT, (uint8_t)((position >> 8) & 0xFF));
}

static void scroll_one_line(void)
{
    volatile uint16_t *video = VGA_MEMORY;

    for (uint32_t i = 0; i < (uint32_t)VGA_WIDTH * (VGA_HEIGHT - 1); i++) {
        video[i] = video[i + VGA_WIDTH];
    }
    for (uint32_t i = (uint32_t)VGA_WIDTH * (VGA_HEIGHT - 1);
         i < (uint32_t)VGA_WIDTH * VGA_HEIGHT; i++) {
        video[i] = make_cell(' ', text_attr);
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
    console_clear();
}

void console_clear(void)
{
    volatile uint16_t *video = VGA_MEMORY;

    for (uint32_t i = 0; i < (uint32_t)VGA_WIDTH * VGA_HEIGHT; i++) {
        video[i] = make_cell(' ', text_attr);
    }
    cursor_row = 0;
    cursor_col = 0;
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
            VGA_MEMORY[(uint16_t)(cursor_row * VGA_WIDTH + cursor_col)] = make_cell(' ', text_attr);
        }
        break;
    case '\t':
        do {
            console_putc(' ');
        } while (cursor_col % 4 != 0);
        break;
    default:
        VGA_MEMORY[(uint16_t)(cursor_row * VGA_WIDTH + cursor_col)] = make_cell(c, text_attr);
        if (++cursor_col >= VGA_WIDTH) {
            newline();
        }
        break;
    }
    update_hardware_cursor();
}

void console_write(const char *text)
{
    while (*text != '\0') {
        console_putc(*text++);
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
