/* printf.c — 只靠 sys_write 的 printf
 *
 * 做法是最笨也最好懂的一种：把格式化结果写进一块静态缓冲，最后一次 sys_write
 * 打出去。没有文件流、没有缓冲区刷新、没有 locale——VGA 文本模式本来也只认
 * ASCII 和 0x20..0x7E。
 *
 * 支持的格式：%d %u %x %c %s %p %% ，宽度用 0 填充（%04x、%08x）。
 * 超出缓冲的内容会被截断，不会越界。
 */
#include "userlib.h"
#include "syscall.h"

#define PRINTF_BUFFER 512

static char buffer[PRINTF_BUFFER];
static uint32_t used;

static void flush(void)
{
    if (used > 0) {
        sys_write(buffer, used);
        used = 0;
    }
}

static void emit(char ch)
{
    if (used >= PRINTF_BUFFER) {
        flush();
    }
    buffer[used++] = ch;
}

/* 无符号数的 N 进制输出；width > 0 时左侧补 fill */
static void emit_number(uint32_t value, uint32_t base, int width, char fill)
{
    static const char digits[] = "0123456789abcdef";
    char temp[32];
    int count = 0;

    do {
        temp[count++] = digits[value % base];
        value /= base;
    } while (value != 0);

    for (int i = count; i < width; i++) {
        emit(fill);
    }
    for (int i = count - 1; i >= 0; i--) {
        emit(temp[i]);
    }
}

int printf(const char *format, ...)
{
    __builtin_va_list args;

    __builtin_va_start(args, format);
    used = 0;

    for (const char *cursor = format; *cursor != '\0'; cursor++) {
        if (*cursor != '%') {
            emit(*cursor);
            continue;
        }
        cursor++;

        char fill = ' ';
        int width = 0;

        if (*cursor == '0') {
            fill = '0';
        }
        while (*cursor >= '0' && *cursor <= '9') {
            width = width * 10 + (*cursor - '0');
            cursor++;
        }

        switch (*cursor) {
        case 'd': {
            int value = __builtin_va_arg(args, int);
            if (value < 0) {
                emit('-');
                emit_number((uint32_t)(-value), 10, width, fill);
            } else {
                emit_number((uint32_t)value, 10, width, fill);
            }
            break;
        }
        case 'u':
            emit_number(__builtin_va_arg(args, uint32_t), 10, width, fill);
            break;
        case 'x':
            emit_number(__builtin_va_arg(args, uint32_t), 16, width, fill);
            break;
        case 'p':
            emit('0');
            emit('x');
            emit_number(__builtin_va_arg(args, uint32_t), 16, 8, '0');
            break;
        case 'c':
            emit((char)__builtin_va_arg(args, int));
            break;
        case 's': {
            const char *text = __builtin_va_arg(args, const char *);
            if (text == 0) {
                text = "(null)";
            }
            while (*text != '\0') {
                emit(*text++);
            }
            break;
        }
        case '%':
            emit('%');
            break;
        case '\0':
            cursor--;                   /* 格式串以 '%' 结尾：别越界 */
            break;
        default:
            emit('%');
            emit(*cursor);
            break;
        }
    }

    flush();
    __builtin_va_end(args);
    return 0;
}

void putchar(int ch)
{
    char byte = (char)ch;

    sys_write(&byte, 1);
}

int puts(const char *text)
{
    printf("%s\n", text);
    return 0;
}
