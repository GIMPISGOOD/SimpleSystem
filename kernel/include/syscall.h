/* syscall.h — 用户程序与内核之间的系统调用 ABI（int 0x80）
 *
 * 调用约定（和 Linux i386 一个路子：参数全走寄存器，不用压栈）：
 *     eax = 调用号
 *     ebx = 参数 1，ecx = 参数 2，edx = 参数 3
 *     返回值放在 eax
 *
 * 用户侧的全部“汇编”就是一条 int 0x80，没有任何库：
 *     mov eax, SYS_WRITE
 *     mov ebx, buffer
 *     mov ecx, length
 *     int 0x80
 *
 * 返回值约定：>= 0 表示成功（SYS_WRITE 返回写入的字节数，SYS_READ 返回读到
 * 的字节数，SYS_OPEN 返回 fd），< 0 是错误码。内核永远不会直接解引用用户指针：
 * 它先逐页查页表（paging_user_range_ok），越界就返回 SYS_ERR_FAULT。
 */
#ifndef KERNEL_SYSCALL_H
#define KERNEL_SYSCALL_H

#include "types.h"

/* ---- 调用号 ---- */
#define SYS_EXIT   1       /* exit(status)：结束程序，status 成为 run 命令看到的退出码 */
#define SYS_WRITE  2       /* write(buffer, length)：输出 length 个字节，不认 '\0' */
#define SYS_OPEN   3       /* open(path, flags)：flags 见下面的 SYS_O_* */
#define SYS_READ   4       /* read(fd, buffer, length)：顺序读，返回字节数，0 = EOF */
#define SYS_CLOSE  5       /* close(fd) */
#define SYS_BRK    6       /* brk(address)：堆末尾推到 address，返回新的末尾（0 = 查询） */
#define SYS_FWRITE 7       /* fwrite(path, buffer, length)：整文件覆盖写（<= 512 KiB） */
#define SYS_PWRITE 8       /* pwrite(fd, buffer, length)：按 fd 的位置写（追加/覆盖） */
#define SYS_PIPE     9     /* pipe()：新建一个管道，返回 0..3（-1 = 槽位满了） */
#define SYS_PIPE_CLOSE 10  /* pipe_close(id, side)：side 0 = 读端，1 = 写端 */
#define SYS_READ_IN  11    /* read_in(buffer, length)：从 stdin 管道读（0 = 暂无数据） */
#define SYS_SEEK   12      /* seek(fd, offset, whence)：0 SET / 1 CUR / 2 END，返回新位置 */
#define SYS_DELETE 13      /* delete(path)：删除文件（等价 fs_delete） */
#define SYS_RENAME 14      /* rename(old_path, new_path)：改名（等价 fs_rename） */
#define SYS_TIME   15      /* time()：RTC 的 Unix 秒（失败 < 0） */
#define SYS_TICKS  16      /* ticks()：开机以来的 PIT 节拍数（100 Hz） */
#define SYS_MMAP   17      /* mmap(addr, length, prot, flags)：匿名映射，返回地址 */
#define SYS_MUNMAP 18      /* munmap(addr, length)：解除匿名映射 */
#define SYS_MPROTECT 19    /* mprotect(addr, length, prot)：改匿名映射权限 */
#define SYS_STAT   20      /* stat(path, buf)：文件元数据 */
#define SYS_FSTAT  21      /* fstat(fd, buf)：fd 的元数据 */
#define SYS_DUP    22      /* dup(fd)：复制 fd（共享文件对象） */
#define SYS_DUP2   23      /* dup2(oldfd, newfd)：复制到指定 fd */
#define SYS_FCNTL  24      /* fcntl(fd, cmd, arg) */
#define SYS_GETDENTS 25    /* getdents(fd, buf, count)：目录 fd 读条目 */
#define SYS_CHDIR  26      /* chdir(path)：切换当前目录 */
#define SYS_GETCWD 27      /* getcwd(buf, size)：读当前目录 */

/* ---- SYS_MMAP 的 prot / flags（阶段 27；值尽量跟 Linux 一致，方便用户程序）---- */
#define SYS_PROT_NONE   0u
#define SYS_PROT_READ   1u
#define SYS_PROT_WRITE  2u
#define SYS_PROT_EXEC   4u
#define SYS_MAP_SHARED    1u
#define SYS_MAP_PRIVATE   2u
#define SYS_MAP_FIXED     0x10u
#define SYS_MAP_ANONYMOUS 0x20u

