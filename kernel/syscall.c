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

static int handle_open(uint32_t user_path, uint32_t flags)
{
    char path[FS_PATH_MAX];

    if (!copy_user_string(user_path, path, sizeof(path))) {
        return SYS_ERR_FAULT;
    }
    /* flags 只有一位有意义：bit0 = 写（新建/清空）。其余位先忽略。 */
    return proc_fd_open_mode(path, (int)(flags & 1u));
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
        /* 没接管道：从键盘读**一个**字符（回显，退格擦掉上一个）。
         * 一行一行地读会把状态存在内核里，而 getchar() 本来就是逐字符的。 */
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
            if (ch == '\b') {
                console_putc('\b');
                continue;
            }
            ((char *)(uintptr_t)buffer)[0] = (char)ch;
            console_putc((char)ch);
            return 1;
        }
    }
    if (!paging_user_range_ok(buffer, length, 1)) {
        return SYS_ERR_FAULT;
    }
    for (int spins = 0; spins < 10000; spins++) {
        int count = pipe_read(id, (void *)(uintptr_t)buffer, length);

        if (count != 0) {
            return count;                /* >0 有数据；-1 = EOF */
        }
        proc_yield();                    /* 空：让出 CPU 等写端 */
    }
    return 0;                            /* 兜底：别真的挂死 */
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

    if (length > PROGRAM_MAX_BYTES) {
        return SYS_ERR_FAULT;
    }
    if (!copy_user_string(user_path, path, sizeof(path))) {
        return SYS_ERR_FAULT;
    }
    /* 内核要**读**用户缓冲，所以 need_write = 0 */
    if (!paging_user_range_ok(buffer, length, 0)) {
        return SYS_ERR_FAULT;
    }
    return fs_write(path, (const void *)(uintptr_t)buffer, length);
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
        for (int spins = 0; spins < 10000; spins++) {
            int written = pipe_write(pipe_out, (const void *)(uintptr_t)buffer, length);
            if (written != 0) {
                return written;          /* >0 写完；-1 = 没有读者 */
            }
            proc_yield();                /* 管道满：让出 CPU 等读端 */
        }
        return 0;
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
