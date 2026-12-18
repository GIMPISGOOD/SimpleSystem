/* proc_mmap.c — 每进程匿名映射与权限（阶段 27，SYS_MMAP/MUNMAP/MPROTECT）
 *
 * 映射区在堆与用户栈 guard 之间，自顶向下找空洞：
 *   [PROC_HEAP_BASE, PROGRAM_STACK_GUARD)   = 0x00480000--0x7FFEF000
 * VMA 记录布局与权限，实际页框只在第一次访问（#PF）时按需兑现。
 * 所有映射都是匿名私有；文件映射与共享映射留给后续阶段。
 */
#include "paging.h"
#include "proc_internal.h"
#include "string.h"
#include "syscall.h"
#include "types.h"
#include "vma.h"

#define MMAP_FLOOR  PROC_HEAP_BASE
#define MMAP_TOP    PROGRAM_STACK_GUARD

static uint32_t mmap_len(uint32_t length)
{
    return (length + PAGE_BYTES - 1u) & PAGE_FRAME_MASK;
}

static int flags_ok(uint32_t flags)
{
    uint32_t known = SYS_MAP_SHARED | SYS_MAP_PRIVATE |
                     SYS_MAP_FIXED | SYS_MAP_ANONYMOUS;

    if ((flags & ~known) != 0) {
        return 0;
    }
    if ((flags & SYS_MAP_SHARED) != 0) {
        return 0;                              /* 暂不支持共享映射 */
    }
    if ((flags & (SYS_MAP_PRIVATE | SYS_MAP_SHARED)) != SYS_MAP_PRIVATE) {
        return 0;                              /* 必须明确给 PRIVATE */
    }
    if ((flags & SYS_MAP_ANONYMOUS) == 0) {
        return 0;                              /* 文件映射留给后续阶段 */
    }
    return 1;
}

static int prot_ok(uint32_t prot)
{
    return (prot & ~(PAGE_PROT_READ | PAGE_PROT_WRITE | PAGE_PROT_EXEC)) == 0;
}

/* 自顶向下找第一个够大的空洞，返回映射起点；没有返回 0。 */
static uint32_t find_gap(vma_t *list, uint32_t len)
{
    uint32_t prev = MMAP_FLOOR;
    uint32_t chosen = 0;

    for (vma_t *v = list; v != NULL; v = v->next) {
        if (v->end <= prev) {
            continue;
        }
        if (v->start > prev && v->start - prev >= len) {
            chosen = v->start - len;           /* 后出现的空洞更高，覆盖它 */
        }
        if (v->end > prev) {
            prev = v->end;
        }
    }
    if (prev < MMAP_TOP && MMAP_TOP - prev >= len) {
        chosen = MMAP_TOP - len;
    }
    return chosen;
}

static int overlaps_kind(vma_t *list, uint32_t start, uint32_t end, int kind)
{
    for (vma_t *v = list; v != NULL; v = v->next) {
        if (v->end <= start) {
            continue;
        }
        if (v->start >= end) {
            break;
        }
        if (v->kind != kind) {
            return 1;
        }
    }
    return 0;
}

