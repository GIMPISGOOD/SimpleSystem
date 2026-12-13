/* idt.h — 中断描述符表与中断分发
 *
 * isr.asm 负责压栈并调用 isr_dispatch()，这里定义与栈帧完全对应的寄存器结构。
 */
#ifndef KERNEL_IDT_H
#define KERNEL_IDT_H

#include "types.h"

#define IDT_VECTOR_EXCEPTION_BASE 0
#define IDT_VECTOR_IRQ_BASE       0x20
#define IDT_VECTOR_SYSCALL        0x80
#define IDT_VECTOR_COUNT          256

/* 栈帧布局（低地址在前），必须与 isr.asm 中的压栈顺序严格一致：
 *   pushad              -> edi esi ebp esp ebx edx ecx eax
 *   push 错误码 / 中断号 -> int_no 位于 err_code 之下
 *   硬件压入            -> eip cs eflags
 *
 * 从 ring 3 进来时，CPU 还会在 eflags 之后再压 ss 和 esp（回到 ring 3 时用），
 * 但那两个字段不在本结构里——系统调用处理函数只读写通用寄存器。
 */
typedef struct PACKED {
    uint32_t edi, esi, ebp, esp, ebx, edx, ecx, eax;
    uint32_t int_no;
    uint32_t err_code;
    uint32_t eip, cs, eflags;
} registers_t;

/* 中断/异常处理函数。返回 1 表示"我已经处理好了，让那条指令重跑"
 * （按需分页的 #PF 就靠这个）；返回 0 表示照常收场（用户态杀程序 / 内核态停机）。 */
typedef int (*isr_handler_t)(registers_t *regs);

/* 由 isr.asm 提供：int 0x80 的入口桩（与 48 个异常/IRQ 桩共用 isr_common） */
extern void isr_syscall(void);

void idt_init(void);
void interrupt_register(uint8_t vector, isr_handler_t handler);

/* 安装一个 DPL=3 的中断门，允许 ring 3 用 int N 进来。
 * 目前只有系统调用需要它：其它向量都保持 DPL=0，用户态踩不到。 */
void idt_set_user_gate(uint8_t vector, void (*handler)(void));

/* 这一项是不是"32 位中断门"（0xE 型：CPU 进来自动清 IF）。
 *
 * 全系统"不需要锁"的论证就建立在它上面：系统调用在 IF=0 下执行，所以 FAT 与
 * console 对定时器天然原子。哪天有人把 0x80 改成陷阱门（0xF，保留 IF），
 * 竞态就会出现——而且不会崩，只会偶尔花屏或写坏目录。syscall_init() 会自检这一条。 */
int idt_gate_is_interrupt(uint8_t vector);

/* 打印完整现场并停机。内核态的异常不该被"恢复"，只能停下来把话说清楚；
 * 页错误处理函数诊断完之后也走这一条，所以它对其它模块可见。 */
void exception_panic(const registers_t *regs) __attribute__((noreturn));

#endif /* KERNEL_IDT_H */
