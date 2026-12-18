/* syscall.c — int 0x80 的分发与实现
 *
 * 入口桩在 isr.asm（_isr_syscall），它会和普通中断一样压出一个 registers_t，
 * 然后走 isr_dispatch()。这里注册的处理函数只需要读 eax/ebx/ecx 这几个通用
 * 寄存器，不需要碰用户栈指针。
 */
#include "syscall.h"
#include "console.h"
#include "fat16.h"
#include "idt.h"
#include "paging.h"
#include "io.h"
#include "keyboard.h"
#include "pipe.h"
#include "proc.h"
#include "program.h"
#include "rtc.h"
#include "string.h"
#include "time.h"
#include "types.h"

/* 用户缓冲区必须整段落在 ring 3 可访问的页里（页表项的 U 位）。
 *
 * M1 这里做的是"地址是否落在程序窗口或用户栈的范围内"——那只是约定，
 * 内核仍然会照着用户给的指针读；现在问的是页表本身，M2 之前的那种
 * "ring 3 写 0x9000"在两层上同时被挡住：#PF 与 SYS_ERR_FAULT。
 * SYS_WRITE 只读用户内存，所以不要求可写（need_write = 0）。 */
static int user_buffer_ok(uint32_t address, uint32_t length)
{
    return paging_user_range_ok(address, length, 0);
}

/* 把用户传进来的路径字符串拷进内核缓冲。逐个字符校验页表（路径最长 512 字节，
 * 这点开销无所谓），必须在内核缓冲装满之前遇到 '\0'。 */
static int copy_user_string(uint32_t address, char *out, uint32_t capacity)
{
    for (uint32_t i = 0; i < capacity; i++) {
        uint32_t at = address + i;

        if (at < address) {
            return 0;                              /* 地址回绕 */
        }
        if (!paging_user_range_ok(at, 1, 0)) {
            return 0;
        }
        out[i] = *(const char *)(uintptr_t)at;
        if (out[i] == '\0') {
            return 1;
        }
    }
    return 0;                                      /* 太长或者没有结束符 */
}

/* 把用户路径拷进内核并按当前进程 cwd 归一化成绝对路径 */
static int copy_user_path(uint32_t user_path, char *out, uint32_t capacity)
{
    char raw[FS_PATH_MAX];

    if (!copy_user_string(user_path, raw, sizeof(raw))) {
        return SYS_ERR_FAULT;
    }
    if (!proc_resolve_path(raw, out, capacity)) {
        return FS_ERR_BAD_NAME;
    }
    return 0;
}

static int handle_open(uint32_t user_path, uint32_t flags)
{
    char path[FS_PATH_MAX];
    int resolved = copy_user_path(user_path, path, sizeof(path));

    if (resolved != 0) {
        return resolved;
    }
    /* flags 的完整语义（access 位、CREAT/TRUNC/APPEND、裸 1 的旧 ABI 兼容）
     * 在 proc_fd_open_flags 里统一翻译，定义见 kernel/include/syscall.h。 */
    return proc_fd_open_flags(path, flags);
}

/* seek(fd, offset, whence)：offset 是 int32_t（可为负），whence 0 SET / 1 CUR /
 * 2 END。成功返回新位置（>= 0），错误码约定见 proc_fd_seek 的注释。 */
static int handle_seek(int fd, int32_t offset, int whence)
{
    return proc_fd_seek(fd, offset, whence);
}

static int handle_read(uint32_t fd, uint32_t buffer, uint32_t length)
{
    /* SYS_READ 是内核**写**用户内存，所以要可写（need_write = 1） */
    if (!paging_user_range_ok(buffer, length, 1)) {
        return SYS_ERR_FAULT;
    }
    return proc_fd_read((int)fd, (void *)(uintptr_t)buffer, length);
}

