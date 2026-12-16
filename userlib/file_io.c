/* file_io.c — FILE 流底层读写、缓冲刷新与位置同步
 *
 * FILE 布局与常量在 file_internal.h；fopen/fclose/fflush 等公共接口在 file.c，
 * 读取、写入、定位接口分别在 file_read.c/file_write.c/file_pos.c。
 * 设计说明（槽位、缓冲、position 语义、append、错误约定）见 file.c 顶部。
 */
#include "file_internal.h"

/* 当前生效的缓冲指针：setvbuf(NULL) 时用内建缓冲 */
static uint8_t *stream_buffer(FILE *file)
{
    return (file->buffer != NULL) ? file->buffer : file->builtin;
}

/* 把 data 写到内核 fd 的"当前偏移"（控制台流走 sys_write）；不动 position。
 * 分块不超过 WRITE_CHUNK，反复写直到写满；返回写入字节数（= length）或 -1。
 * 失败时 errno 已由内核置；error 由调用者置。 */
static int raw_write(FILE *file, const uint8_t *data, size_t length)
{
    size_t done = 0;

    while (done < length) {
        size_t chunk = length - done;
        int written;

        if (chunk > WRITE_CHUNK) {
            chunk = WRITE_CHUNK;
        }
        if (file->fd == CONSOLE_FD) {
            written = sys_write((const char *)(data + done), (uint32_t)chunk);
        } else {
            written = sys_pwrite(file->fd, data + done, (uint32_t)chunk);
        }
        if (written <= 0) {
            return -1;
        }
        done += (size_t)written;
    }
    return (int)done;
}

/* 把写缓冲落盘。成功返回 0；失败置 error 并返回 EOF（errno 已置）。
 * append 流：写之前先 seek 到文件末尾——内核 APPEND 只在打开时定位，之后按
 * fd 当前偏移写；每次落盘前回末尾才能保证"追加"语义（也兼容强制回末尾的实现）。
 * 成功时 position 保持"末尾+已写字节"（append）或"内核偏移=position"（普通）。 */
int file_flush_write(FILE *file)
{
    size_t count;
    int written;

    if (file->buf_kind != BUF_WRITE || file->filled == 0) {
        return 0;
    }
    count = (size_t)file->filled;
    if (file->append && file->fd >= 0) {
        int end = sys_seek(file->fd, 0, SEEK_END);
        if (end < 0) {
            file->error = 1;
            file->filled = 0;
            file->cursor = 0;
            file->buf_kind = BUF_EMPTY;
            return EOF;
        }
        file->position = (long)end + (long)count;
    }
    written = raw_write(file, stream_buffer(file), count);
    file->filled = 0;
    file->cursor = 0;
    file->buf_kind = BUF_EMPTY;
    if (written < 0) {
        file->error = 1;
        return EOF;
    }
    return 0;
}

/* 无缓冲（_IONBF）/直接写：先把读状态丢掉并把内核偏移对齐到 position
 * （append 则回末尾），再写；写完 position += 写入字节数。
 * 调用者已确认 writable；失败置 error、返回 -1（errno 已置）。 */
int file_write_direct(FILE *file, const uint8_t *data, size_t length)
{
    int written;

    if (!file->writable) {
        file->error = 1;
        errno = EACCES;
        return -1;
    }
    if (file->buf_kind == BUF_READ || file->ungot >= 0) {
        /* 读后写：丢弃预读/回推；普通流把内核偏移从"预读后"seek 回逻辑位置 */
        if (file->fd >= 0 && !file->append) {
            int result = sys_seek(file->fd, (int)file->position, SEEK_SET);
            if (result < 0) {
                file->error = 1;
                return -1;
            }
        }
        file->filled = 0;
        file->cursor = 0;
        file->buf_kind = BUF_EMPTY;
        file->ungot = -1;
    }
    if (file->append && file->fd >= 0) {
        int end = sys_seek(file->fd, 0, SEEK_END);
        if (end < 0) {
            file->error = 1;
            return -1;
        }
        file->position = (long)end;
    }
    written = raw_write(file, data, length);
    if (written < 0) {
        file->error = 1;
        return -1;
    }
    file->position += (long)written;
    return written;
}

/* 缓冲写一个字节（调用者已确认 writable 且非 _IONBF）。返回写入字节（0..255）
 * 或 EOF。写缓冲满、或行缓冲遇到 '\n' 时落盘。 */
