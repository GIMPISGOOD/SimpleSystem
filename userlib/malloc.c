/* malloc.c — 建在 SYS_BRK 上的堆（free list，见 alloc.c）
 *
 * 堆从 0x480000 起（内核的 PROC_HEAP_BASE），每次要更多内存就 sys_brk 推一段、
 * 再把新段 alloc_expand 接到分配器尾部。分配器本身是纯函数，主机侧有单测。
 *
 * 打包的节奏：首次 32 KiB，之后不够就按需扩（至少 32 KiB，或比请求多一点）。
 * 这样 hello 这种"临时要 96 KiB"的程序只会在真正用到时才占页框。
 */
#include "alloc.h"
#include "syscall.h"
#include "userlib.h"

#define HEAP_CHUNK   (32u * 1024u)
#define HEAP_LIMIT   0x00500000u        /* 与内核的 PROC_HEAP_LIMIT 一致 */

static allocator_t heap;
static int heap_ready;

/* 把堆尾往前推 want 字节（成功返回新的 brk，失败 -1） */
static int heap_extend(size_t want)
{
    int current = sys_brk(0);                   /* 0 = 查询当前末尾 */

    if (current <= 0) {
        return -1;
    }
    if ((size_t)current + want > HEAP_LIMIT) {
        want = (size_t)(HEAP_LIMIT - (uint32_t)current);
    }
    if (want < sizeof(alloc_block_t) + ALLOC_ALIGN) {
        return -1;
    }
    if (sys_brk((uint32_t)current + (uint32_t)want) < 0) {
        return -1;
    }
    return current;
}

void *malloc(size_t size)
{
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
    if (heap_ready) {
        alloc_free(&heap, pointer);
    }
}

/* calloc：乘出总长前先检查溢出；清零后返回 */
void *calloc(size_t count, size_t size)
{
    if (size != 0 && count > (size_t)-1 / size) {
        errno = ULIB_ERR_RANGE;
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
 * 旧块大小来自分配器的块头；指针非法时返回 NULL 且不动 errno（标准没规定）。 */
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
    if (!heap_ready || !alloc_size(&heap, pointer, &old_size)) {
        return NULL;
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
