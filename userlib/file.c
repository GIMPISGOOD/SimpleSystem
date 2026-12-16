/* file.c — 用户侧标准 IO 核心：FILE 池、fopen/fclose/fflush 与管理接口
 *
 * file_io.c 负责底层读写与刷新，file_read.c/file_write.c/file_pos.c 分别实现
 * 读取、写入与定位接口。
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
 *    写（不会每次强制回末尾）；所以每次落盘前（file_flush_write/file_write_direct）
 *    先 sys_seek(fd, 0, SEEK_END)。这样即使换成"每次强制末尾"的内核也正确。
 *  - 错误：sys_* 失败时 errno 已由内核包装成负数；用户层只补 EINVAL（参数/
 *    方向/不可 seek）与 EACCES（方向不匹配）。errno 是负的错误码（见 errno.h）。
 *    fopen 的失败判定是 sys_open 返回 < 0，errno 原样透传 FS_ERR_*。
 *  - fseek 限制：位置是 32 位 long（与内核 fd 偏移一致）；SEEK_CUR 做溢出
 *    检查；SEEK_END 交给内核按真实大小算（结果 < 0/溢出由内核返回 -201）。
 *  - tmpfile 在根目录建 TMPxxxx.TMP；没有 unlink-on-close，fclose 不删文件，
 *    需要清理时调用 remove()（见 tmpfile 注释）。
 */
#include "file_internal.h"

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
        if (file_flush_write(file) == EOF) {
            result = EOF;
        }
        return result;
    }
    if (file_flush_write(file) == EOF) {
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
                if (file_flush_write(&pool[i]) == EOF) {
                    result = EOF;
                }
            }
        }
        if (file_flush_write(stdout) == EOF) {
            result = EOF;
        }
        if (file_flush_write(stderr) == EOF) {
            result = EOF;
        }
        return result;
    }
    return file_sync_stream(file);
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

/* setvbuf：切换缓冲模式。实现比 C 标准宽松——先 file_sync_stream（写缓冲落盘、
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
    if (file_sync_stream(file) == EOF) {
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
        return file_flush_write(file);
    }
    return 0;
}