int file_put_byte(FILE *file, uint8_t byte)
{
    uint8_t *buffer;

    if (file->buf_kind != BUF_WRITE) {
        /* 从读切到写：丢掉预读/回推并把内核偏移对齐到逻辑位置 */
        if (file->buf_kind == BUF_READ || file->ungot >= 0) {
            if (file->fd >= 0 && !file->append) {
                int result = sys_seek(file->fd, (int)file->position, SEEK_SET);
                if (result < 0) {
                    file->error = 1;
                    return EOF;
                }
            }
        }
        file->filled = 0;
        file->cursor = 0;
        file->ungot = -1;
        file->buf_kind = BUF_WRITE;
    }
    buffer = stream_buffer(file);
    if (file->filled >= file->buffer_size) {
        if (file_flush_write(file) == EOF) {
            return EOF;
        }
        file->buf_kind = BUF_WRITE;
    }
    buffer[file->filled++] = byte;
    file->position++;
    if (file->buf_mode == _IOLBF && byte == '\n') {
        if (file_flush_write(file) == EOF) {
            return EOF;
        }
    }
    return (int)byte;
}

/* 读一个字节：返回 0..255，或 EOF（看 feof/ferror 区分）。
 * 顺序：回推字节 → 可读性检查 → stdin 直读 → 待写缓冲先刷 → _IONBF 直读 →
 * 缓冲预读。每消费一字节 position +1。 */
int file_get_byte(FILE *file)
{
    uint8_t *buffer;

    if (file->ungot >= 0) {
        int ch = file->ungot;
        file->ungot = -1;
        file->position++;
        return ch;
    }
    if (!file->readable) {
        file->error = 1;
        errno = EACCES;
        return EOF;
    }
    if (file->fd == STDIN_FD) {
        /* 键盘/管道：保持旧 getchar 语义——sys_read_in 阻塞到有字符（键盘路径
         * 自己开中断+hlt），管道对端关闭时返回 -1 = EOF。 */
        char ch;

        if (sys_read_in(&ch, 1) == 1) {
            file->position++;
            return (int)(uint8_t)ch;
        }
        file->eof = 1;
        return EOF;
    }
    if (file->buf_kind == BUF_WRITE) {
        /* 读前先把待写缓冲落盘（update 流） */
        if (file_flush_write(file) == EOF) {
            return EOF;
        }
    }
    if (file->buf_mode == _IONBF) {
        uint8_t ch;
        int n = sys_read(file->fd, &ch, 1);

        if (n < 0) {
            file->error = 1;
            return EOF;
        }
        if (n == 0) {
            file->eof = 1;
            return EOF;
        }
        file->position++;
        return (int)ch;
    }
    buffer = stream_buffer(file);
    if (file->cursor >= file->filled) {
        int n;

        if (file->eof) {
            return EOF;
        }
        n = sys_read(file->fd, buffer, (uint32_t)file->buffer_size);
        if (n < 0) {
            file->error = 1;
            return EOF;
        }
        if (n == 0) {
            file->eof = 1;
            return EOF;
        }
        file->filled = (uint32_t)n;
        file->cursor = 0;
        file->buf_kind = BUF_READ;
    }
    file->position++;
    return (int)buffer[file->cursor++];
}

/* 同步一个流：写缓冲落盘；读预读/回推丢弃，并把内核偏移对齐到逻辑位置。
 * 用于 fflush(FILE*)、setvbuf 切换前。返回 0 或 EOF（errno 已置）。 */
int file_sync_stream(FILE *file)
{
    int need_sync;

    if (file_flush_write(file) == EOF) {
        return EOF;
    }
    need_sync = (file->ungot >= 0) ||
                (file->buf_kind == BUF_READ && file->cursor < file->filled);
    if (need_sync && file->fd >= 0) {
        int result = sys_seek(file->fd, (int)file->position, SEEK_SET);
        if (result < 0) {
            file->error = 1;
            return EOF;
        }
    } else if (file->ungot >= 0) {
        /* 键盘/管道没有文件偏移，没法把已读走的字节塞回去：丢弃回推字符，
         * 逻辑位置按"它已经被消费过"记（position 加回 1，抵消 ungetc 的减 1）。 */
        file->position++;
    }
    file->filled = 0;
    file->cursor = 0;
    file->buf_kind = BUF_EMPTY;
    file->ungot = -1;
    return 0;
}
