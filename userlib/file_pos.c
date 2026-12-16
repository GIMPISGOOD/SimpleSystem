/* file_pos.c — FILE 定位与清除标志接口：ftell/fseek/rewind/fgetpos/fsetpos */
#include "file_internal.h"

/* ftell：返回逻辑位置（下一次读/写的字节偏移）。读预读不回退——position 一直
 * 是"下一次读"的偏移；ungetc 时已减 1。控制台/键盘流给出已写/已消费字节数
 * （stdin 在位置 0 回推后可为 -1，故不保证非负）；它们不支持 fseek。 */
long ftell(FILE *file)
{
    if (file == NULL) {
        errno = EINVAL;
        return -1;
    }
    return file->position;
}

/* fseek：先刷写缓冲、丢弃读缓冲/回推，再调 sys_seek；成功清 EOF 返回 0，
 * 失败返回 -1（errno 由 sys_seek 置，非法参数/不可 seek 用 EINVAL）。
 * SEEK_CUR 与 SEEK_SET 都换算成绝对 SEEK_SET 发给内核（绕开读预读）；SEEK_END
 * 直接交给内核按真实大小算。失败时内核偏移可能还停在预读后的位置，这里会
 * 把它 seek 回 position，避免后续读错位（原始失败 errno 保留）。 */
int fseek(FILE *file, long offset, int whence)
{
    long target;
    int result;

    if (file == NULL) {
        errno = EINVAL;
        return -1;
    }
    if (file->fd < 0) {
        /* stdin（键盘/管道）、stdout/stderr（控制台）没有文件偏移 */
        errno = EINVAL;
        return -1;
    }
    if (whence != SEEK_SET && whence != SEEK_CUR && whence != SEEK_END) {
        errno = EINVAL;
        return -1;
    }
    if (file_flush_write(file) == EOF) {
        return -1;
    }
    file->filled = 0;
    file->cursor = 0;
    file->buf_kind = BUF_EMPTY;
    file->ungot = -1;
    if (whence == SEEK_END) {
        result = sys_seek(file->fd, (int)offset, SEEK_END);
    } else {
        if (whence == SEEK_CUR) {
            /* 32 位 long 加法溢出检查（溢出直接 EINVAL，不交给内核）。
             * 注意：读预读已在上面丢弃，提前返回前必须把内核偏移重新对齐回
             * position，否则后续读会从"预读后的内核偏移"继续（错位）。 */
            if ((offset > 0 && file->position > LONG_MAX - offset) ||
                (offset < 0 && file->position < LONG_MIN - offset)) {
                errno = EINVAL;
                (void)sys_seek(file->fd, (int)file->position, SEEK_SET);
                return -1;
            }
            target = file->position + offset;
        } else {
            target = offset;
        }
        result = sys_seek(file->fd, (int)target, SEEK_SET);
    }
    if (result < 0) {
        int saved = errno;
        /* 失败：内核偏移没动；读预读已被丢弃，把内核偏移对齐回 position，
         * 后续读不会错位。重新对齐的成败不影响本次失败返回。 */
        (void)sys_seek(file->fd, (int)file->position, SEEK_SET);
        errno = saved;
        return -1;
    }
    file->position = (long)result;
    file->eof = 0;
    return 0;
}

/* rewind：回到文件开头并清错误/EOF 标志（fseek 失败的场景也清 error）。 */
void rewind(FILE *file)
{
    if (file == NULL) {
        return;
    }
    (void)fseek(file, 0, SEEK_SET);
    clearerr(file);
}

/* fgetpos/fsetpos：fpos_t 就是 long（= ftell/ftell 位置）。 */
int fgetpos(FILE *file, fpos_t *position)
{
    if (file == NULL || position == NULL) {
        errno = EINVAL;
        return -1;
    }
    *position = (fpos_t)file->position;
    return 0;
}

int fsetpos(FILE *file, const fpos_t *position)
{
    if (file == NULL || position == NULL) {
        errno = EINVAL;
        return -1;
    }
    return fseek(file, (long)*position, SEEK_SET);
}
