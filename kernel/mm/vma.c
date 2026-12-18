/* vma.c — VMA 列表操作与页框支撑的 32 字节对象 slab
 *
 * 为什么不用 malloc：内核没有堆；VMA 节点也不能住在用户页框里（内核只能通过
 * 恒等映射直接读写低池页框）。所以每个 slab 是一页低池页框（frame_alloc_low），
 * 页头放链表/位图，剩下 127 个 32 字节槽给 vma_t。最后一页用完就立刻归还
 * frame_free，这样 paging 自检与进程回收后的 `frames_clean` 才能看到页框
 * 数量回到原值。
 */
#include "vma.h"
#include "frame.h"
#include "paging.h"
#include "string.h"
#include "types.h"

#define VMA_OBJ_SIZE    32u
#define VMA_SLAB_HEADER 32u
#define VMA_PER_SLAB    ((PAGE_BYTES - VMA_SLAB_HEADER) / VMA_OBJ_SIZE)
#define VMA_BIT_WORDS   ((VMA_PER_SLAB + 31u) / 32u)

typedef struct vma_slab {
    struct vma_slab *next;
    uint32_t used;
    uint32_t used_bits[VMA_BIT_WORDS];
} vma_slab_t;

typedef char vma_obj_size_check[(sizeof(vma_t) <= VMA_OBJ_SIZE) ? 1 : -1];
typedef char vma_slab_header_check[(sizeof(vma_slab_t) <= VMA_SLAB_HEADER) ? 1 : -1];

static vma_slab_t *slabs;

static uint8_t *slab_object(vma_slab_t *slab, uint32_t index)
{
    return (uint8_t *)slab + VMA_SLAB_HEADER + index * VMA_OBJ_SIZE;
}

static vma_t *vma_obj_alloc(void)
{
    for (vma_slab_t *slab = slabs; slab != NULL; slab = slab->next) {
        for (uint32_t i = 0; i < VMA_PER_SLAB; i++) {
            uint32_t word = slab->used_bits[i / 32u];
            uint32_t bit = 1u << (i % 32u);

            if ((word & bit) == 0) {
                slab->used_bits[i / 32u] = word | bit;
                slab->used++;
                return (vma_t *)slab_object(slab, i);
            }
        }
    }

    uint32_t frame = frame_alloc_low();
    if (frame == 0) {
        return NULL;
    }
    vma_slab_t *slab = (vma_slab_t *)(uintptr_t)frame;
    memset(slab, 0, PAGE_BYTES);
    slab->next = slabs;
    slabs = slab;
    slab->used = 1;
    slab->used_bits[0] = 1u;
    return (vma_t *)slab_object(slab, 0);
}

static void vma_obj_free(vma_t *node)
{
    for (vma_slab_t **link = &slabs; *link != NULL; link = &(*link)->next) {
        vma_slab_t *slab = *link;
        uintptr_t base = (uintptr_t)slab + VMA_SLAB_HEADER;
        uintptr_t at = (uintptr_t)node;

        if (at < base || at >= (uintptr_t)slab + PAGE_BYTES) {
            continue;
        }
        uint32_t offset = (uint32_t)(at - base);
        if ((offset % VMA_OBJ_SIZE) != 0) {
            return;
        }
        uint32_t index = offset / VMA_OBJ_SIZE;
        if (index >= VMA_PER_SLAB) {
            return;
        }
        slab->used_bits[index / 32u] &= ~(1u << (index % 32u));
        if (slab->used > 0) {
            slab->used--;
        }
        if (slab->used == 0) {
            *link = slab->next;
            frame_free((uint32_t)(uintptr_t)slab);
        }
        return;
    }
}

int vma_add(vma_t **list, uint32_t start, uint32_t end, uint32_t prot, int kind)
{
    if ((start & (PAGE_BYTES - 1u)) != 0u || (end & (PAGE_BYTES - 1u)) != 0u ||
        start >= end) {
        return -1;
    }
    if (vma_overlaps(*list, start, end)) {
        return -1;
    }

    vma_t *node = vma_obj_alloc();
    if (node == NULL) {
        return -1;
    }
    node->start = start;
    node->end = end;
    node->prot = prot;
    node->kind = kind;

    vma_t **link = list;
    while (*link != NULL && (*link)->start < start) {
        link = &(*link)->next;
    }
    node->next = *link;
    *link = node;
    return 0;
}

vma_t *vma_find(vma_t *list, uint32_t address)
{
    for (vma_t *vma = list; vma != NULL; vma = vma->next) {
        if (address < vma->start) {
            return NULL;
        }
        if (address < vma->end) {
            return vma;
        }
    }
    return NULL;
}

int vma_overlaps(vma_t *list, uint32_t start, uint32_t end)
{
    for (vma_t *vma = list; vma != NULL; vma = vma->next) {
        if (vma->end <= start) {
            continue;
        }
        if (vma->start >= end) {
            break;
        }
        return 1;
    }
    return 0;
}

int vma_cover(vma_t *list, uint32_t start, uint32_t end)
{
    uint32_t cursor = start;

    if (end <= start) {
        return 1;
    }
    for (vma_t *vma = list; vma != NULL && cursor < end; vma = vma->next) {
        if (vma->end <= cursor) {
            continue;
        }
        if (vma->start > cursor) {
            return 0;
        }
        if (vma->end > cursor) {
            cursor = vma->end;
        }
    }
    return cursor >= end;
}

int vma_split_at(vma_t **list, uint32_t address)
{
    vma_t *vma = vma_find(*list, address);

    if (vma == NULL || address <= vma->start || address >= vma->end) {
        return 0;
    }
    vma_t *right = vma_obj_alloc();
    if (right == NULL) {
        return -1;
    }
    right->start = address;
    right->end = vma->end;
    right->prot = vma->prot;
    right->kind = vma->kind;
    right->next = vma->next;
    vma->end = address;
    vma->next = right;
    return 0;
}

int vma_remove_range(vma_t **list, uint32_t start, uint32_t end)
{
    vma_t **link = list;

    if (start >= end) {
        return 0;
    }
    while (*link != NULL) {
        vma_t *vma = *link;

        if (vma->end <= start) {
            link = &vma->next;
            continue;
        }
        if (vma->start >= end) {
            break;
        }
        if (start <= vma->start && end >= vma->end) {
            *link = vma->next;
            vma_obj_free(vma);
            continue;
        }
        if (start <= vma->start) {
            vma->start = end;
            link = &vma->next;
            continue;
        }
        if (end >= vma->end) {
            vma->end = start;
            link = &vma->next;
            continue;
        }
        /* [start, end) 落在 VMA 中间：拆成左右两段 */
        vma_t *right = vma_obj_alloc();
        if (right == NULL) {
            return -1;
        }
        right->start = end;
        right->end = vma->end;
        right->prot = vma->prot;
        right->kind = vma->kind;
        right->next = vma->next;
        vma->end = start;
        vma->next = right;
        link = &right->next;
    }
    return 0;
}

void vma_destroy(vma_t **list)
{
    while (*list != NULL) {
        vma_t *vma = *list;
        *list = vma->next;
        vma_obj_free(vma);
    }
}
