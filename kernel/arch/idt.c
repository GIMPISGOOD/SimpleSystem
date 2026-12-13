/* idt.c — 中断描述符表初始化与中断分发 */
#include "idt.h"
#include "console.h"
#include "io.h"
#include "pic.h"
#include "proc.h"

#define IDT_GATE_KERNEL  0x8E   /* 存在位 | DPL0 | 32 位中断门 */
#define IDT_GATE_USER    0xEE   /* 存在位 | DPL3 | 32 位中断门（int 0x80 用） */
#define KERNEL_CODE_SEL  0x08   /* GDT 的代码段选择子（见 gdt.h） */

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

static void idt_set_gate(uint8_t vector, void (*handler)(void), uint8_t flags)
{
    uintptr_t address = (uintptr_t)handler;

    idt[vector].offset_low  = (uint16_t)(address & 0xFFFFu);
    idt[vector].selector    = KERNEL_CODE_SEL;
    idt[vector].zero        = 0;
    idt[vector].flags       = flags;
    idt[vector].offset_high = (uint16_t)((address >> 16) & 0xFFFFu);
}

void idt_set_user_gate(uint8_t vector, void (*handler)(void))
{
    idt_set_gate(vector, handler, IDT_GATE_USER);
}

int idt_gate_is_interrupt(uint8_t vector)
{
    return (idt[vector].flags & 0x0F) == 0x0E;
}

void idt_init(void)
{
    for (uint32_t vector = 0; vector < 48; vector++) {
        idt_set_gate((uint8_t)vector, (void (*)(void))isr_stub_table[vector],
                     IDT_GATE_KERNEL);
    }
    for (uint32_t vector = 48; vector < IDT_VECTOR_COUNT; vector++) {
        idt_set_gate((uint8_t)vector, isr_spurious, IDT_GATE_KERNEL);
    }

    idt_descriptor.limit = (uint16_t)(sizeof(idt) - 1);
    idt_descriptor.base  = (uint32_t)(uintptr_t)idt;

    __asm__ __volatile__("lidt %0" : : "m"(idt_descriptor));
}

void exception_panic(const registers_t *regs)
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

/* 从 ring 3 掉进来的异常：只终止那个程序，内核继续活着。
 *
 * M4 之后这件事由进程层完成：proc_exit() 把当前进程标成僵尸、叫醒可能在等它的
 * shell，然后切到别的进程。异常帧留在它自己的内核栈上，随进程一起被 wait 回收。
 * 如果异常发生在内核里（cs 的 CPL=0），现场就没救了，只能停机。 */
static void user_exception(registers_t *regs)
{
    console_set_color(VGA_YELLOW, VGA_BLACK);
    kprintf("[user] program terminated: %s (#%u) at eip=0x%08x\n",
            exception_names[regs->int_no], regs->int_no, regs->eip);
    console_set_color(VGA_LIGHT_GREY, VGA_BLACK);

    proc_exit(-(int)regs->int_no - 1);
}

/* isr.asm 的 isr_common 调用此函数 */
void isr_dispatch(registers_t *regs)
{
    if (regs->int_no < IDT_VECTOR_IRQ_BASE) {
        /* 装了专门处理函数的异常先交给它：页错误要打印 CR2 与错误码，
         * 比通用的 panic 有用得多。它诊断完会 return，由下面这段收场
         * （用户态杀程序、内核态停机），除非它自己就不返回了。 */
        if (handlers[regs->int_no] != NULL && handlers[regs->int_no](regs)) {
            return;                    /* 处理器自己解决了（按需分页），重跑原指令 */
        }
        if ((regs->cs & 3u) == 3u) {
            user_exception(regs);
        }
        exception_panic(regs);
    }

    if (regs->int_no < IDT_VECTOR_IRQ_BASE + 16) {
        isr_handler_t handler = handlers[regs->int_no];
        if (handler != NULL) {
            (void)handler(regs);
        }
        /* EOI 必须在换栈之前发：处理函数可能"记下该换进程"，而真正的切换
         * 发生在下面；切换之后这段代码不再属于那个进程，不会再被执行。 */
        pic_irq_ack((uint8_t)(regs->int_no - IDT_VECTOR_IRQ_BASE));
        proc_resched();
        return;
    }

    if (handlers[regs->int_no] != NULL) {
        (void)handlers[regs->int_no](regs);
    }
}
