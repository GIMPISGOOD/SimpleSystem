/* file.c — 用户侧标准 IO：FILE 池、缓冲、fopen/fread/fwrite/fseek/stdio 扩展
 *
 * 设计（阶段 25：文件 seek + stdio 补全；旧版只有 console 输出、fopen 只认
 * w/只读、没有 fseek/ungetc/setvbuf/tmpfile/remove/rename）：
 *
 *  - FILE 来自 4 槽静态池（FOPEN_MAX），不依赖 malloc；stdin/stdout/stderr 是
 *    另外三个静态对象，永不回收、不关 fd。
 *  - 每个 FILE 有 512 字节内建缓冲（BUFSIZ），或 setvbuf 交来的用户缓冲；
 *    读/写共用同一块。用户缓冲归调用者所有：关闭/切换/FILE 复用时本库不释放。
 *  - position 是"下一个要读/写的逻辑字节偏移"（ftell 直接返回它）：
 *      读：每读一字节 +1；ungetc 回推时 -1。
 *      写：每进缓冲一字节 +1；flush 后不变（append 在 flush 前先 seek 到文件
 *          末尾，把 position 校正成 末尾+待写字节数）。
 *    内核 fd 的真实偏移在"读预读"时领先逻辑位置：
 *        真实偏移 = position + (filled - cursor) + (ungot >= 0 ? 1 : 0)。
 *    从读到写、fseek/fflush 丢弃预读时，用 sys_seek(fd, position, SEEK_SET)
 *    把内核偏移对齐回来（fseek 总是传绝对位置，不用 SEEK_CUR，避免预读干扰）。
 *  - 缓冲模式：文件默认 _IOFBF；stdout 默认 _IOLBF，但 printf/puts/putchar
 *    结束时会把行缓冲里剩下的字节刷掉（__stdio_line_flush），保持旧 libc 的
 *    "输出即时可见"：`printf("name? ")` 没有换行也要马上显示；用户 setvbuf
 *    把 stdout 改成 _IOFBF 后则为真正的全缓冲。stderr 默认 _IONBF；stdin 走
 *    sys_read_in 逐字符（保持旧 getchar 的键盘阻塞/管道 EOF 语义），不经缓冲。
 *  - append 模式：内核只在打开时把 fd 偏移放到末尾，之后 SYS_PWRITE 按当前偏移
 *    写（不会每次强制回末尾）；所以每次落盘前（flush_write/write_direct）先
 *    sys_seek(fd, 0, SEEK_END)。这样即使换成"每次强制末尾"的内核也正确。
 *  - 错误：sys_* 失败时 errno 已由内核包装成负数；用户层只补 EINVAL（参数/
 *    方向/不可 seek）与 EACCES（方向不匹配）。errno 是负的错误码（见 errno.h）。
 *    fopen 的失败判定是 sys_open 返回 < 0，errno 原样透传 FS_ERR_*。
 *  - fseek 限制：位置是 32 位 long（与内核 fd 偏移一致）；SEEK_CUR 做溢出
 *    检查；SEEK_END 交给内核按真实大小算（结果 < 0/溢出由内核返回 -201）。
 *  - tmpfile 在根目录建 TMPxxxx.TMP；没有 unlink-on-close，fclose 不删文件，
 *    需要清理时调用 remove()（见 tmpfile 注释）。
 */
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

/* 三个静态标准流：静态初始化（不依赖 lazy init），指针一开始就有效。
 * stdin：键盘/管道，逐字符直读；stdout：行缓冲（printf 结束由
 * __stdio_line_flush 收尾）；stderr：无缓冲，立刻出。 */
static FILE stdin_file = {
    .used = 1, .fd = STDIN_FD, .readable = 1, .ungot = -1,
    .buf_mode = _IONBF, .buffer = NULL, .buffer_size = FILE_BUFFER_SIZE,
};
static FILE stdout_file = {
    .used = 1, .fd = CONSOLE_FD, .writable = 1, .ungot = -1,
    .buf_mode = _IOLBF, .buffer = NULL, .buffer_size = FILE_BUFFER_SIZE,
};
static FILE stderr_file = {
    .used = 1, .fd = CONSOLE_FD, .writable = 1, .ungot = -1,
    .buf_mode = _IONBF, .buffer = NULL, .buffer_size = FILE_BUFFER_SIZE,
};

