/* idt.h — 中断描述符表与中断分发
 *
 * isr.asm 负责压栈并调用 isr_dispatch()，这里定义与栈帧完全对应的寄存器结构。
 */
#ifndef KERNEL_IDT_H
#define KERNEL_IDT_H

#include "types.h"

#define IDT_VECTOR_EXCEPTION_BASE 0
#define IDT_VECTOR_IRQ_BASE       0x20
#define IDT_VECTOR_COUNT          256

/* 栈帧布局（低地址在前），必须与 isr.asm 中的压栈顺序严格一致：
 *   pushad              -> edi esi ebp esp ebx edx ecx eax
 *   push 错误码 / 中断号 -> int_no 位于 err_code 之下
 *   硬件压入            -> eip cs eflags
 */
typedef struct PACKED {
    uint32_t edi, esi, ebp, esp, ebx, edx, ecx, eax;
    uint32_t int_no;
    uint32_t err_code;
    uint32_t eip, cs, eflags;
} registers_t;

typedef void (*isr_handler_t)(registers_t *regs);

void idt_init(void);
void interrupt_register(uint8_t vector, isr_handler_t handler);

#endif /* KERNEL_IDT_H */