/* ---- SYS_OPEN 的 flags ----
 *
 * 低两位是打开模式，其余是动作位，和 stdio 的 fopen 模式一一对应：
 *   "r"  = READ                    "w"  = WRONLY | CREAT | TRUNC
 *   "a"  = WRONLY | CREAT | APPEND "r+" = RDWR
 *   "w+" = RDWR | CREAT | TRUNC    "a+" = RDWR | CREAT | APPEND
 * 兼容老代码：`flags == SYS_O_WRONLY`（即裸 1）仍按"新建/清空后写"处理。 */
#define SYS_O_RDONLY   0u
#define SYS_O_WRONLY   1u
#define SYS_O_RDWR     2u
#define SYS_O_ACCESS   3u   /* 模式位掩码 */
#define SYS_O_CREAT    4u
#define SYS_O_TRUNC    8u
#define SYS_O_APPEND   16u
#define SYS_O_DIRECTORY 32u  /* 打开目录（不开目录时打开目录返回 FS_ERR_IS_DIR） */

/* ---- fcntl 命令与 fd 标志（阶段 28a）---- */
#define SYS_F_GETFD    1
#define SYS_F_SETFD    2
#define SYS_F_GETFL    3
#define SYS_F_SETFL    4
#define SYS_FD_CLOEXEC 1u

/* ---- stat 结构（阶段 28；userlib/sys/stat.h 有同布局的 struct stat）---- */
typedef struct {
    uint32_t st_size;
    uint32_t st_mode;
    uint32_t st_uid;
    uint32_t st_gid;
    uint32_t st_mtime;
    uint32_t st_pad;
} sys_stat_t;

/* ---- 目录项（阶段 28a；userlib/sys/dirent.h 有同布局包装）---- */
typedef struct {
    char     name[256];
    uint32_t size;
    uint32_t attr;
} sys_dirent_t;

/* ---- 错误码 ---- */
#define SYS_ERR_INVALID -201   /* 不认识的调用号 */
#define SYS_ERR_FAULT -202   /* 缓冲区不在程序自己的地址范围里 */
#define SYS_ERR_NO_FD -203   /* fd 无效或进程的文件表满了 */
#define SYS_ERR_INVAL -501   /* mmap/munmap/mprotect 的参数或区间不合法（ENOMEM 仍走 PROC_ERR_MEM -302） */
/* 其余负数原样来自文件系统（FS_ERR_NOT_FOUND = -101 之类），用户只看 < 0 即可 */

/* ---- 内核侧：安装 int 0x80 的门与处理函数 ---- */
/* 返回 0 = 门已装好且确认是中断门（系统调用在 IF=0 下执行）；
 * -1 = 门类型不对——那意味着"无锁"的前提不成立，启动自检会把它报出来。 */
int syscall_init(void);

/* 用户侧的 errno：定义在 userlib/errors.c。内核从不定义也不使用它——只是同一个
 * 头被两边共享，所以这里只声明（内核链接不会因为一个未使用的声明变胖）。
 *
 * 阶段 26 起 errno 是标准正数：下面的内联包装在调用失败时调 errno_set_kernel()，
 * 把负的内核错误码转成正 errno（转换表与兜底都在 userlib/errors.c）。内核本身
 * 仍然返回负数，不引入第二套错误码；这些内联函数只在用户程序里实例化。 */
extern int errno;
void errno_set_kernel(int code);

/* ---- 用户侧：程序直接调用这两个包装，编译器会内联成一条 int 0x80 ---- */
static inline int sys_write(const char *buffer, uint32_t length)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_WRITE), "b"(buffer), "c"(length)
                         : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

static inline int sys_open(const char *path, uint32_t flags)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_OPEN), "b"(path), "c"(flags)
                         : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

static inline int sys_read(int fd, void *buffer, uint32_t length)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_READ), "b"((uint32_t)fd), "c"(buffer), "d"(length)
                         : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

static inline int sys_close(int fd)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_CLOSE), "b"((uint32_t)fd)
                         : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

