/* gdt.h — 全局描述符表与 TSS
 *
 * 引导器为了"进保护模式"只装了最低限度的 3 项 GDT（空 + 内核代码 + 内核数据）。
 * 进入内核后由这里重新安装完整版本：额外加上 DPL=3 的用户代码/数据段和一个
 * TSS 描述符。前两项的选择子与 boot.asm 保持一致，所以切换时不会有跳变。
 *
 * 没有 TSS 就进不了 ring 3：CPU 在用户态收到中断时，必须从 TSS 里读 ss0/esp0
 * 才知道该把内核栈切到哪里。tr 寄存器不能直接写立即数，只能用 ltr 指令装载。
 */
#ifndef KERNEL_GDT_H
#define KERNEL_GDT_H

#include "types.h"

/* ---- 选择子（索引 << 3，末两位是 RPL）---- */
#define GDT_SEL_KERNEL_CODE  0x08
#define GDT_SEL_KERNEL_DATA  0x10
#define GDT_SEL_USER_CODE    0x18   /* 段本身 DPL=3；实际加载时是 0x1B */
#define GDT_SEL_USER_DATA    0x20   /* 实际加载时是 0x23 */
#define GDT_SEL_TSS          0x28

/* TSS.ss0/esp0 指向的“用户态中断入口栈”。
 *
 * 这块栈必须是独立的一段内存：程序在 ring 3 被中断或执行 int 0x80 时，CPU 把
 * ss:esp 换成 ss0:esp0 后才压栈。如果它和 _start 拿到的内核栈（0x90000 向下）
 * 重叠，压进去的栈帧会直接覆盖 shell 里挂起的调用帧——程序退出后回到的
 * 就是一个被写烂的现场。
 *
 * build.ps1 会断言内核镜像末端留在 0x90000 之下，保证这块静态数组和引导栈
 * 不会撞上。 */
#define USER_ENTRY_STACK_BYTES (16u * 1024u)

/* 安装完整 GDT 并把 TSS 装载进任务寄存器。必须在 idt_init() 之前调用。 */
void gdt_init(void);

/* 设置 TSS.esp0：下一次从 ring 3 进内核时，CPU 压栈用的栈顶。
 * 进程切换必须更新它，否则 A 程序的中断帧会压在 B 程序的栈上。 */
void gdt_set_kernel_stack(uint32_t esp0);

#endif /* KERNEL_GDT_H */
