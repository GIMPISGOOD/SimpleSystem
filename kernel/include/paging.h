/* paging.h — 页表、恒等映射与用户地址空间（M2）
 *
 * M1 买到的只是**特权隔离**：ring 3 不能关中断、不能碰端口，但它的指针仍指向
 * 与内核同一个物理内存。这个模块把"约定"换成"页表"：
 *
 *   0x00000000 - 0x00084000   内核镜像、boot_info、E820 表、引导栈  supervisor rw
 *   0x00084000 - 0x00085000   **不映射**（内核栈 guard）             ——
 *   0x00085000 - 0x00100000   VGA 文本缓冲、字形平面窗口、栈顶       supervisor rw
 *   0x00400000 - 0x00480000   程序镜像窗口                           user rw
 *   0x007F0000 - 0x00800000   用户栈（栈顶 0x800000）                user rw
 *   其余                      不映射，访问即 #PF                     ——
 *
 * 除上面这些页之外没有任何页表项，所以用户程序写 0x9000 会拿到 #PF 而不是
 * 改掉内核代码；反过来内核访问 2 MiB 以上也会立刻暴露，而不是悄悄成功。
 *
 * 映射全是恒等的（虚拟地址 == 物理地址）：还没有物理内存分配器，所以"映射一个
 * 新页"这件事本身没有可用的物理页——M4 有内存池之后再谈按需映射。
 */
#ifndef KERNEL_PAGING_H
#define KERNEL_PAGING_H

#include "types.h"

/* ---- 页表项标志位（Intel SDM Vol.3 4.4）---- */
#define PAGE_PRESENT     0x001u   /* P：存在 */
#define PAGE_WRITE       0x002u   /* R/W：1 = 可写 */
#define PAGE_USER        0x004u   /* U/S：1 = ring 3 可访问 */
#define PAGE_WRITETHRU   0x008u
#define PAGE_NOCACHE     0x010u
#define PAGE_ACCESSED    0x020u
#define PAGE_DIRTY       0x040u
#define PAGE_SIZE_4M     0x080u   /* PS：页目录项表示一个 4 MiB 页（本项目不用） */
#define PAGE_FRAME_MASK  0xFFFFF000u

#define PAGE_BYTES       0x1000u

/* #PF 错误码的位（见 kernel/mm/fault.c 的解读） */
#define PAGE_FAULT_PRESENT 0x01u  /* 0 = 页不存在，1 = 保护违规 */
#define PAGE_FAULT_WRITE   0x02u  /* 0 = 读，1 = 写 */
#define PAGE_FAULT_USER    0x04u  /* 0 = 内核态，1 = 用户态 */
#define PAGE_FAULT_RSVD    0x08u  /* 保留位被置 1 */
#define PAGE_FAULT_INSTR   0x10u  /* 取指时触发 */

/* 引导栈：boot/entry.asm 与 boot.asm 把 ESP 设在 0x90000，向下生长。
 * 栈顶不能动（那是引导器的约定），所以在它下面留一页不映射：
 * 栈溢出会变成一条 #PF，而不是静默改写内核数据。
 * 代价是内核栈只剩 44 KiB —— 大缓冲一律放 .bss（shell 与 fstest 都是这么做的）。
 *
 * 注意：这是"能在故障现场停下来报错"，不是"能恢复"。32 位保护模式没有 IST，
 * 如果栈指针已经落到 guard 页里，压中断帧本身会再触发一次异常（#DF）。
 * 那道防线能保证的是"不再静默踩内存"。 */
#define KERNEL_STACK_TOP    0x00090000u
#define KERNEL_STACK_GUARD  0x00084000u

/* 恒等映射的上界：内核能看见的物理内存只到 1 MiB */
#define KERNEL_MAP_LIMIT    0x00100000u

/* 建立页表并打开 CR0.PG。必须在 idt_init() 之后调用（#PF 处理函数要注册到 IDT）。
 * 返回 0 = 已启用，-1 = 页表自检没过（此时分页保持关闭，系统仍能报错）。 */
int paging_init(void);

/* 分页是否已打开（自检用） */
int paging_enabled(void);

/* CPU 里实际的 CR3 / CR0（不是符号地址，是寄存器里那个值） */
uint32_t paging_directory(void);
uint32_t paging_cr0(void);

/* 触发最近一次 #PF 的线性地址（读 CR2） */
uint32_t paging_fault_address(void);

/* 查一个虚拟地址：命中返回 1 并把原始页表项写进 *entry（entry 可为 NULL），
 * 没映射（或命中的是 4 MiB 页）返回 0。 */
int paging_lookup(uint32_t address, uint32_t *entry);

/* [address, address+length) 是否整段可被 ring 3 访问。
 * need_write 为真时还要求页表项可写。系统调用入口用它，
 * 比"落在某个地址范围内"的检查更硬：问的是页表，不是约定。 */
int paging_user_range_ok(uint32_t address, uint32_t length, int need_write);

/* 把页表实况打印出来（`paging` 命令用）：CR3/CR0、每一段连续映射、guard 页。 */
void paging_report(void);

/* 由 kernel/mm/fault.c 提供：把 #PF 处理函数注册进 IDT。
 * paging_init() 会先调用它再打开 CR0.PG——顺序反了的话，第一条踩到
 * 未映射地址的指令就没人管了。 */
void page_fault_init(void);

/* 由 kernel/mm/paging_test.c 提供：对着页表逐条核对整张地图
 * （哪段该在、哪段该没有、权限对不对），并检查系统调用入口的区间检查
 * 在边界地址上的答案。只打印失败项，返回失败条数。 */
int paging_selftest(void);

#endif /* KERNEL_PAGING_H */