int proc_mmap(uint32_t address, uint32_t length, uint32_t prot, uint32_t flags)
{
    process_t *p = proc_current;
    uint32_t len;
    uint32_t chosen = 0;

    if (!proc_is_user()) {
        return SYS_ERR_INVAL;
    }
    if (!flags_ok(flags) || !prot_ok(prot) || length == 0) {
        return SYS_ERR_INVAL;
    }
    if (length > MMAP_TOP - MMAP_FLOOR) {
        return SYS_ERR_INVAL;
    }
    len = mmap_len(length);

    if ((flags & SYS_MAP_FIXED) != 0) {
        if (address == 0 || (address & (PAGE_BYTES - 1u)) != 0u) {
            return SYS_ERR_INVAL;
        }
        if (address < MMAP_FLOOR || address > MMAP_TOP - len) {
            return SYS_ERR_INVAL;
        }
        if (vma_overlaps(p->vmas, address, address + len)) {
            return SYS_ERR_INVAL;            /* MAP_FIXED 不覆盖已有映射 */
        }
        chosen = address;
    } else if (address != 0) {
        if ((address & (PAGE_BYTES - 1u)) != 0u) {
            return SYS_ERR_INVAL;
        }
        if (address < MMAP_FLOOR || address > MMAP_TOP - len) {
            return SYS_ERR_INVAL;
        }
        /* 提示地址：空着就用，撞上了就当没给（标准 mmap 允许）。 */
        if (!vma_overlaps(p->vmas, address, address + len)) {
            chosen = address;
        }
    }
    if (chosen == 0) {
        chosen = find_gap(p->vmas, len);
        if (chosen == 0) {
            return PROC_ERR_MEM;
        }
    }

    for (uint32_t page = chosen; page < chosen + len; page += PAGE_BYTES) {
        if (paging_reserve_user(page, prot) != 0) {
            paging_unmap_user_range(chosen, page);
            return PROC_ERR_MEM;
        }
    }
    if (vma_add(&p->vmas, chosen, chosen + len, prot, VMA_KIND_ANON) != 0) {
        paging_unmap_user_range(chosen, chosen + len);
        return PROC_ERR_MEM;
    }
    return (int)chosen;
}

int proc_munmap(uint32_t address, uint32_t length)
{
    process_t *p = proc_current;
    uint32_t end;
    uint32_t len;

    if (!proc_is_user()) {
        return SYS_ERR_INVAL;
    }
    if ((address & (PAGE_BYTES - 1u)) != 0u || length == 0) {
        return SYS_ERR_INVAL;
    }
    if (length > MMAP_TOP - MMAP_FLOOR || address < MMAP_FLOOR ||
        address > MMAP_TOP - length) {
        return SYS_ERR_INVAL;
    }
    len = mmap_len(length);
    if (address > MMAP_TOP - len) {
        return SYS_ERR_INVAL;
    }
    end = address + len;

    /* 只能解除匿名映射：镜像、栈、堆（以及它们的保护页）都不许 munmap。 */
    if (overlaps_kind(p->vmas, address, end, VMA_KIND_ANON)) {
        return SYS_ERR_INVAL;
    }
    if (vma_remove_range(&p->vmas, address, end) != 0) {
        return PROC_ERR_MEM;                   /* 拆段时 slab 耗尽 */
    }
    paging_unmap_user_range(address, end);
    return 0;
}

int proc_mprotect(uint32_t address, uint32_t length, uint32_t prot)
{
    process_t *p = proc_current;
    uint32_t end;
    uint32_t len;

    if (!proc_is_user()) {
        return SYS_ERR_INVAL;
    }
    if ((address & (PAGE_BYTES - 1u)) != 0u || length == 0 || !prot_ok(prot)) {
        return SYS_ERR_INVAL;
    }
    if (length > MMAP_TOP - MMAP_FLOOR || address < MMAP_FLOOR ||
        address > MMAP_TOP - length) {
        return SYS_ERR_INVAL;
    }
    len = mmap_len(length);
    if (address > MMAP_TOP - len) {
        return SYS_ERR_INVAL;
    }
    end = address + len;

    if (!vma_cover(p->vmas, address, end) ||
        overlaps_kind(p->vmas, address, end, VMA_KIND_ANON)) {
        return SYS_ERR_INVAL;
    }
    if (vma_split_at(&p->vmas, address) != 0 ||
        vma_split_at(&p->vmas, end) != 0) {
        return PROC_ERR_MEM;
    }
    if (paging_protect_user_range(address, end, prot) != 0) {
        return SYS_ERR_INVAL;
    }
    for (vma_t *v = p->vmas; v != NULL && v->start < end; v = v->next) {
        if (v->end > address) {
            v->prot = prot;
        }
    }
    return 0;
}
