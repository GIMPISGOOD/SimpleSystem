/* format.c — 格式化核心 + snprintf/sprintf（纯函数，主机侧可测）
 *
 * 支持的格式：
 *   %d %i %u %x %X %c %s %p %%        基本转换
 *   %l u/l d/l x                      32 位修饰（long 在这个 ABI 里就是 32 位）
 *   宽度   %5d %-5s %05x              右对齐（默认）/左对齐（-）/零填充（0）
 *
 * 不支持：精度（%.3s）、浮点、locale、%n。VGA 文本模式只认 ASCII，这些也用不上。
 *
 * 关键约定：
 *   - 截断按 C 标准：buf 被写满（含结尾 '\0'）就停，但**返回值**是"本应写多少"；
 *   - %s 传 NULL 输出 "(null)"（标准没规定，但大家都这么做，而且能救命）；
 *   - %p 输出 0x + 8 位十六进制，零填充。
 */
#include "format.h"
#include "userlib.h"

/* 分块写：核心每次最多攒这么多再交给回调，避免逐字节调一次函数 */
#define FORMAT_CHUNK 64

typedef struct {
    format_write_fn write;
    void *context;
    char buffer[FORMAT_CHUNK];
    size_t used;
    size_t total;                 /* 本应写出的字节数（含被截断的） */
} formatter_t;

static void drain(formatter_t *out)
{
    if (out->used > 0) {
        out->write(out->context, out->buffer, out->used);
        out->used = 0;
    }
}

static void put(formatter_t *out, char ch)
{
    out->total++;
    if (out->used == FORMAT_CHUNK) {
        drain(out);
    }
    out->buffer[out->used++] = ch;
}

static void put_text(formatter_t *out, const char *text)
{
    while (*text != '\0') {
        put(out, *text++);
    }
}

static void put_repeat(formatter_t *out, char ch, int count)
{
    for (int i = 0; i < count; i++) {
        put(out, ch);
    }
}

/* 无符号数的 N 进制输出，按 width 补 fill（fill 为 '0' 时符号已经先打过了）。
 * upper 只影响 16 进制（%X 用大写 A-F；%x 与 %p 用小写）。 */
static void put_number(formatter_t *out, uint32_t value, uint32_t base,
                       int width, char fill, int left_align, int upper)
{
    static const char lower_digits[] = "0123456789abcdef";
    static const char upper_digits[] = "0123456789ABCDEF";
    const char *digits = upper ? upper_digits : lower_digits;
    char temp[32];
    int count = 0;

    do {
        temp[count++] = digits[value % base];
        value /= base;
    } while (value != 0);

    int padding = (width > count) ? (width - count) : 0;
    if (!left_align) {
        put_repeat(out, fill, padding);
    }
    for (int i = count - 1; i >= 0; i--) {
        put(out, temp[i]);
    }
    if (left_align) {
        put_repeat(out, ' ', padding);
    }
}

