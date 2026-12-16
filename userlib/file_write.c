/* file_write.c — FILE 写入接口：fputc/putc/fputs/fwrite */
#include "file_internal.h"

int fputc(int ch, FILE *file)
{
    uint8_t byte;

    if (file == NULL) {
        errno = EINVAL;
        return EOF;
    }
    if (!file->writable) {
        file->error = 1;
        errno = EACCES;
        return EOF;
    }
    byte = (uint8_t)ch;
    if (file->buf_mode == _IONBF) {
        if (file_write_direct(file, &byte, 1) != 1) {
            return EOF;
        }
        return (int)byte;
    }
    return file_put_byte(file, byte);
}
int putc(int ch, FILE *file)
{
    return fputc(ch, file);
}
/* fputs：写字符串（不含结尾 NUL），成功返回非负数（0），失败返回 EOF。 */
int fputs(const char *text, FILE *file)
{
    size_t length;

    if (text == NULL || file == NULL) {
        errno = EINVAL;
        return EOF;
    }
    length = strlen(text);
    if (length == 0) {
        return 0;
    }
    if (fwrite(text, 1, length, file) != length) {
        return EOF;
    }
    return 0;
}
/* fwrite：返回写成功的完整元素数；写入字节不足（内核短写/出错）算错误，
 * 置 ferror 并只返回已完成的完整元素数。_IONBF 直接落盘（一次写整块），
 * 其余走缓冲逐字节（行缓冲遇 '\n'、满缓冲自动 flush）。 */
size_t fwrite(const void *source, size_t size, size_t count, FILE *file)
{
    const uint8_t *data = (const uint8_t *)source;
    size_t total;
    size_t i;

    if (file == NULL || source == NULL) {
        errno = EINVAL;
        return 0;
    }
    if (size == 0 || count == 0) {
        return 0;
    }
    if (count > (size_t)-1 / size) {
        errno = EINVAL;
        return 0;
    }
    if (!file->writable) {
        file->error = 1;
        errno = EACCES;
        return 0;
    }
    total = size * count;
    if (file->buf_mode == _IONBF) {
        int written = file_write_direct(file, data, total);

        if (written < 0) {
            return 0;
        }
        return (size_t)written / size;
    }
    for (i = 0; i < total; i++) {
        if (file_put_byte(file, data[i]) == EOF) {
            return i / size;
        }
    }
    return count;
}
