/* fault.c — #PF（14 号异常）的处理
 *
 * 其它异常都只用 idt.c 里的通用路径：打印异常名与现场，用户态就杀程序、内核态
 * 就停机。页错误多两样东西值得单独说明，所以单独一个处理函数：
 *
 *   1. **CR2**：出错的线性地址不在栈帧里，只能从寄存器读。没有它，"程序崩了"
 *      这句话对排查毫无帮助——是哪个地址踩错了？
 *   2. **错误码**：页不存在 / 保护违规、读 / 写、内核态 / 用户态、取指。
 *      同一个"程序死了"，原因完全不同。
 *
 * 处理完仍然交回 idt.c 的通用路径：用户态打印 "program terminated" 并以
 * -(14+1) 退出，内核态打印完整现场并停机。这样一个模块负责"说清楚",
 * 另一个负责"怎么收场"。
 */
#include "paging.h"
#include "console.h"
#include "idt.h"
#include "types.h"

#define VECTOR_PAGE_FAULT 14

/* 错误码 bit0：0 = 页不存在，1 = 页存在但权限不够 */
static const char *cause_text(uint32_t error)
{
    return (error & PAGE_FAULT_PRESENT) ? "protection violation"
                                        : "page not present";
}

/* 错误码 bit1：0 = 读，1 = 写 */
static const char *access_text(uint32_t error)
{
    return (error & PAGE_FAULT_WRITE) ? "write" : "read";
}

/* 错误码 bit2：0 = 内核态触发，1 = 用户态触发 */
static const char *mode_text(uint32_t error)
{
    return (error & PAGE_FAULT_USER) ? "user" : "supervisor";
}

static int page_fault(registers_t *regs)
{
    const uint32_t address = paging_fault_address();
    const uint32_t error   = regs->err_code;

    /* 以 cs 的 CPL 为准（而不是错误码的 U 位）决定怎么收场：
     * 两者本该一致，真不一致的话，"谁在跑"比"硬件怎么记的"更重要。 */
    const int from_user = (regs->cs & 3u) == 3u;

    /* 按需分页：栈/堆的预留页在第一次访问时在这里兑现，然后原指令重跑。
     * 只有"页不存在"才走这条路；保护违规（比如写只读页）不算。 */
    /* 内核态也会碰到预留页：比如 sys_read 直接把文件数据写进用户缓冲，而那页
     * 用户还没写过（malloc 只预留）。预留位只存在于用户窗口的 PTE 上，所以内核
     * 别处的 #PF 仍然照旧 panic，不会被这里掩盖。 */
    if ((error & PAGE_FAULT_PRESENT) == 0 && paging_fault_in(address)) {
        return 1;                  /* 预留页已兑现：让那条指令重跑 */
    }
    /* 写时复制：present 的 COW 只读页在写故障时拆出私有副本，然后原指令重跑。
     * 内核态也会碰到（比如系统调用替用户写 COW 缓冲），所以同样先处理。 */
    if ((error & PAGE_FAULT_PRESENT) != 0 &&
        (error & PAGE_FAULT_WRITE) != 0 && paging_cow_break(address)) {
        return 1;
    }

    console_set_color(VGA_LIGHT_RED, VGA_BLACK);
    /* 不在这里打 eip：用户态那条路径下面一行就会打 "at eip=..."，
     * 内核态由 exception_panic() 打完整现场。拼在一起超过 80 列会折行。 */
    kprintf("%s page fault: CR2=0x%08x (%s, %s, %s",
            from_user ? "[user]" : "[kernel]", address,
            cause_text(error), access_text(error), mode_text(error));
    if ((error & PAGE_FAULT_RSVD) != 0) {
        kprintf(", reserved-bit set");
    }
    if ((error & PAGE_FAULT_INSTR) != 0) {
        kprintf(", instruction fetch");
    }
    kprintf(")\n");
    console_set_color(VGA_LIGHT_GREY, VGA_BLACK);

    if (from_user) {
        return 0;                  /* 交回 isr_dispatch：终止程序，内核继续 */
    }

    /* 内核自己踩了未映射的地址。这只能是内核的 bug（或者内核栈溢出——
     * 见 KERNEL_STACK_GUARD 的注释），没有安全的方式继续跑。 */
    exception_panic(regs);
    return 0;
}

void page_fault_init(void)
{
    interrupt_register(VECTOR_PAGE_FAULT, page_fault);
}
