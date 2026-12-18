/* vma.h — 每进程的虚拟内存区（VMA）与页框支撑的小对象池
 *
 * 阶段 27 引入：用户区从 4 MiB 到 2 GiB 是一大片稀疏虚拟地址，进程不预先
 * 映射所有页，而是用 VMA 记录"哪段地址被谁占着、权限是什么"：
 *   VMA_KIND_IMAGE   PE 镜像（程序窗口）
 *   VMA_KIND_STACK   用户栈
 *   VMA_KIND_HEAP    SYS_BRK 堆
 *   VMA_KIND_ANON    SYS_MMAP 匿名映射
 *
 * 列表按 start 升序，区间都是 [start, end) 且页对齐，互不重叠。
 * VMA 节点由页框支撑的固定大小 slab 分配（见 vma.c），不经过 malloc——
 * 内核没有堆，也不能把节点放在用户页框里。
 */
#ifndef KERNEL_VMA_H
#define KERNEL_VMA_H

#include "types.h"

#define VMA_PROT_NONE   0
#define VMA_PROT_READ   1
#define VMA_PROT_WRITE  2
#define VMA_PROT_EXEC   4

#define VMA_KIND_IMAGE  1
#define VMA_KIND_STACK  2
#define VMA_KIND_HEAP   3
#define VMA_KIND_ANON   4

typedef struct vma {
    uint32_t   start;          /* 页对齐，闭端 */
    uint32_t   end;            /* 页对齐，开端 */
    uint32_t   prot;           /* VMA_PROT_* */
    int        kind;           /* VMA_KIND_* */
    struct vma *next;
} vma_t;

/* 在列表里加入 [start, end)。地址必须页对齐、start < end、不与已有 VMA 重叠。
 * 成功返回 0，失败（重叠/非法/slab 耗尽）返回 -1。 */
int vma_add(vma_t **list, uint32_t start, uint32_t end, uint32_t prot, int kind);

/* 找包含 address 的 VMA（start <= address < end）；没有返回 NULL。 */
vma_t *vma_find(vma_t *list, uint32_t address);

/* [start, end) 是否与列表里任一 VMA 重叠。 */
int vma_overlaps(vma_t *list, uint32_t start, uint32_t end);

/* [start, end) 是否被 VMA 连续覆盖（中间不能有洞）。 */
int vma_cover(vma_t *list, uint32_t start, uint32_t end);

/* 如果 address 落在某个 VMA 内部，把它在 address 处拆成两段。
 * 成功（包括不需要拆）返回 0，slab 耗尽返回 -1。 */
int vma_split_at(vma_t **list, uint32_t address);

/* 从列表里移除 [start, end) 覆盖的部分：整段删除、两端裁剪，跨中间的 VMA
 * 会拆开。返回 0 成功，-1 表示拆段时 slab 耗尽（此时已处理的修改保留）。 */
int vma_remove_range(vma_t **list, uint32_t start, uint32_t end);

/* 释放整条链表，把节点与空的 slab 页归还页框池。 */
void vma_destroy(vma_t **list);

#endif /* KERNEL_VMA_H */
