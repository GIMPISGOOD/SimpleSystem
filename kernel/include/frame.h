/* frame.h — 物理页框分配器（M4b）
 *
 * 有了它，分页才第一次能"给某个进程分配一块内存"：页表、页目录、程序镜像和
 * 用户栈都从同一口池子里拿 4 KiB 的页框。
 *
 * 池子只有 [1 MiB, 4 MiB)：低端 1 MiB 是内核镜像、boot_info、VGA、内核栈，
 * 不能碰；上界 4 MiB 是恒等映射窗口的尽头（页目录 0 号项只覆盖 0--4 MiB）。
 * 想用到更多物理内存，需要一个"高空窗口"把 4 MiB 以上的页临时映射进来——
 * 这个规模（3 MiB 够放几十个进程）还不值得。
 *
 * 池子里的页框**物理地址 == 虚拟地址**，所以内核可以直接 memset 一个新页框；
 * 这正是恒等映射省下来的那一步。范围用 E820 核对过：只有 BIOS 说"可用"的
 * 那一段才会进来。
 */
#ifndef KERNEL_FRAME_H
#define KERNEL_FRAME_H

#include "types.h"

#define FRAME_BYTES      0x1000u
#define FRAME_BASE       0x00100000u   /* 1 MiB：低 1 MiB 留给 BIOS 与引导器 */
/* 池子上限。4 MiB 以下是恒等映射（页表必须住这），4 MiB 以上只能经窗口访问
 * （见 paging_window_map）。256 MiB 是位图大小与实用性之间的折中：65536 个页框
 * 的位图 16 KiB，已经远超 QEMU 默认的 128 MiB。 */
#define FRAME_LIMIT_MAX  0x10000000u   /* 256 MiB */

/* 按 E820 定出可用区间、清空位图。返回 0 = 至少拿到 256 个页框（1 MiB），
 * 否则返回 -1 —— 页框不够时进程根本创建不出来，启动自检就该报出来。 */
int frame_init(void);

/* 分配 / 释放一个页框。alloc 返回物理地址，0 表示没有空闲页框。
 * free 容忍越界与重复释放（按"没这回事"处理），因为回收路径不该因为
 * 一个坏地址就把内核搞挂。 */
uint32_t frame_alloc(void);

/* 只从 1--4 MiB 分配：页目录/页表这种内核要直接读写的结构必须用它 */
uint32_t frame_alloc_low(void);
void frame_free(uint32_t address);

/* ---- 页框引用计数（阶段 27，COW / 共享映射用）----
 *
 * 新分配的页框引用计数为 1；frame_get() 增加一个引用并返回 1（成功）；
 * frame_free() 先把引用计数减一，只有减到 0 才真正把页框还回池子。
 * 引用计数表本身占用低池的若干页框（由 frame_init 预留，不经过 alloc 接口）。
 * frame_refcount() 返回当前引用计数（0 = 不在池子里/未使用）。 */
int frame_get(uint32_t address);
uint32_t frame_refcount(uint32_t address);

/* 分配一个页框；失败返回 0（页框 0 永远不属于池子）。
 * 返回的物理地址可能 > 4 MiB —— 直接当指针用会 #PF，要用 paging_window_map 访问。 */
uint32_t frame_total(void);
uint32_t frame_used(void);
uint32_t frame_limit(void);

#endif /* KERNEL_FRAME_H */