/* 从 stdin 管道读。0 = 暂时没数据（D1c 会在这里让出 CPU），-1 = EOF */
static int handle_read_in(uint32_t buffer, uint32_t length)
{
    int id = proc_pipe_in();

    if (id < 0) {
        /* 没接管道：从键盘读**一个**字符。
         * length==1 是 getchar()/gets() 这类交互式读：由内核回显、退格擦掉
         * 上一个字符（一行一行地读会把状态存在内核里，而 getchar() 本来
         * 就是逐字符的）。
         * 批量读（length>1，如 more/grep/wc 从 stdin 复制或过滤）不回显：
         * 调用者会把数据再写到 stdout，内核再回显一次就会出现 "ee" 这种双份；
         * 退格也原样交给调用者自己处理。 */
        int echo = (length == 1);

        if (!paging_user_range_ok(buffer, 1, 1)) {
            return SYS_ERR_FAULT;
        }
        for (;;) {
            int ch = keyboard_poll();

            if (ch < 0) {
                /* 系统调用跑在 IF=0 下（0x80 是中断门），键盘 IRQ1 根本进不来。
                 * 等键时必须开中断 + hlt：下一个键或节拍把我们叫醒再关回去。
                 * 这是"用户进程读键盘"和"shell 读键盘"最大的区别。 */
                cpu_sti();
                cpu_hlt();
                cpu_cli();
                continue;
            }
            if (ch == '\b' && echo) {
                console_putc('\b');
                continue;
            }
            ((char *)(uintptr_t)buffer)[0] = (char)ch;
            if (echo) {
                console_putc((char)ch);
            }
            return 1;
        }
    }
    if (!paging_user_range_ok(buffer, length, 1)) {
        return SYS_ERR_FAULT;
    }
    for (;;) {
        int count = pipe_read(id, (void *)(uintptr_t)buffer, length);

        if (count != 0) {
            return count;                /* >0 有数据；-1 = EOF */
        }
        if (!pipe_wait_readable(id, 1000)) {
            return 0;                    /* 超时兜底：别真的挂死 */
        }
    }
}

/* 按 fd 写：缓冲来自用户空间，内核要读它 */
static int handle_pwrite(uint32_t fd, uint32_t buffer, uint32_t length)
{
    if (length > PROGRAM_MAX_BYTES) {
        return SYS_ERR_FAULT;
    }
    if (!paging_user_range_ok(buffer, length, 0)) {
        return SYS_ERR_FAULT;
    }
    return proc_fd_write((int)fd, (const void *)(uintptr_t)buffer, length);
}

/* 整文件覆盖写：路径与数据都来自用户空间，两边都要验 */
static int handle_fwrite(uint32_t user_path, uint32_t buffer, uint32_t length)
{
    char path[FS_PATH_MAX];
    int resolved;

    if (length > PROGRAM_MAX_BYTES) {
        return SYS_ERR_FAULT;
    }
    resolved = copy_user_path(user_path, path, sizeof(path));
    if (resolved != 0) {
        return resolved;
    }
    /* 内核要**读**用户缓冲，所以 need_write = 0 */
    if (!paging_user_range_ok(buffer, length, 0)) {
        return SYS_ERR_FAULT;
    }
    return fs_write(path, (const void *)(uintptr_t)buffer, length);
}

/* 删除文件：路径从用户空间拷进内核再调 fs_delete（只读文件/目录/只读父目录
 * 由 FS 层按 FS_ERR_* 拒绝，这里原样返回）。 */
static int handle_delete(uint32_t user_path)
{
    char path[FS_PATH_MAX];
    int resolved = copy_user_path(user_path, path, sizeof(path));

    if (resolved != 0) {
        return resolved;
    }
    return fs_delete(path);
}

/* 改名：旧路径与新路径都来自用户空间，两次都过 copy_user_string；验证失败
 * 返回 SYS_ERR_FAULT，不碰磁盘。 */
static int handle_rename(uint32_t user_old_path, uint32_t user_new_path)
{
    char old_path[FS_PATH_MAX];
    char new_path[FS_PATH_MAX];
    int resolved;

    resolved = copy_user_path(user_old_path, old_path, sizeof(old_path));
    if (resolved != 0) {
        return resolved;
    }
    resolved = copy_user_path(user_new_path, new_path, sizeof(new_path));
    if (resolved != 0) {
        return resolved;
    }
    return fs_rename(old_path, new_path);
}

static int handle_close(uint32_t fd)
{
    return proc_fd_close((int)fd);
}

static int handle_write(uint32_t buffer, uint32_t length)
{
    int pipe_out = proc_pipe_out();

    if (pipe_out >= 0) {
        if (!paging_user_range_ok(buffer, length, 0)) {
            return SYS_ERR_FAULT;
        }
        for (;;) {
            int written = pipe_write(pipe_out, (const void *)(uintptr_t)buffer, length);
            if (written != 0) {
                return written;          /* >0 写完；-1 = 没有读者 */
            }
            if (!pipe_wait_writable(pipe_out, 1000)) {
                return 0;                /* 超时兜底 */
            }
        }
    }

    const char *text = (const char *)(uintptr_t)buffer;

    if (!user_buffer_ok(buffer, length)) {
        return SYS_ERR_FAULT;
    }
    for (uint32_t i = 0; i < length; i++) {
        console_putc(text[i]);
    }
    return (int)length;
}

