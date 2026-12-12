/* syscall.c — int 0x80 的分发与实现
 *
 * 入口桩在 isr.asm（_isr_syscall），它会和普通中断一样压出一个 registers_t，
 * 然后走 isr_dispatch()。这里注册的处理函数只需要读 eax/ebx/ecx 这几个通用
 * 寄存器，不需要碰用户栈指针。
 */
#include "syscall.h"
#include "console.h"
#include "idt.h"
#include "program.h"
#include "types.h"
#include "usermode.h"

/* 用户缓冲区必须整个落在程序自己的地址范围里：
 * 镜像窗口 [PROGRAM_BASE, +PROGRAM_MAX_BYTES) 或用户栈。 */
static int user_buffer_ok(uint32_t address, uint32_t length)
{
    uint32_t end;

    if (length == 0) {
        return 1;
    }
    end = address + length;
    if (end < address) {                       /* 32 位地址回绕 */
        return 0;
    }
    if (address >= PROGRAM_BASE && end <= PROGRAM_BASE + PROGRAM_MAX_BYTES) {
        return 1;
    }
    if (address >= PROGRAM_STACK_BASE && end <= PROGRAM_STACK_TOP) {
        return 1;
    }
    return 0;
}

static int handle_write(uint32_t buffer, uint32_t length)
{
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
static void syscall_dispatch(registers_t *regs)
{
    switch (regs->eax) {
    case SYS_EXIT:
        user_exit((int)regs->ebx);             /* 不返回 */
        break;
    case SYS_WRITE:
        regs->eax = (uint32_t)handle_write(regs->ebx, regs->ecx);
        break;
    default:
        regs->eax = (uint32_t)SYS_ERR_INVALID;
        break;
    }
}

void syscall_init(void)
{
    /* 0x80 号向量必须是 DPL=3 的门，否则 ring 3 执行 int 0x80 会先吃一个 #GP。 */
    idt_set_user_gate(IDT_VECTOR_SYSCALL, isr_syscall);
    interrupt_register(IDT_VECTOR_SYSCALL, syscall_dispatch);
}
