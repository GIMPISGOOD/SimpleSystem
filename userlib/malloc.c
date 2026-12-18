/* malloc.c — 建在 SYS_BRK 上的堆（free list，见 alloc.c）+ 大块匿名 mmap
 *
 * 小块从 0x480000 起（内核的 PROC_HEAP_BASE），每次要更多内存就 sys_brk 推一段、
 * 再把新段 alloc_expand 接到分配器尾部；分配器本身是纯函数，主机侧有单测。
 * 阶段 27 起内核把堆上限放到用户栈 guard 之下（0x7FFEF000），用户侧不再写死
 * 旧的 5 MiB HEAP_LIMIT，扩堆失败直接由 sys_brk 返回 ENOMEM。
 *
 * >=128 KiB 的分配不碰 brk 堆：走内核匿名 mmap，布局是
 *   [页对齐的映射起点][16 字节头][payload...]
 * 头里记映射总长，free/munmap 靠它区分。这样大分配不会把堆顶顶到 mmap 区，
 * 也避免堆里的大块碎片长期占着页框。分配器（alloc.c）不知道 mmap 的存在。
 */
#include "alloc.h"
#include "sys/mman.h"
#include "syscall.h"
#include "userlib.h"

#define HEAP_CHUNK   (32u * 1024u)
#define MMAP_THRESHOLD (128u * 1024u)
#define MMAP_MAGIC     0x4D4D4150u          /* "MMAP" */
#define PAGE_BYTES     4096u

typedef struct {
    uint32_t magic;
    uint32_t total;                         /* 整个映射的字节数（页对齐） */
    uint32_t size;                          /* 用户请求的载荷字节数 */
    uint32_t reserved;
} mmap_header_t;

static allocator_t heap;
static int heap_ready;

static int pointer_in_heap(const void *pointer)
{
    const uint8_t *p = (const uint8_t *)pointer;

    return heap_ready && heap.arena != NULL &&
           p >= heap.arena && p < heap.arena + heap.arena_size;
}

static mmap_header_t *mmap_header_of(void *pointer)
{
    return (mmap_header_t *)((uint8_t *)pointer - sizeof(mmap_header_t));
}

/* 把堆尾往前推 want 字节（成功返回旧的 brk，失败 -1） */
static int heap_extend(size_t want)
{
    int current = sys_brk(0);                   /* 0 = 查询当前末尾 */

    if (current <= 0) {
        return -1;
    }
    if (want > (size_t)-1 - (size_t)current) {
        return -1;
    }
    if (sys_brk((uint32_t)((size_t)current + want)) < 0) {
        return -1;
    }
    return current;
}

static void *malloc_mmap(size_t size)
{
    size_t total = size + sizeof(mmap_header_t);
    uint32_t rounded;
    int result;
    mmap_header_t *header;

    if (total < size || total > (size_t)-1 - (PAGE_BYTES - 1u)) {
        errno = ENOMEM;
        return NULL;
    }
    rounded = (uint32_t)((total + PAGE_BYTES - 1u) & ~(size_t)(PAGE_BYTES - 1u));
    result = sys_mmap(NULL, rounded, SYS_PROT_READ | SYS_PROT_WRITE,
                      SYS_MAP_PRIVATE | SYS_MAP_ANONYMOUS);
    if (result < 0) {
        errno = ENOMEM;                         /* malloc 失败统一报 ENOMEM */
        return NULL;
    }
    header = (mmap_header_t *)(uintptr_t)result;
    header->magic = MMAP_MAGIC;
    header->total = rounded;
    header->size = (uint32_t)size;
    header->reserved = 0;
    return (uint8_t *)header + sizeof(mmap_header_t);
}

void *malloc(size_t size)
{
    if (size >= MMAP_THRESHOLD) {
        return malloc_mmap(size);
    }

    if (!heap_ready) {
        int base = heap_extend(HEAP_CHUNK);
        if (base < 0) {
            return NULL;
        }
        int after = sys_brk(0);
        alloc_init(&heap, (void *)(uintptr_t)base, (size_t)(after - base));
        heap_ready = 1;
    }

    void *result = alloc_alloc(&heap, size);
    if (result != NULL) {
        return result;
    }

    /* 没找到合适的块：扩一段再试。要按"请求 + 块头"来扩，否则永远差一点 */
    size_t want = HEAP_CHUNK;
    if (want < size + 2u * sizeof(alloc_block_t) + ALLOC_ALIGN) {
        want = size + 2u * sizeof(alloc_block_t) + ALLOC_ALIGN;
    }
    int base = heap_extend(want);
    if (base < 0) {
        return NULL;
    }
    int after = sys_brk(0);
    if (!alloc_expand(&heap, (void *)(uintptr_t)base, (size_t)(after - base))) {
        return NULL;
    }
    return alloc_alloc(&heap, size);
}

void free(void *pointer)
{
    if (pointer == NULL) {
        return;
    }
    if (pointer_in_heap(pointer)) {
        alloc_free(&heap, pointer);
        return;
    }
    if ((uintptr_t)pointer < sizeof(mmap_header_t)) {
        return;
    }
    mmap_header_t *header = mmap_header_of(pointer);
    if (header->magic == MMAP_MAGIC) {
        header->magic = 0;
        sys_munmap((void *)header, header->total);
    }
}

/* calloc：乘出总长前先检查溢出；清零后返回 */
void *calloc(size_t count, size_t size)
{
    if (size != 0 && count > (size_t)-1 / size) {
        errno = ENOMEM;
        return NULL;
    }
    size_t total = count * size;
    void *memory = malloc(total);

    if (memory != NULL) {
        memset(memory, 0, total);
    }
    return memory;
}

/* realloc：没有原地缩/扩（改成新块 + 拷贝 + 释放旧块，语义等价）。
 * 小块的大小来自 brk 分配器的块头，大块来自 mmap 头；非法指针返回 NULL。 */
void *realloc(void *pointer, size_t size)
{
    if (pointer == NULL) {
        return malloc(size);
    }
    if (size == 0) {
        free(pointer);
        return NULL;
    }

    size_t old_size = 0;
    if (pointer_in_heap(pointer)) {
        if (!alloc_size(&heap, pointer, &old_size)) {
            return NULL;
        }
    } else {
        if ((uintptr_t)pointer < sizeof(mmap_header_t)) {
            return NULL;
        }
        mmap_header_t *header = mmap_header_of(pointer);
        if (header->magic != MMAP_MAGIC) {
            return NULL;
        }
        old_size = header->size;
    }
    void *fresh = malloc(size);
    if (fresh == NULL) {
        return NULL;
    }
    memcpy(fresh, pointer, (old_size < size) ? old_size : size);
    free(pointer);
    return fresh;
}

/* strdup 要堆，所以放在这里而不是 string.c —— 这样 string.c 保持"纯函数"，
 * 能在主机侧单元测试里直接链接。 */
char *strdup(const char *text)
{
    size_t length = strlen(text) + 1;
    char *copy = (char *)malloc(length);

    if (copy != NULL) {
        memcpy(copy, text, length);
    }
    return copy;
}