size_t format_run(format_write_fn write, void *context,
                  const char *format, va_list args)
{
    formatter_t out;

    out.write = write;
    out.context = context;
    out.used = 0;
    out.total = 0;

    for (const char *cursor = format; *cursor != '\0'; cursor++) {
        if (*cursor != '%') {
            put(&out, *cursor);
            continue;
        }

        cursor++;
        if (*cursor == '\0') {
            break;                          /* 格式串以 '%' 结尾：别越界 */
        }

        int left_align = 0;
        char fill = ' ';

        for (;;) {
            if (*cursor == '-') {
                left_align = 1;
                cursor++;
            } else if (*cursor == '0') {
                fill = '0';
                cursor++;
            } else {
                break;
            }
        }

        int width = 0;
        while (*cursor >= '0' && *cursor <= '9') {
            width = width * 10 + (*cursor - '0');
            cursor++;
        }

        int is_long = 0;
        if (*cursor == 'l') {
            is_long = 1;
            cursor++;
        }

        switch (*cursor) {
        case 'd':
        case 'i': {
            int value = is_long ? (int)__builtin_va_arg(args, long)
                                : __builtin_va_arg(args, int);
            if (value < 0) {
                put(&out, '-');
                if (width > 0) {
                    width--;                /* 符号占一位，剩下的位数才是数字 */
                }
                /* 用无符号取负，INT_MIN 也不会触发有符号溢出 */
                put_number(&out, (uint32_t)0u - (uint32_t)value, 10, width, fill,
                           left_align, 0);
            } else {
                put_number(&out, (uint32_t)value, 10, width, fill, left_align, 0);
            }
            break;
        }
        case 'u': {
            uint32_t value = is_long ? (uint32_t)__builtin_va_arg(args, unsigned long)
                                     : __builtin_va_arg(args, uint32_t);
            put_number(&out, value, 10, width, fill, left_align, 0);
            break;
        }
        case 'x':
        case 'X': {
            uint32_t value = is_long ? (uint32_t)__builtin_va_arg(args, unsigned long)
                                     : __builtin_va_arg(args, uint32_t);
            put_number(&out, value, 16, width, fill, left_align, *cursor == 'X');
            break;
        }
        case 'p': {
            put(&out, '0');
            put(&out, 'x');
            put_number(&out, __builtin_va_arg(args, uint32_t), 16, 8, '0', 0, 0);
            break;
        }
        case 'c': {
            int value = __builtin_va_arg(args, int);
            if (width > 1 && !left_align) {
                put_repeat(&out, ' ', width - 1);
            }
            put(&out, (char)value);
            if (width > 1 && left_align) {
                put_repeat(&out, ' ', width - 1);
            }
            break;
        }
        case 's': {
            const char *text = __builtin_va_arg(args, const char *);
            int length;

            if (text == NULL) {
                text = "(null)";
            }
            length = (int)strlen(text);
            if (width > length && !left_align) {
                put_repeat(&out, ' ', width - length);
            }
            put_text(&out, text);
            if (width > length && left_align) {
                put_repeat(&out, ' ', width - length);
            }
            break;
        }
        case '%':
            put(&out, '%');
            break;
        default:
            put(&out, '%');
            put(&out, *cursor);
            break;
        }
    }

    drain(&out);
    return out.total;
}

/* ---------------------------------------------------------------- snprintf */

typedef struct {
    char  *buffer;
    size_t capacity;                  /* 含结尾 '\0' */
    size_t written;                   /* 已经真正落进缓冲的字节（不含 '\0'） */
} sink_t;

static void sink_write(void *context, const char *data, size_t length)
{
    sink_t *sink = (sink_t *)context;

    for (size_t i = 0; i < length; i++) {
        if (sink->capacity > 0 && sink->written + 1 < sink->capacity) {
            sink->buffer[sink->written++] = data[i];
        }
    }
}

int vsnprintf(char *buffer, size_t capacity, const char *format, va_list args)
{
    sink_t sink;
    size_t total;

    sink.buffer = buffer;
    sink.capacity = capacity;
    sink.written = 0;
    if (capacity > 0 && buffer != NULL) {
        buffer[0] = '\0';
    }

    total = format_run(sink_write, &sink, format, args);

    if (capacity > 0 && buffer != NULL) {
        buffer[sink.written] = '\0';
    }
    return (int)total;
}

int snprintf(char *buffer, size_t capacity, const char *format, ...)
{
    va_list args;
    int result;

    __builtin_va_start(args, format);
    result = vsnprintf(buffer, capacity, format, args);
    __builtin_va_end(args);
    return result;
}

int sprintf(char *buffer, const char *format, ...)
{
    va_list args;
    int result;

    __builtin_va_start(args, format);
    /* sprintf 没有容量参数：调用者保证够大，这里按"无穷大"处理 */
    result = vsnprintf(buffer, (size_t)-1, format, args);
    __builtin_va_end(args);
    return result;
}
