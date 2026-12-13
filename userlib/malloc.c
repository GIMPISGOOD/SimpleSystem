/* malloc.c — 建立在 SYS_BRK 之上的 bump 分配器
 *
 * 内核在 `0x480000` 起给每个进程留了一段堆（镜像窗口之后、用户栈之前），
 * `sys_brk(n)` 把"已提交的末尾"推到 n，并把新覆盖的页从页框池里分配、映射进来。
 * 所以第一次写 malloc 拿到的内存时，页已经在了。
 *
 * 这里刻意只做 bump：malloc 把指针往后推，free 什么也不做。对"跑一会儿就退出"
 * 的用户程序足够；真要做通用分配器，得先有 free 链表，那是另一个话题。
 */
#include "userlib.h"
#include "syscall.h"

static uint32_t heap_start;
static uint32_t heap_end;

void *malloc(size_t size)
{
    if (size == 0) {
        return 0;
    }
    if (heap_start == 0) {
        int base = sys_brk(0);              /* 第一次：问内核堆从哪里开始 */
        if (base < 0) {
            return 0;
        }
        heap_start = (uint32_t)base;
        heap_end = heap_start;
    }

    uint32_t end = (heap_end + (uint32_t)size + 15u) & ~15u;
    if (end < heap_end) {
        return 0;                           /* 32 位回绕 */
    }
    if (sys_brk(end) < 0) {
        return 0;                           /* 页框不够，或者越过了堆的上界 */
    }

    void *result = (void *)heap_end;
    heap_end = end;
    return result;
}

void free(void *pointer)
{
    (void)pointer;                          /* bump 分配器：不回收 */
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
