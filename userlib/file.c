/* file.c — 带缓冲的文件流（FILE / fopen / fgets / fwrite …）
 *
 * 为什么值得做：现在每次 sys_read 都要走一遍路径解析 + 簇链查找，逐字节读一个
 * 2.9 KiB 的文件就是几百次系统调用。FILE 把这里变成"一次读 512 字节，慢慢取"。
 *
 * 约定（与 C 标准库一致的部分）：fopen 的 "r"/"w"、fgets 保留换行、fread 返回
 * 元素个数、feof/ferror、fclose 会 flush。不一致的部分：
 *   - 没有 fseek（内核没有 SEEK），只有 ftell；
 *   - FILE 来自一个 4 槽的静态池，不是 malloc（fopen 失败返回 NULL）；
 *   - stdin 还不存在（键盘还不是 fd）——那是管道/终端那一批的事；
 *   - stdout/stderr 是"控制台流"：fd 记作 CONSOLE_FD，写时直接 SYS_WRITE。
 *
 * 依赖系统调用，所以只能端到端测（纯函数层在 string/ctype/stdlib/format/alloc）。
 */
#include "syscall.h"
#include "userlib.h"

#define FILE_BUFFER_SIZE 512
#define FILE_SLOTS       4

#define CONSOLE_FD (-2)

#define FILE_READ  1
#define FILE_WRITE 2

struct file {
    int      used;
    int      fd;
    int      mode;
    int      error;
    int      eof;
    uint32_t position;                   /* 逻辑上已经读/写了多少字节 */
    uint32_t filled;                     /* 缓冲里有多少有效字节（读模式） */
    uint32_t cursor;                     /* 缓冲里下一个可用的位置 */
    uint8_t  buffer[FILE_BUFFER_SIZE];
};

static FILE pool[FILE_SLOTS];

/* 控制台流：写满一块或遇到换行就刷出去，行为跟行缓冲的终端一致 */
static FILE console_out;
static int  console_ready;

FILE *stdout;
FILE *stderr;

static FILE *claim_slot(void)
{
    for (int i = 0; i < FILE_SLOTS; i++) {
        if (!pool[i].used) {
            return &pool[i];
        }
    }
    return 0;
}

static void release_slot(FILE *file)
{
    file->used = 0;
    file->fd = 0;
    file->mode = 0;
    file->error = 0;
    file->eof = 0;
    file->position = 0;
    file->filled = 0;
    file->cursor = 0;
}

static int flush(FILE *file)
{
    if (file->mode != FILE_WRITE || file->filled == 0) {
        return 0;
    }
    if (file->fd == CONSOLE_FD) {
        sys_write((const char *)file->buffer, file->filled);
    } else {
        int written = sys_pwrite(file->fd, file->buffer, file->filled);
        if (written < 0) {
            errno = written;
            file->error = 1;
            file->filled = 0;
            return EOF;
        }
    }
    file->filled = 0;
    file->cursor = 0;
    return 0;
}

static int put_byte(FILE *file, uint8_t byte)
{
    file->buffer[file->filled++] = byte;
    file->position++;
    if (file->filled == FILE_BUFFER_SIZE ||
        (file->fd == CONSOLE_FD && byte == '\n')) {
        return flush(file);
    }
    return 0;
}

/* 读一个字节；EOF 返回 -1（同时置 eof/error） */
static int get_byte(FILE *file)
{
    if (file->cursor >= file->filled) {
        if (file->eof) {
            return EOF;
        }
        int count = sys_read(file->fd, file->buffer, FILE_BUFFER_SIZE);
        if (count < 0) {
            file->error = 1;
            return EOF;
        }
        if (count == 0) {
            file->eof = 1;
            return EOF;
        }
        file->filled = (uint32_t)count;
        file->cursor = 0;
    }
    file->position++;
    return file->buffer[file->cursor++];
}

