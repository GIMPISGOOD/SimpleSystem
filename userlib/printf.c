/* printf.c — printf/fprintf/vfprintf、puts/putchar 与 perror
 *
 * 格式化本体在 format.c（纯函数，主机单测也链它）；这里只负责把 format_run
 * 产生的字节接到 FILE 流：先攒进 512 字节栈缓冲，再用 fwrite 交给流，输出
 * 长度不受缓冲大小限制（超了就分段写）。
 *
 * stdout 默认 _IOLBF；printf/fprintf(stdout)/vfprintf(stdout)、puts、putchar
 * 结束时调 file.c 的 __stdio_line_flush() 把行缓冲里剩下的字节刷掉
 * （fprintf 到普通文件/其他流不调，保持标准缓冲语义）。原因：旧 libc 的
 * printf 是直接 sys_write，`printf("name? ")` 这种不带换行的提示必须立即可见，
 * 只靠"遇 '\n' 才 flush"会让它卡到下一行。用户 setvbuf(_IOFBF) 后该函数不做事，
 * 就是真正的全缓冲；stderr 默认 _IONBF，perror 立刻出。
 *
 * 返回约定：printf/fprintf/vfprintf 返回写出的字节数，出错返回负数（-1）；
 * puts 成功返回非负数（0），失败返回 EOF；putchar 是 void（按 userlib.h）。
 */
#include "format.h"
#include "userlib.h"

#define PRINTF_BUFFER 512

/* file.c 内部接口：行缓冲流有未刷字节时刷出去（见 file.c 末尾注释） */
extern int __stdio_line_flush(FILE *file);

typedef struct {
    FILE  *file;
    char   buffer[PRINTF_BUFFER];
    size_t used;
    int    failed;
} format_sink_t;

/* format_run 的输出回调：攒满 512 字节或收尾时 fwrite 到流。 */
static void sink_write(void *context, const char *data, size_t length)
{
    format_sink_t *sink = (format_sink_t *)context;
    size_t i;

    for (i = 0; i < length; i++) {
        if (sink->used == PRINTF_BUFFER) {
            if (fwrite(sink->buffer, 1, sink->used, sink->file) != sink->used) {
                sink->failed = 1;
            }
            sink->used = 0;
        }
        sink->buffer[sink->used++] = data[i];
    }
}

/* 格式化到一个 FILE 流；返回写出的字节数，或 -1（errno 已由底层置）。 */
int vfprintf(FILE *file, const char *format, va_list args)
{
    format_sink_t sink;
    size_t total;

    if (file == NULL || format == NULL) {
        errno = EINVAL;
        return -1;
    }
    sink.file = file;
    sink.used = 0;
    sink.failed = 0;
    total = format_run(sink_write, &sink, format, args);
    if (sink.used > 0) {
        if (fwrite(sink.buffer, 1, sink.used, file) != sink.used) {
            sink.failed = 1;
        }
        sink.used = 0;
    }
    /* fprintf(stdout, "prompt: ") / vfprintf(stdout, ...) 与 printf 同样处理：
     * 控制台行缓冲里没换行的部分也要立刻可见（_IOFBF 时该调用不做事）。 */
    if (file == stdout && __stdio_line_flush(stdout) == EOF) {
        sink.failed = 1;
    }
    return sink.failed ? -1 : (int)total;
}

int fprintf(FILE *file, const char *format, ...)
{
    va_list args;
    int result;

    va_start(args, format);
    result = vfprintf(file, format, args);
    va_end(args);
    return result;
}

/* printf：写 stdout；结束时把行缓冲里没换行的部分刷出去（见文件头注释）。 */
int printf(const char *format, ...)
{
    va_list args;
    int result;

    va_start(args, format);
    result = vfprintf(stdout, format, args);
    va_end(args);
    if (__stdio_line_flush(stdout) == EOF) {
        result = -1;
    }
    return result;
}

/* puts：写字符串 + '\n'，成功返回 0，失败返回 EOF。行缓冲在 '\n' 处已刷，
 * __stdio_line_flush 兜底（改过 setvbuf 后也安全）。 */
int puts(const char *text)
{
    if (text == NULL) {
        errno = EINVAL;
        return EOF;
    }
    if (fputs(text, stdout) == EOF) {
        return EOF;
    }
    if (fputc('\n', stdout) == EOF) {
        return EOF;
    }
    if (__stdio_line_flush(stdout) == EOF) {
        return EOF;
    }
    return 0;
}

/* putchar：写一个字节到 stdout（void，按 userlib.h）；行缓冲提示立即可见。 */
void putchar(int ch)
{
    (void)fputc(ch, stdout);
    (void)__stdio_line_flush(stdout);
}

/* perror：按 errno 打印一行到 stderr（无缓冲，立刻出）。
 * s 非空：`s: strerror(errno)\n`；s 为 NULL 或空串：`strerror(errno)\n`。
 * errno 是标准正数（strerror 仍兼容旧的负内核码）；打印前后保存/恢复 errno，避免
 * 调用者紧接着再查 errno 时被 perror 自己改掉。 */
void perror(const char *text)
{
    int saved = errno;
    const char *message = strerror(errno);

    if (text != NULL && text[0] != '\0') {
        (void)fprintf(stderr, "%s: %s\n", text, message);
    } else {
        (void)fprintf(stderr, "%s\n", message);
    }
    errno = saved;
}