FILE *stdin = &stdin_file;
FILE *stdout = &stdout_file;
FILE *stderr = &stderr_file;

static FILE pool[FILE_SLOT_COUNT];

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
static int flush_write(FILE *file)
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
static int write_direct(FILE *file, const uint8_t *data, size_t length)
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
static int put_byte(FILE *file, uint8_t byte)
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
        if (flush_write(file) == EOF) {
            return EOF;
        }
        file->buf_kind = BUF_WRITE;
    }
    buffer[file->filled++] = byte;
    file->position++;
    if (file->buf_mode == _IOLBF && byte == '\n') {
        if (flush_write(file) == EOF) {
            return EOF;
        }
    }
    return (int)byte;
}

/* 读一个字节：返回 0..255，或 EOF（看 feof/ferror 区分）。
 * 顺序：回推字节 → 可读性检查 → stdin 直读 → 待写缓冲先刷 → _IONBF 直读 →
 * 缓冲预读。每消费一字节 position +1。 */
static int get_byte(FILE *file)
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
        if (flush_write(file) == EOF) {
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
static int sync_stream(FILE *file)
{
    int need_sync;

    if (flush_write(file) == EOF) {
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

/* 取一个空闲槽位；满了返回 NULL。 */
static FILE *claim_slot(void)
{
    int i;

    for (i = 0; i < FILE_SLOT_COUNT; i++) {
        if (!pool[i].used) {
            return &pool[i];
        }
    }
    return NULL;
}

/* 把槽位恢复成干净状态（分配/回收共用）：缓冲指针复位，不影响 builtin 内建区。 */
static void reset_slot(FILE *file)
{
    file->used = 0;
    file->fd = -1;
    file->readable = 0;
    file->writable = 0;
    file->append = 0;
    file->error = 0;
    file->eof = 0;
    file->ungot = -1;
    file->buf_kind = BUF_EMPTY;
    file->buf_mode = _IOFBF;
    file->user_buffer = 0;
    file->buffer = NULL;
    file->buffer_size = FILE_BUFFER_SIZE;
    file->filled = 0;
    file->cursor = 0;
    file->position = 0;
}

FILE *fopen(const char *path, const char *mode)
{
    int flags;
    int readable = 0;
    int writable = 0;
    int append = 0;
    int plus = 0;
    int binary = 0;
    const char *p;
    FILE *file;
    int fd;

    if (path == NULL || mode == NULL) {
        errno = EINVAL;
        return NULL;
    }
    /* 首字符决定基本模式；后面只允许一个 '+' 和一个 'b'（任意顺序）。 */
    switch (mode[0]) {
    case 'r':
        flags = (int)SYS_O_RDONLY;
        readable = 1;
        break;
    case 'w':
        flags = (int)(SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC);
        writable = 1;
        break;
    case 'a':
        flags = (int)(SYS_O_WRONLY | SYS_O_CREAT | SYS_O_APPEND);
        writable = 1;
        append = 1;
        break;
    default:
        errno = EINVAL;
        return NULL;
    }
    for (p = mode + 1; *p != '\0'; p++) {
        if (*p == '+') {
            if (plus) {
                errno = EINVAL;
                return NULL;
            }
            plus = 1;
        } else if (*p == 'b') {
            if (binary) {
                errno = EINVAL;
                return NULL;
            }
            binary = 1;
        } else {
            errno = EINVAL;
            return NULL;
        }
    }
    if (plus) {
        flags = (flags & ~(int)SYS_O_ACCESS) | (int)SYS_O_RDWR;
        readable = 1;
        writable = 1;
    }
    file = claim_slot();
    if (file == NULL) {
        errno = EMFILE;
        return NULL;
    }
    fd = sys_open(path, (uint32_t)flags);
    if (fd < 0) {
        /* errno 已由 sys_open 置成负的 FS_ERR_* 码；槽位没动过，直接返回 */
        return NULL;
    }
    reset_slot(file);
    file->used = 1;
    file->fd = fd;
    file->readable = readable;
    file->writable = writable;
    file->append = append;
    if (append) {
        /* "a"/"a+"：逻辑位置先放到末尾（ftell 才准）。内核打开时已把 fd 偏移
         * 放到末尾；这里 seek 一次拿到大小。失败不致命（写前还会再 seek）。 */
        int end = sys_seek(fd, 0, SEEK_END);
        if (end >= 0) {
            file->position = (long)end;
        }
    }
    return file;
}

int fclose(FILE *file)
{
    int result = 0;

    if (file == NULL) {
        errno = EINVAL;
        return EOF;
    }
    if (file->fd == CONSOLE_FD || file->fd == STDIN_FD) {
        /* 标准流是静态对象：不关 fd、不回收槽位；写缓冲刷掉即可（可返回 0）。 */
        if (flush_write(file) == EOF) {
            result = EOF;
        }
        return result;
    }
    if (flush_write(file) == EOF) {
        result = EOF;
    }
    if (file->fd >= 0 && sys_close(file->fd) < 0) {
        result = EOF;
    }
    reset_slot(file);
    return result;
}

int fflush(FILE *file)
{
    int result = 0;
    int i;

    if (file == NULL) {
        /* 刷新所有输出流：池里可写的槽位 + stdout + stderr（控制台流）。
         * 读流不在 NULL 刷新范围内（标准：fflush(NULL) 刷输出流）。 */
        for (i = 0; i < FILE_SLOT_COUNT; i++) {
            if (pool[i].used && pool[i].writable) {
                if (flush_write(&pool[i]) == EOF) {
                    result = EOF;
                }
            }
        }
        if (flush_write(stdout) == EOF) {
            result = EOF;
        }
        if (flush_write(stderr) == EOF) {
            result = EOF;
        }
        return result;
    }
    return sync_stream(file);
}

int fgetc(FILE *file)
{
    if (file == NULL) {
        errno = EINVAL;
        return EOF;
    }
    return get_byte(file);
}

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
        if (write_direct(file, &byte, 1) != 1) {
            return EOF;
        }
        return (int)byte;
    }
    return put_byte(file, byte);
}

/* getc/putc 是函数（userlib.h 声明），不是宏；与 fgetc/fputc 等价。 */
int getc(FILE *file)
{
    return fgetc(file);
}

int putc(int ch, FILE *file)
{
    return fputc(ch, file);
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
        int ch = get_byte(file);

        if (ch == EOF) {
            break;
        }
        out[done++] = (uint8_t)ch;
    }
    return done / size;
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
        int written = write_direct(file, data, total);

        if (written < 0) {
            return 0;
        }
        return (size_t)written / size;
    }
    for (i = 0; i < total; i++) {
        if (put_byte(file, data[i]) == EOF) {
            return i / size;
        }
    }
    return count;
}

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
    if (flush_write(file) == EOF) {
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
    if (flush_write(file) == EOF) {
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

/* remove：删除文件（sys_delete → fs_delete）。成功 0，失败 -1（errno 已置）。
 * 正在被打开的流不追踪；要求调用者自己先 fclose（否则行为由内核决定）。 */
int remove(const char *path)
{
    if (path == NULL) {
        errno = EINVAL;
        return -1;
    }
    return (sys_delete(path) < 0) ? -1 : 0;
}

/* rename：改名/移动（sys_rename → fs_rename）。成功 0，失败 -1（errno 已置）。 */
int rename(const char *old_path, const char *new_path)
{
    if (old_path == NULL || new_path == NULL) {
        errno = EINVAL;
        return -1;
    }
    return (sys_rename(old_path, new_path) < 0) ? -1 : 0;
}

/* tmpfile：本盘没有 /tmp 目录，临时文件直接放根目录，名字用进程内静态计数器
 * 递增：TMP0001.TMP、TMP0002.TMP ...（8.3 合法名），以 "w+" 打开（可读可写，
 * 存在则截断、不存在则新建）。计数器每次程序运行从 1 开始。
 *
 * 注意：本实现没有 unlink-on-close——FILE 里不记路径，fclose 不会删文件，
 * 文件会留在盘上；需要清理时由调用者 remove()（或下一次 tmpfile 争取同名
 * 截断复用；进程重启后计数器回到 1，会覆盖上一轮残留的 TMP0001.TMP）。
 * 4 槽满 / 盘满 / 根目录不可写时返回 NULL，errno 由 fopen 置（EMFILE/ENOSPC...）。 */
FILE *tmpfile(void)
{
    static unsigned int sequence = 0;
    char name[16];
    int attempt;

    for (attempt = 0; attempt < 100; attempt++) {
        unsigned int value = sequence % 9999u + 1u;
        FILE *file;

        sequence = value;
        snprintf(name, sizeof(name), "TMP%04u.TMP", value);
        file = fopen(name, "w+");
        if (file != NULL) {
            return file;
        }
        if (errno != EEXIST) {
            /* 槽满/盘满/只读等：换个名字也一样失败 */
            break;
        }
    }
    return NULL;
}

/* setvbuf：切换缓冲模式。实现比 C 标准宽松——先 sync_stream（写缓冲落盘、
 * 读预读丢弃并同步位置），所以首次 IO 之后也能切（文档里记录为"flush 后可
 * 切换"）；失败返回 -1（errno 已置）。
 *   mode 非法 / buffer!=NULL 且 size==0 → EINVAL；
 *   buffer==NULL：用内建 512 字节缓冲（size 忽略）；
 *   buffer!=NULL：用调用者的缓冲（容量 size；本库不释放它）。
 * stdin 是逐字符直读（sys_read_in），缓冲设置对它不生效（保留可调用、返回 0）。 */
int setvbuf(FILE *file, char *buffer, int mode, size_t size)
{
    if (file == NULL || (mode != _IOFBF && mode != _IOLBF && mode != _IONBF)) {
        errno = EINVAL;
        return -1;
    }
    if (buffer != NULL && size == 0) {
        errno = EINVAL;
        return -1;
    }
    if (sync_stream(file) == EOF) {
        return -1;
    }
    if (buffer == NULL) {
        file->buffer = NULL;
        file->user_buffer = 0;
        file->buffer_size = FILE_BUFFER_SIZE;
    } else {
        file->buffer = (uint8_t *)buffer;
        file->user_buffer = 1;
        file->buffer_size = size;
    }
    file->buf_mode = mode;
    return 0;
}

/* getchar：等价 fgetc(stdin)。stdin 走 sys_read_in（键盘阻塞读一字符并回显；
 * 管道对端关闭返回 -1 = EOF）。ungetc(stdin) 回推的字节优先。 */
int getchar(void)
{
    return fgetc(stdin);
}

/* gets：读一行到 buffer（去掉 '\n'，补 '\0'，超长部分丢弃到行尾）；
 * 返回读到的字符数；一个字符都没读到就 EOF 时返回 -1（userlib.h 的约定；
 * 旧实现这种情况返回 0，ask.c 按 < 0 判断"没读到输入"）。 */
int gets(char *buffer, int capacity)
{
    int at = 0;
    int hit_eof = 0;

    if (buffer == NULL || capacity <= 0) {
        errno = EINVAL;
        return -1;
    }
    for (;;) {
        int ch = getchar();

        if (ch == EOF) {
            hit_eof = 1;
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
    if (at == 0 && hit_eof) {
        return -1;
    }
    return at;
}

/* file.c 与 printf.c 之间的内部接口（不在 userlib.h 里，printf.c 用 extern 声明）：
 * 行缓冲流里还有没刷出的字节时刷一次；非行缓冲/无待写字节直接返回 0。
 * printf/puts/putchar 结束时调用它：旧 libc 的 printf 直接 sys_write，
 * `printf("name? ")` 这种不带换行的提示必须立刻可见；stdout 默认 _IOLBF，
 * 光靠"遇 '\n' 才 flush"会让提示卡到下一行。用户 setvbuf 改成 _IOFBF 后这里
 * 不再刷，就变成真正的全缓冲；_IONBF 本就没有待写字节。 */
int __stdio_line_flush(FILE *file)
{
    if (file != NULL && file->buf_mode == _IOLBF &&
        file->buf_kind == BUF_WRITE && file->filled > 0) {
        return flush_write(file);
    }
    return 0;
}