/* 以写模式打开：新建文件，或者把已有文件清空 */
static inline int sys_open_write(const char *path)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_OPEN), "b"(path),
                           "c"(SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC)
                         : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

static inline int sys_seek(int fd, int offset, int whence)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_SEEK), "b"(fd), "c"(offset), "d"(whence)
                         : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

static inline int sys_delete(const char *path)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_DELETE), "b"(path)
                         : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

static inline int sys_rename(const char *old_path, const char *new_path)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_RENAME), "b"(old_path), "c"(new_path)
                         : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

static inline int sys_time(void)
{
    int result;

    __asm__ __volatile__("int $0x80" : "=a"(result) : "a"(SYS_TIME) : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

static inline uint32_t sys_ticks(void)
{
    uint32_t result;

    __asm__ __volatile__("int $0x80" : "=a"(result) : "a"(SYS_TICKS) : "memory");
    return result;
}

/* 往 fd 当前位置写，返回写入字节数（<0 = 错误） */
static inline int sys_pwrite(int fd, const void *buffer, uint32_t length)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_PWRITE), "b"(fd), "c"(buffer), "d"(length)
                         : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

static inline int sys_pipe(void);

static inline int sys_pipe_close(int id, int side)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_PIPE_CLOSE), "b"(id), "c"(side)
                         : "memory");
    return result;
}

/* 从 stdin 管道读；0 = 暂时没数据，-1 = 对端已关闭 */
static inline int sys_read_in(void *buffer, uint32_t length)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_READ_IN), "b"(buffer), "c"(length)
                         : "memory");
    return result;
}

static inline int sys_pipe(void)
{
    int result;

    __asm__ __volatile__("int $0x80" : "=a"(result) : "a"(SYS_PIPE) : "memory");
    return result;
}

static inline int sys_fwrite(const char *path, const void *buffer, uint32_t length)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_FWRITE), "b"(path), "c"(buffer), "d"(length)
                         : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

static inline int sys_brk(uint32_t address)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_BRK), "b"(address)
                         : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

/* 匿名映射（阶段 27）：成功返回映射地址（>= 0），失败返回负数并设置 errno。 */
static inline int sys_mmap(void *address, uint32_t length, uint32_t prot,
                           uint32_t flags)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_MMAP), "b"(address),
                           "c"(length), "d"(prot), "S"(flags)
                         : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

static inline int sys_munmap(void *address, uint32_t length)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_MUNMAP), "b"(address),
                           "c"(length)
                         : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

static inline int sys_mprotect(void *address, uint32_t length, uint32_t prot)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_MPROTECT), "b"(address),
                           "c"(length), "d"(prot)
                         : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

static inline int sys_stat(const char *path, void *buffer)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_STAT), "b"(path), "c"(buffer)
                         : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

static inline int sys_fstat(int fd, void *buffer)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_FSTAT), "b"(fd), "c"(buffer)
                         : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

static inline int sys_dup(int fd)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_DUP), "b"(fd)
                         : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

static inline int sys_dup2(int oldfd, int newfd)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_DUP2), "b"(oldfd), "c"(newfd)
                         : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

static inline int sys_fcntl(int fd, int command, uint32_t argument)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_FCNTL), "b"(fd), "c"(command), "d"(argument)
                         : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

static inline int sys_getdents(int fd, void *buffer, uint32_t count)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_GETDENTS), "b"(fd), "c"(buffer), "d"(count)
                         : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

static inline int sys_chdir(const char *path)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_CHDIR), "b"(path)
                         : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

static inline int sys_getcwd(char *buffer, uint32_t size)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_GETCWD), "b"(buffer), "c"(size)
                         : "memory");
    if (result < 0) {
        errno_set_kernel(result);
    }
    return result;
}

static inline void sys_exit(int status)
{
    __asm__ __volatile__("int $0x80"
                         :
                         : "a"(SYS_EXIT), "b"(status)
                         : "memory");

    /* 正常情况不会走到这里：user_exit() 已经把栈恢复到内核里去了。
     * 万一真的返回（比如内核改坏了），原地停住，别让 CPU 跑飞。 */
    for (;;) {
    }
}

#endif /* KERNEL_SYSCALL_H */