FILE *fopen(const char *path, const char *mode)
{
    int write_mode = (mode != 0 && mode[0] == 'w');
    int fd;

    if (!console_ready) {
        console_out.used = 1;
        console_out.fd = CONSOLE_FD;
        console_out.mode = FILE_WRITE;
        console_ready = 1;
        stdout = &console_out;
        stderr = &console_out;
    }

    FILE *file = claim_slot();
    if (file == 0) {
        return 0;
    }

    if (write_mode) {
        fd = sys_open_write(path);
    } else {
        fd = sys_open(path, 0);
    }
    if (fd < 0) {
        errno = fd;                      /* 负数：strerror 会归一化符号 */
        return 0;
    }

    file->used = 1;
    file->fd = fd;
    file->mode = write_mode ? FILE_WRITE : FILE_READ;
    file->error = 0;
    file->eof = 0;
    file->position = 0;
    file->filled = 0;
    file->cursor = 0;
    return file;
}

int fclose(FILE *file)
{
    if (file == 0) {
        return EOF;
    }
    if (file->mode == FILE_WRITE) {
        flush(file);
    }
    if (file->fd == CONSOLE_FD) {
        return 0;                        /* 控制台流不归 fopen 管，别回收它 */
    }
    sys_close(file->fd);
    release_slot(file);
    return 0;
}

int fflush(FILE *file)
{
    if (file == 0) {
        return flush(&console_out);
    }
    return flush(file);
}

int fgetc(FILE *file)
{
    if (file == 0) {
        return EOF;
    }
    return get_byte(file);
}

int fputc(int ch, FILE *file)
{
    if (file == 0) {
        return EOF;
    }
    if (file->mode != FILE_WRITE) {
        file->error = 1;
        return EOF;
    }
    return (put_byte(file, (uint8_t)ch) == 0) ? (ch & 0xFF) : EOF;
}

char *fgets(char *buffer, int capacity, FILE *file)
{
    int at = 0;

    if (buffer == 0 || capacity <= 1 || file == 0) {
        return 0;
    }
    while (at + 1 < capacity) {
        int ch = get_byte(file);
        if (ch < 0) {
            break;
        }
        buffer[at++] = (char)ch;
        if (ch == '\n') {
            break;
        }
    }
    if (at == 0) {
        return 0;                        /* EOF 且一个字节都没读到 */
    }
    buffer[at] = '\0';
    return buffer;
}

int fputs(const char *text, FILE *file)
{
    if (text == 0 || file == 0) {
        return EOF;
    }
    while (*text != '\0') {
        if (fputc(*text++, file) == EOF) {
            return EOF;
        }
    }
    return 0;
}

size_t fread(void *destination, size_t size, size_t count, FILE *file)
{
    uint8_t *out = (uint8_t *)destination;
    size_t total = size * count;
    size_t done = 0;

    if (destination == 0 || file == 0 || total == 0) {
        return 0;
    }
    while (done < total) {
        int ch = get_byte(file);
        if (ch < 0) {
            break;
        }
        out[done++] = (uint8_t)ch;
    }
    return (size == 0) ? 0 : (done / size);
}

size_t fwrite(const void *source, size_t size, size_t count, FILE *file)
{
    const uint8_t *in = (const uint8_t *)source;
    size_t total = size * count;

    if (source == 0 || file == 0 || total == 0) {
        return 0;
    }
    for (size_t i = 0; i < total; i++) {
        if (fputc(in[i], file) == EOF) {
            return (size == 0) ? 0 : (i / size);
        }
    }
    return count;
}

long ftell(FILE *file)
{
    return (file == 0) ? -1 : (long)file->position;
}

int feof(FILE *file)
{
    return (file != 0) && file->eof;
}

int ferror(FILE *file)
{
    return (file != 0) && file->error;
}

/* stdin：内核在 pipe_in < 0 时会从键盘读一个字符（并回显） */
int getchar(void)
{
    char ch;

    return (sys_read_in(&ch, 1) == 1) ? (uint8_t)ch : EOF;
}

/* 读一行（去掉换行，结尾补 '\0'）；返回读到的字符数，EOF 返回 -1 */
int gets(char *buffer, int capacity)
{
    int at = 0;

    if (buffer == 0 || capacity <= 0) {
        return -1;
    }
    for (;;) {
        int ch = getchar();

        if (ch < 0) {
            break;
        }
        if (ch == '\n') {
            break;
        }
        if (at + 1 < capacity) {
            buffer[at++] = (char)ch;
        }
    }
    buffer[at] = '\0';
    return at;
}
