/* paging.h — 页表、恒等映射与每进程地址空间（M2 引入，M4b 改成每进程一份）
 *
 * 内核区（0--4 MiB）在**所有**地址空间里都是同一份恒等映射；程序窗口与用户栈
 * 是每进程一份（页目录的 1 号项指向各自的页表）：
 *
 *   0x00000000 - 0x00084000   内核镜像、boot_info、E820 表、引导栈  supervisor rw
 *   0x00084000 - 0x00085000   **不映射**（内核栈 guard）             ——
 *   0x00085000 - 0x00400000   VGA、字形窗口、栈顶、**物理页框池**    supervisor rw
 *   0x00400000 - 0x00480000   程序镜像窗口（每进程，只映射实际用到的页） user rw
 *   0x00480000 - 0x7FFEF000   堆与 mmap 区（VMA 管理，按需预留/映射）   user
 *   0x7FFEF000 - 0x7FFF0000   用户栈 guard（不映射）                    ——
 *   0x7FFF0000 - 0x80000000   用户栈（每进程，16 页）                   user rw
 *   0x80000000 - 0xF0000000   未用，访问即 #PF                         ——
 *
 * 阶段 27 起用户区不再是单个页目录项：0x400000--0x7FFFFFFF 横跨 511 个
 * 页目录项，每进程按需为真正用到的 4 MiB 段分配一张用户页表。
 *
 * pid 0（内核线程）的地址空间里**没有**用户窗口：0x400000 在它那里是空的。
 * 这正是"窗口按进程"的直接证据，也是 paging 自检的第一条断言。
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
#define KERNEL_MAP_LIMIT    0x00400000u   /* 内核恒等映射的上界 = 页框池上界 */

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

/* 查**当前**地址空间里的一个虚拟地址：命中返回 1 并把原始页表项写进 *entry
 * （entry 可为 NULL），没映射（或命中的是 4 MiB 页）返回 0。
 * "当前" = CR3 指向的那份，所以在用户进程里跑的系统调用看到的是它自己的空间。 */
int paging_lookup(uint32_t address, uint32_t *entry);

/* 在指定的页目录里查（调度器与自检用，不需要切换 CR3） */
int paging_lookup_in(uint32_t directory, uint32_t address, uint32_t *entry);

/* pid 0（内核线程）用的那份页目录，也是"没有用户窗口"的那一份 */
uint32_t paging_kernel_directory(void);

/* 装载 CR3。相同值不重复写（写一次就冲一次 TLB，没必要） */
void paging_activate(uint32_t directory);

/* ---- 按需分页（B2）----
 *
 * 进程的栈、堆在创建时**只预留不映射**：PTE 里放一个 PRESENT=0 的软件位
 * （PAGE_SOFT_RESERVED）。用户第一次碰到它时 #PF 会发现"这是合法的预留区"，
 * 分配一个页框、清零、把 PTE 改成 present，然后让那条指令重跑。
 *
 * 好处很直接：`spawn` 一个只用 4 KiB 栈的程序不再预占 16 个页框；堆也一样，
 * brk 只是把界限往前推，真正碰到哪页才给哪页。`ps` 的 frames 列会随触摸增长。
 *
 * 软件位选 bit 9（x86 留给操作系统用的三个位之一），MMU 不解释它。
 */
#define PAGE_SOFT_RESERVED  0x00000200u
/* 写时复制：页是 present、user、只读的共享页；写故障时复制一份再打开写。
 * 另一位软件位（bit 10），硬件同样不解释。 */
#define PAGE_SOFT_COW       0x00000400u

/* 用户页保护位（与 userlib <sys/mman.h> 的 PROT_* 数值一致） */
#define PAGE_PROT_NONE      0
#define PAGE_PROT_READ      1
#define PAGE_PROT_WRITE     2
#define PAGE_PROT_EXEC      4

/* 把一个用户页标成"合法但还没映射"（PTE 必须还不存在）。
 * prot 决定预留页的权限：WRITE 位记录将来是否可写；PROT_NONE 清 USER 位，
 * 这样即使 #PF 兑现了页，用户态也访问不了。 */
int paging_reserve_user(uint32_t address, uint32_t prot);

