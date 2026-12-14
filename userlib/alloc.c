/* alloc.c — 首次适配 + 相邻合并的区域分配器（纯函数，主机侧可测）
 *
 * 数据结构的核心是"物理有序的双向链表"：每个块的前后指针指向地址上相邻的块，
 * 而不是空闲链表。这样释放时合并相邻块就是 O(1) 的邻居检查，不需要额外的
 * 空闲链表维护。代价是分配时要线性扫描（首次适配）——对玩具程序的规模够用。
 *
 * 空闲位记在 size 的最低位：载荷永远按 8 字节对齐，最低三位恒为 0。
 */
#include "alloc.h"

#include "userlib.h"

#define ALLOC_FREE_BIT 1u

static size_t align_up(size_t value)
{
    return (value + (size_t)(ALLOC_ALIGN - 1)) & ~(size_t)(ALLOC_ALIGN - 1);
}

static uint32_t block_size(const alloc_block_t *block)
{
    return block->size & ~ALLOC_FREE_BIT;
}

static int block_is_free(const alloc_block_t *block)
{
    return (block->size & ALLOC_FREE_BIT) != 0;
}

static void block_mark(alloc_block_t *block, uint32_t size, int free)
{
    block->size = size | (free ? ALLOC_FREE_BIT : 0);
}

static void *block_payload(alloc_block_t *block)
{
    return (uint8_t *)block + sizeof(alloc_block_t);
}

/* 把 block 和它后面那块合并（两块都必须空闲、且物理相邻） */
static void merge_with_next(allocator_t *heap, alloc_block_t *block)
{
    alloc_block_t *next = block->next;

    block_mark(block, block_size(block) + (uint32_t)sizeof(alloc_block_t) + block_size(next), 1);
    block->next = next->next;
    if (next->next != NULL) {
        next->next->prev = block;
    } else {
        heap->tail = block;
    }
}

void alloc_init(allocator_t *heap, void *arena, size_t size)
{
    heap->arena = (uint8_t *)arena;
    heap->arena_size = 0;
    heap->head = NULL;
    heap->tail = NULL;

    if (arena == NULL || size < sizeof(alloc_block_t) + ALLOC_ALIGN) {
        return;
    }

    size_t usable = (size - sizeof(alloc_block_t)) & ~(size_t)(ALLOC_ALIGN - 1);
    alloc_block_t *first = (alloc_block_t *)arena;

    first->magic = ALLOC_MAGIC;
    first->prev = NULL;
    first->next = NULL;
    block_mark(first, (uint32_t)usable, 1);

    heap->head = first;
    heap->tail = first;
    heap->arena_size = size;
}

int alloc_expand(allocator_t *heap, void *extension, size_t size)
{
    if (heap->arena == NULL || extension == NULL) {
        return 0;
    }
    /* 必须是紧邻已有的区域尾部：中间留洞的话，块的"物理相邻"假设就破了 */
    if ((uint8_t *)extension != heap->arena + heap->arena_size) {
        return 0;
    }
    if (size < sizeof(alloc_block_t) + ALLOC_ALIGN) {
        return 0;
    }

    size_t usable = (size - sizeof(alloc_block_t)) & ~(size_t)(ALLOC_ALIGN - 1);
    alloc_block_t *block = (alloc_block_t *)extension;

    block->magic = ALLOC_MAGIC;
    block->next = NULL;
    block->prev = heap->tail;
    block_mark(block, (uint32_t)usable, 1);

    if (heap->tail != NULL) {
        heap->tail->next = block;
    } else {
        heap->head = block;
    }
    heap->tail = block;
    heap->arena_size += size;

    if (block->prev != NULL && block_is_free(block->prev)) {
        merge_with_next(heap, block->prev);
    }
    return 1;
}

void *alloc_alloc(allocator_t *heap, size_t size)
{
    size_t need = align_up((size == 0) ? 1 : size);

    if (heap->head == NULL || need > 0x7FFFFFF0u) {
        return NULL;
    }

    for (alloc_block_t *block = heap->head; block != NULL; block = block->next) {
        if (!block_is_free(block) || block_size(block) < need) {
            continue;
        }

        uint32_t remainder = block_size(block) - (uint32_t)need;

        /* 剩下的够放下一个块头 + 最小载荷才切，否则整块给出（避免碎成渣） */
        if (remainder >= sizeof(alloc_block_t) + ALLOC_MIN_SPLIT) {
            alloc_block_t *rest = (alloc_block_t *)((uint8_t *)block_payload(block) + need);

            rest->magic = ALLOC_MAGIC;
            rest->next = block->next;
            rest->prev = block;
            block_mark(rest, remainder - (uint32_t)sizeof(alloc_block_t), 1);

            if (rest->next != NULL) {
                rest->next->prev = rest;
            } else {
                heap->tail = rest;
            }
            block->next = rest;
        }

        block_mark(block, (uint32_t)need, 0);
        return block_payload(block);
    }

    return NULL;
}

int alloc_free(allocator_t *heap, void *pointer)
{
    if (pointer == NULL) {
        return 1;                          /* free(NULL) 是合法的空操作 */
    }
    if (heap->head == NULL || heap->arena == NULL) {
        return 0;
    }

    alloc_block_t *block = (alloc_block_t *)((uint8_t *)pointer - sizeof(alloc_block_t));
    uint8_t *start = heap->arena;
    uint8_t *end = heap->arena + heap->arena_size;

    /* 先做范围检查再摸 magic：野指针连读都不能读 */
    if ((uint8_t *)block < start || (uint8_t *)block + sizeof(alloc_block_t) > end) {
        return 0;
    }
    if (block->magic != ALLOC_MAGIC) {
        return 0;
    }
    if (block_is_free(block)) {
        return 0;                          /* 重复释放 */
    }

    block_mark(block, block_size(block), 1);

    if (block->next != NULL && block_is_free(block->next)) {
        merge_with_next(heap, block);
    }
    if (block->prev != NULL && block_is_free(block->prev)) {
        merge_with_next(heap, block->prev);
    }
    return 1;
}

int alloc_size(const allocator_t *heap, const void *pointer, size_t *size)
{
    if (pointer == NULL || heap == NULL || heap->head == NULL || heap->arena == NULL) {
        return 0;
    }

    const alloc_block_t *block =
        (const alloc_block_t *)((const uint8_t *)pointer - sizeof(alloc_block_t));
    const uint8_t *start = heap->arena;
    const uint8_t *end = heap->arena + heap->arena_size;

    if ((const uint8_t *)block < start ||
        (const uint8_t *)block + sizeof(alloc_block_t) > end) {
        return 0;
    }
    if (block->magic != ALLOC_MAGIC || block_is_free(block)) {
        return 0;
    }
    if (size != NULL) {
        *size = block_size(block);
    }
    return 1;
}

size_t alloc_free_bytes(const allocator_t *heap)
{
    size_t total = 0;

    for (const alloc_block_t *block = heap->head; block != NULL; block = block->next) {
        if (block_is_free(block)) {
            total += block_size(block);
        }
    }
    return total;
}

size_t alloc_used_bytes(const allocator_t *heap)
{
    size_t total = 0;

    for (const alloc_block_t *block = heap->head; block != NULL; block = block->next) {
        if (!block_is_free(block)) {
            total += block_size(block);
        }
    }
    return total;
}
