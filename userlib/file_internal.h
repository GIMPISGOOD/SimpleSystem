/* file_internal.h — userlib stdio 的内部接口（不对外公开）
 *
 * FILE 的具体布局、缓冲常量和跨文件 helper 只给 file.c/file_io.c/
 * file_read.c/file_write.c/file_pos.c 使用；公开声明仍在 userlib.h。
 */
#ifndef USERLIB_FILE_INTERNAL_H
#define USERLIB_FILE_INTERNAL_H

#include "syscall.h"
#include "userlib.h"

#define FILE_BUFFER_SIZE 512       /* 内建缓冲（= BUFSIZ） */
#define FILE_SLOT_COUNT  FOPEN_MAX /* 4 个用户可打开的文件槽 */
#define CONSOLE_FD       (-2)      /* stdout/stderr：直接写控制台 */
#define STDIN_FD         (-3)      /* stdin：走 sys_read_in（键盘/管道） */
#define WRITE_CHUNK      512       /* 单次 sys_write/sys_pwrite 上限（内核有长度上限） */

enum { BUF_EMPTY = 0, BUF_READ = 1, BUF_WRITE = 2 };

/* 必须与 userlib.h 的 FILE 不透明声明（typedef struct file FILE）对应。
 * ungot 用 int：-1 表示没有回推字节，0..255 是回推的字符。 */
struct file {
    int      used;
    int      fd;            /* >= 0：文件 fd；CONSOLE_FD / STDIN_FD：固定设备流 */
    int      readable;
    int      writable;
    int      append;
    int      error;
    int      eof;
    int      ungot;
    int      buf_kind;      /* BUF_EMPTY / BUF_READ / BUF_WRITE */
    int      buf_mode;      /* _IOFBF / _IOLBF / _IONBF */
    int      user_buffer;   /* 1 = buffer 是 setvbuf 交来的用户缓冲（不释放） */
    uint8_t *buffer;        /* NULL = 用内建 builtin */
    size_t   buffer_size;   /* 当前缓冲容量（_IONBF 时仅记录，不使用） */
    uint32_t filled;        /* 读：缓冲里有效字节数；写：待落盘字节数 */
    uint32_t cursor;        /* 读：下一个要取的缓冲下标 */
    long     position;      /* 逻辑位置（下一个要读/写的字节偏移） */
    uint8_t  builtin[FILE_BUFFER_SIZE];
};

/* file_io.c：缓冲/读写底层（file_flush_write 等失败时置 errno 与 error） */
int file_flush_write(FILE *file);
int file_write_direct(FILE *file, const uint8_t *data, size_t length);
int file_put_byte(FILE *file, uint8_t byte);
int file_get_byte(FILE *file);
int file_sync_stream(FILE *file);

#endif
