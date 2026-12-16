/* file_read.c — FILE 读取接口：fgetc/getc/fgets/fread/ungetc 与状态查询 */
#include "file_internal.h"

int fgetc(FILE *file)
{
    if (file == NULL) {
        errno = EINVAL;
        return EOF;
    }
    return file_get_byte(file);
}
/* getc/putc 是函数（userlib.h 声明），不是宏；与 fgetc/fputc 等价。 */
int getc(FILE *file)
{
    return fgetc(file);
}
/* fgets：最多读 capacity-1 个字符，遇 '\n' 也停（'\n' 写进缓冲），补 '\0'。
 * 一个字符都没读到且撞上 EOF/错误时返回 NULL（capacity==1 时不尝试读，返回
 * 空串；EOF 且未读由 hit_eof 判定，不依赖之前残留的 eof 标志）。 */
char *fgets(char *buffer, int capacity, FILE *file)
{
    int at = 0;
    int hit_eof = 0;

    if (buffer == NULL || file == NULL || capacity <= 0) {
        errno = EINVAL;
        return NULL;
    }
    while (at + 1 < capacity) {
        int ch = fgetc(file);

        if (ch == EOF) {
            hit_eof = 1;
            break;
        }
        buffer[at++] = (char)ch;
        if (ch == '\n') {
            break;
        }
    }
    if (at == 0) {
        buffer[0] = '\0';
        return hit_eof ? NULL : buffer;
    }
    buffer[at] = '\0';
    return buffer;
}
/* fread：返回读到的完整元素数；EOF/错误导致不足一个元素时只返回完整元素。
 * 元素大小*个数溢出、size/count 为 0 时不读、返回 0。 */
size_t fread(void *destination, size_t size, size_t count, FILE *file)
{
    uint8_t *out = (uint8_t *)destination;
    size_t total;
    size_t done = 0;

    if (file == NULL || destination == NULL) {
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
    total = size * count;
    while (done < total) {
        int ch = file_get_byte(file);

        if (ch == EOF) {
            break;
        }
        out[done++] = (uint8_t)ch;
    }
    return done / size;
}
/* ungetc：只能回推 1 个字节。ch==EOF、流不可读、已有回推字节时返回 EOF。
 * 成功：清 EOF 标志、逻辑位置 -1、记下字节；后续读先拿它（文件流因此等效于
 * 回退 1 字节重读；stdin 也能回推，getchar 路径优先认它）。 */
int ungetc(int ch, FILE *file)
{
    if (file == NULL) {
        errno = EINVAL;
        return EOF;
    }
    if (ch == EOF) {
        return EOF;
    }
    if (!file->readable) {
        errno = EACCES;
        return EOF;
    }
    if (file->ungot >= 0) {
        return EOF;
    }
    /* 如果当前有待写缓冲（update 流刚写过），先落盘，保证内核偏移 == position，
     * 回推后 position-1 才是"重读上一个字节"的位置。 */
    if (file_flush_write(file) == EOF) {
        return EOF;
    }
    file->ungot = ch & 0xFF;
    file->position--;
    file->eof = 0;
    return file->ungot;
}

int feof(FILE *file)
{
    return (file != NULL) ? file->eof : 0;
}

int ferror(FILE *file)
{
    return (file != NULL) ? file->error : 0;
}

void clearerr(FILE *file)
{
    if (file != NULL) {
        file->eof = 0;
        file->error = 0;
    }
}