/* SYS_TIME：读 RTC，字段当 UTC 转 Unix 秒（RTC 的两位年份在 rtc_read 里已经
 * 按 2000..2099 展开）。RTC 读失败或时间超出 32 位有符号 time_t 都返回 -1，
 * 用户侧 time() 会把它当 (time_t)-1 失败。 */
static int handle_time(void)
{
    rtc_time_t now;
    int32_t seconds;

    if (rtc_read(&now) != 0) {
        return -1;
    }
    if (rtc_unix_time(&now, &seconds) != 0) {
        return -1;
    }
    return (int)seconds;
}

/* SYS_TICKS：开机以来的 PIT 节拍（100 Hz）。用户侧 sys_ticks 按 uint32_t 读，
 * 这里转 int 只是走统一返回值通道：约 248 天后当作 int 是负数，但位模式不变；
 * 约 497 天后 uint32 回绕（玩具系统不打算跑那么久）。 */
static int handle_ticks(void)
{
    return (int)time_ticks();
}

/* 阶段 28a：stat/fstat/dup/dup2/fcntl/getdents/chdir/getcwd */
static int handle_stat(uint32_t user_path, uint32_t user_buf)
{
    char path[FS_PATH_MAX];
    sys_stat_t stat;
    int result;

    if (!paging_user_range_ok(user_buf, sizeof(stat), 1)) {
        return SYS_ERR_FAULT;
    }
    result = copy_user_path(user_path, path, sizeof(path));
    if (result != 0) {
        return result;
    }
    result = proc_stat_path(path, &stat);
    if (result == 0) {
        memcpy((void *)(uintptr_t)user_buf, &stat, sizeof(stat));
    }
    return result;
}

static int handle_fstat(uint32_t fd, uint32_t user_buf)
{
    sys_stat_t stat;
    int result;
    int fileno = (int)fd;

    if (!paging_user_range_ok(user_buf, sizeof(stat), 1)) {
        return SYS_ERR_FAULT;
    }
    result = proc_fstat_fd(fileno, &stat);
    if (result == 0) {
        memcpy((void *)(uintptr_t)user_buf, &stat, sizeof(stat));
    }
    return result;
}

static int handle_getdents(uint32_t fd, uint32_t user_buf, uint32_t count)
{
    uint32_t bytes;

    if (count > 32) {
        return SYS_ERR_INVAL;
    }
    bytes = count * (uint32_t)sizeof(sys_dirent_t);
    if (bytes > 0 && !paging_user_range_ok(user_buf, bytes, 1)) {
        return SYS_ERR_FAULT;
    }
    return proc_fd_getdents((int)fd, (void *)(uintptr_t)user_buf, (int)count);
}

static int handle_chdir(uint32_t user_path)
{
    char raw[FS_PATH_MAX];

    if (!copy_user_string(user_path, raw, sizeof(raw))) {
        return SYS_ERR_FAULT;
    }
    return proc_chdir(raw);
}

static int handle_getcwd(uint32_t user_buf, uint32_t size)
{
    uint32_t capacity = (size > FS_PATH_MAX) ? FS_PATH_MAX : size;

    if (capacity == 0) {
        return SYS_ERR_INVAL;
    }
    if (!paging_user_range_ok(user_buf, capacity, 1)) {
        return SYS_ERR_FAULT;
    }
    return proc_getcwd((char *)(uintptr_t)user_buf, capacity);
}

/* isr_dispatch() 调到这里时，栈帧属于“用户态进来的中断”，
 * 返回值写回 regs->eax 就是用户看到的返回值。 */