/* #PF 里用：如果 address 是一页预留区，就分配页框、清零、映射好并返回 1 */
int paging_fault_in(uint32_t address);

/* 把一个已经有的页框映射到用户页（PTE 必须还不存在）。返回 0 成功，-1 失败。
 * prot 同 PAGE_PROT_*。 */
int paging_map_user(uint32_t address, uint32_t frame, uint32_t prot);

/* 把一个页框以写时复制的只读方式映射到用户页：内部调用 frame_get() 为这次
 * 映射增加一个引用，所以调用者仍然拥有（或可以释放）自己手里的原引用。
 * 页框池耗尽或映射冲突返回 -1。 */
int paging_map_cow_user(uint32_t address, uint32_t frame);

/* 把一个 present 可写页标成 COW 只读（引用计数 >1 时才值得做；调用者保证）。
 * 返回 0 成功，-1 不在状态。 */
int paging_protect_cow(uint32_t address);

/* #PF 里用：address 是 COW 只读页且这次是写故障时拆写。
 * 返回 1 = 已处理（调用者重试指令），0 = 不是 COW 页或分配失败。 */
int paging_cow_break(uint32_t address);

/* 批量设置用户区 [start, end)（页对齐）的权限：更新已有 PTE 的 P/W/U 与
 * COW 位。保留页保持 PRESENT=0；未映射的页返回 -1。 */
int paging_protect_user_range(uint32_t start, uint32_t end, uint32_t prot);

/* 解除用户区 [start, end)（页对齐）的映射：present 页归还页框（引用计数减一），
 * 预留页与空页表项清掉；清空了的页表页归还页框池。 */
void paging_unmap_user_range(uint32_t start, uint32_t end);

/* ---- 高内存窗口 ----
 *
 * 4 MiB 以上的物理页没有恒等映射（VA 0x400000--0x800000 是每进程的程序窗口，
 * 不能拿来做恒等映射）。所以在这里开一个 4 MiB 的窗口：把任意物理页临时映射
 * 到窗口的第 slot 页，用完解除。slot 0..1023，同一时刻有 1024 个可用槽位。
 *
 * 用法：
 *     void *page = paging_window_map(0, frame);
 *     memset(page, 0, PAGE_BYTES);
 *     paging_window_unmap(0);
 *
 * 窗口的页表在内核 .bss 里、所有地址空间共用同一份（用户进程的页目录会把这个
 * 页目录项一起拷过去）。 */
#define WINDOW_BASE   0xF0000000u
#define WINDOW_SLOTS  1024u

/* VBE framebuffer 长期占用窗口的**高端**槽位（1024x768x32 = 3 MiB = 768 页），
 * 所以 0..WINDOW_LFB_SLOT-1 才是"临时映射"能用的范围。改这里要同步 display.c
 * 的 DISPLAY_FB_* 与下面这条静态断言。 */
#define WINDOW_LFB_SLOT   256u

void *paging_window_map(uint32_t slot, uint32_t frame);
void  paging_window_unmap(uint32_t slot);

/* 给用户进程建一个地址空间：一张页目录，按 image_bytes 映射镜像页，
 * 在 0x7FFF0000--0x80000000 预留 16 页用户栈（按需兑现）。用户页表按需
 * 从低池分配（每覆盖 4 MiB 一张）。所有页框来自 frame_alloc/frame_alloc_low。
 * 返回 0 = 成功（*directory 是 CR3 值），-1 = 页框不够。 */
int paging_create_user_space(uint32_t image_bytes, uint32_t *directory);

/* 释放一个地址空间：遍历全部用户页表（PD[1..511]）归还所有页框，最后归还
 * 页表与页目录。只对 paging_create_user_space() 造出来的空间调用；不能传内核那份。 */
void paging_destroy_user_space(uint32_t directory);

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

/* 由 kernel/test/paging_test.c 提供：对着页表逐条核对整张地图
 * （哪段该在、哪段该没有、权限对不对），并检查系统调用入口的区间检查
 * 在边界地址上的答案。只打印失败项，返回失败条数。 */
int paging_selftest(void);

#endif /* KERNEL_PAGING_H */
