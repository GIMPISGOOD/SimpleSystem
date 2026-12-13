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
#define FRAME_BASE       0x00100000u   /* 1 MiB */
#define FRAME_LIMIT_MAX  0x00400000u   /* 4 MiB：恒等映射的上界 */

/* 按 E820 定出可用区间、清空位图。返回 0 = 至少拿到 256 个页框（1 MiB），
 * 否则返回 -1 —— 页框不够时进程根本创建不出来，启动自检就该报出来。 */
int frame_init(void);

/* 分配 / 释放一个页框。alloc 返回物理地址，0 表示没有空闲页框。
 * free 容忍越界与重复释放（按"没这回事"处理），因为回收路径不该因为
 * 一个坏地址就把内核搞挂。 */
uint32_t frame_alloc(void);
void frame_free(uint32_t address);

uint32_t frame_total(void);
uint32_t frame_used(void);
uint32_t frame_limit(void);

#endif /* KERNEL_FRAME_H */