static int syscall_dispatch(registers_t *regs)
{
    switch (regs->eax) {
    case SYS_EXIT:
        proc_exit((int)regs->ebx);             /* 不返回：切到别的进程 */
        break;
    case SYS_WRITE:
        regs->eax = (uint32_t)handle_write(regs->ebx, regs->ecx);
        break;
    case SYS_OPEN:
        regs->eax = (uint32_t)handle_open(regs->ebx, regs->ecx);
        break;
    case SYS_READ:
        regs->eax = (uint32_t)handle_read(regs->ebx, regs->ecx, regs->edx);
        break;
    case SYS_CLOSE:
        regs->eax = (uint32_t)handle_close(regs->ebx);
        break;
    case SYS_BRK:
        regs->eax = (uint32_t)proc_brk(regs->ebx);
        break;
    case SYS_FWRITE:
        regs->eax = (uint32_t)handle_fwrite(regs->ebx, regs->ecx, regs->edx);
        break;
    case SYS_PIPE:
        regs->eax = (uint32_t)pipe_create();
        break;
    case SYS_PIPE_CLOSE:
        if ((int)regs->ecx == 0) {
            pipe_release_reader((int)regs->ebx);
        } else {
            pipe_release_writer((int)regs->ebx);
        }
        regs->eax = 0;
        break;
    case SYS_READ_IN:
        regs->eax = (uint32_t)handle_read_in(regs->ebx, regs->ecx);
        break;
    case SYS_PWRITE:
        regs->eax = (uint32_t)handle_pwrite(regs->ebx, regs->ecx, regs->edx);
        break;
    case SYS_SEEK:
        /* ebx = fd，ecx = int32_t offset（可为负），edx = whence（0/1/2） */
        regs->eax = (uint32_t)handle_seek((int)regs->ebx, (int32_t)regs->ecx,
                                          (int)regs->edx);
        break;
    case SYS_DELETE:
        regs->eax = (uint32_t)handle_delete(regs->ebx);
        break;
    case SYS_RENAME:
        regs->eax = (uint32_t)handle_rename(regs->ebx, regs->ecx);
        break;
    case SYS_TIME:
        regs->eax = (uint32_t)handle_time();
        break;
    case SYS_TICKS:
        regs->eax = (uint32_t)handle_ticks();
        break;
    case SYS_MMAP:
        /* ebx = 提示地址，ecx = 长度，edx = prot，esi = flags */
        regs->eax = (uint32_t)proc_mmap(regs->ebx, regs->ecx, regs->edx,
                                        regs->esi);
        break;
    case SYS_MUNMAP:
        regs->eax = (uint32_t)proc_munmap(regs->ebx, regs->ecx);
        break;
    case SYS_MPROTECT:
        regs->eax = (uint32_t)proc_mprotect(regs->ebx, regs->ecx, regs->edx);
        break;
    case SYS_STAT:
        regs->eax = (uint32_t)handle_stat(regs->ebx, regs->ecx);
        break;
    case SYS_FSTAT:
        regs->eax = (uint32_t)handle_fstat(regs->ebx, regs->ecx);
        break;
    case SYS_DUP:
        regs->eax = (uint32_t)proc_fd_dup((int)regs->ebx);
        break;
    case SYS_DUP2:
        regs->eax = (uint32_t)proc_fd_dup2((int)regs->ebx, (int)regs->ecx);
        break;
    case SYS_FCNTL:
        regs->eax = (uint32_t)proc_fd_fcntl((int)regs->ebx, (int)regs->ecx,
                                            regs->edx);
        break;
    case SYS_GETDENTS:
        regs->eax = (uint32_t)handle_getdents(regs->ebx, regs->ecx, regs->edx);
        break;
    case SYS_CHDIR:
        regs->eax = (uint32_t)handle_chdir(regs->ebx);
        break;
    case SYS_GETCWD:
        regs->eax = (uint32_t)handle_getcwd(regs->ebx, regs->ecx);
        break;
    default:
        regs->eax = (uint32_t)SYS_ERR_INVALID;
        break;
    }

    return 0;
}

int syscall_init(void)
{
    /* 0x80 号向量必须是 DPL=3 的门，否则 ring 3 执行 int 0x80 会先吃一个 #GP。 */
    idt_set_user_gate(IDT_VECTOR_SYSCALL, isr_syscall);
    interrupt_register(IDT_VECTOR_SYSCALL, syscall_dispatch);

    /* 自检：必须是**中断门**。系统调用全程 IF=0，这是"内核里没有锁也不会跟
     * 定时器抢 FAT/console"的唯一依据（见 idt.h）。改成陷阱门就会静默出竞态。 */
    return idt_gate_is_interrupt(IDT_VECTOR_SYSCALL) ? 0 : -1;
}
