/* printf.c — 流式 printf（攒够一块就 sys_write）
 *
 * 格式化逻辑完全在 format.c（纯函数、主机侧可测）；这里只负责"把输出送到
 * 控制台"：攒满 512 字节就调一次 SYS_WRITE，所以再长的输出也不会被截断。
 */
#include "format.h"
#include "syscall.h"
#include "userlib.h"

#define PRINTF_BUFFER 512

typedef struct {
    char buffer[PRINTF_BUFFER];
    size_t used;
} console_sink_t;

static void console_write(void *context, const char *data, size_t length)
{
    console_sink_t *sink = (console_sink_t *)context;

    for (size_t i = 0; i < length; i++) {
        if (sink->used == PRINTF_BUFFER) {
            sys_write(sink->buffer, sink->used);
            sink->used = 0;
        }
        sink->buffer[sink->used++] = data[i];
    }
}

int printf(const char *format, ...)
{
    console_sink_t sink;
    va_list args;
    size_t total;

    sink.used = 0;
    __builtin_va_start(args, format);
    total = format_run(console_write, &sink, format, args);
    __builtin_va_end(args);

    if (sink.used > 0) {
        sys_write(sink.buffer, sink.used);
    }
    return (int)total;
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
