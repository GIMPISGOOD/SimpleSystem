/* idt.c — 中断描述符表初始化与中断分发 */
#include "idt.h"
#include "console.h"
#include "io.h"
#include "pic.h"

#define IDT_GATE_INTERRUPT 0x8E   /* 存在位 | DPL0 | 32 位中断门 */
#define KERNEL_CODE_SEL    0x08   /* boot.asm 中 GDT 的代码段选择子 */

typedef struct PACKED {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t  zero;
    uint8_t  flags;
    uint16_t offset_high;
} idt_entry_t;

typedef struct PACKED {
    uint16_t limit;
    uint32_t base;
} idt_ptr_t;

/* 由 isr.asm 提供。
 * 命名约定：C 侧只写标识符本身，GCC 会自动加一个前导下划线；
 * 因此汇编侧写成 _isr_stub_table / _isr_spurious，这里不能再手写多一个。 */
extern void *isr_stub_table[48];
extern void  isr_spurious(void);

static idt_entry_t   idt[IDT_VECTOR_COUNT];
static idt_ptr_t     idt_descriptor;
static isr_handler_t handlers[IDT_VECTOR_COUNT];

static const char *const exception_names[32] = {
    "Divide Error",            /* 0  */
    "Debug",                   /* 1  */
    "NMI",                     /* 2  */
    "Breakpoint",              /* 3  */
    "Overflow",                /* 4  */
    "Bound Range Exceeded",    /* 5  */
    "Invalid Opcode",          /* 6  */
    "Device Not Available",    /* 7  */
    "Double Fault",            /* 8  */
    "Coprocessor Overrun",     /* 9  */
    "Invalid TSS",             /* 10 */
    "Segment Not Present",     /* 11 */
    "Stack Fault",             /* 12 */
    "General Protection",      /* 13 */
    "Page Fault",              /* 14 */
    "Reserved (15)",           /* 15 */
    "x87 FPU Error",           /* 16 */
    "Alignment Check",         /* 17 */
    "Machine Check",           /* 18 */
    "SIMD FPU Error",          /* 19 */
    "Virtualization",          /* 20 */
    "Control Protection",      /* 21 */
    "Reserved (22)",           /* 22 */
    "Reserved (23)",           /* 23 */
    "Reserved (24)",           /* 24 */
    "Reserved (25)",           /* 25 */
    "Reserved (26)",           /* 26 */
    "Reserved (27)",           /* 27 */
    "Hypervisor Injection",    /* 28 */
    "VMM Communication",       /* 29 */
    "Security",                /* 30 */
    "Reserved (31)"            /* 31 */
};

void interrupt_register(uint8_t vector, isr_handler_t handler)
{
    handlers[vector] = handler;
}

static void idt_set_gate(uint8_t vector, void (*handler)(void))
{
    uintptr_t address = (uintptr_t)handler;

    idt[vector].offset_low  = (uint16_t)(address & 0xFFFFu);
    idt[vector].selector    = KERNEL_CODE_SEL;
    idt[vector].zero        = 0;
    idt[vector].flags       = IDT_GATE_INTERRUPT;
    idt[vector].offset_high = (uint16_t)((address >> 16) & 0xFFFFu);
}

void idt_init(void)
{
    for (uint32_t vector = 0; vector < 48; vector++) {
        idt_set_gate((uint8_t)vector, (void (*)(void))isr_stub_table[vector]);
    }
    for (uint32_t vector = 48; vector < IDT_VECTOR_COUNT; vector++) {
        idt_set_gate((uint8_t)vector, isr_spurious);
    }

    idt_descriptor.limit = (uint16_t)(sizeof(idt) - 1);
    idt_descriptor.base  = (uint32_t)(uintptr_t)idt;

    __asm__ __volatile__("lidt %0" : : "m"(idt_descriptor));
}

static void exception_panic(const registers_t *regs)
{
    console_set_color(VGA_WHITE, VGA_RED);
    kprintf("\n\n *** SYSTEM HALTED ***\n");
    console_set_color(VGA_LIGHT_RED, VGA_BLACK);
    kprintf(" Exception %u: %s\n", regs->int_no, exception_names[regs->int_no]);
    kprintf("   error=0x%08x  eip=0x%08x  cs=0x%04x  eflags=0x%08x\n",
            regs->err_code, regs->eip, regs->cs, regs->eflags);
    console_set_color(VGA_LIGHT_GREY, VGA_BLACK);
    kprintf(" System halted.\n");

    cpu_cli();
    for (;;) {
        cpu_hlt();
    }
}

/* isr.asm 的 isr_common 调用此函数 */
void isr_dispatch(registers_t *regs)
{
    if (regs->int_no < IDT_VECTOR_IRQ_BASE) {
        exception_panic(regs);
    }

    if (regs->int_no < IDT_VECTOR_IRQ_BASE + 16) {
        isr_handler_t handler = handlers[regs->int_no];
        if (handler != NULL) {
            handler(regs);
        }
        pic_irq_ack((uint8_t)(regs->int_no - IDT_VECTOR_IRQ_BASE));
        return;
    }

    if (handlers[regs->int_no] != NULL) {
        handlers[regs->int_no](regs);
    }
}
