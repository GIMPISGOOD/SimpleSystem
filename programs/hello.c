/* hello.c — M5a-2 示例：main / argv / printf / malloc 都用上了
 *
 * 和 M1 时代的 hello 相比，唯一变化的是"外壳"：入口由 crt0 提供，程序写普通的
 * int main(int argc, char **argv)，用 return 结束。ring 3、系统调用、页表这些
 * 事实都还在（下面每一行输出都能证明），但程序不需要知道它们。
 *
 * 期望输出（run hello.exe alpha beta）：
 *   Hello from ring 3!
 *   my cs = 0x001b, cpl = 3
 *   argc = 3
 *     argv[0] = hello.exe   <- 程序名（命令行里写的那个）
 *     argv[1] = alpha
 *     argv[2] = beta
 *   ...
 *   malloc: 98304 bytes at 0x00480000, verify ok
 *   returning 0 from main
 */
#include "userlib.h"
#include "syscall.h"

static uint32_t read_cs(void)
{
    uint32_t cs;

    __asm__ __volatile__("mov %%cs, %0" : "=r"(cs));
    return cs;
}

int main(int argc, char **argv)
{
    const uint32_t heap_bytes = 96u * 1024u;
    uint32_t cs = read_cs();

    printf("Hello from ring 3!\n");
    printf("my cs = 0x%04x, cpl = %u\n", cs, cs & 3u);

    printf("argc = %d\n", argc);
    for (int i = 0; i < argc; i++) {
        printf("  argv[%d] = %s\n", i, argv[i]);
    }

    uint32_t total = 0;
    for (uint32_t i = 1; i <= 10; i++) {
        total += i * i;
    }
    printf("sum of squares 1..10 = %u\n", total);

    /* 系统调用不会直接相信用户指针 */
    int rejected = sys_write((const char *)(uintptr_t)0x9000u, 4);
    printf("write to kernel memory rejected: %s\n", (rejected < 0) ? "yes" : "no");

    /* 堆：96 KiB，写完再读回来。第一次写之前那些页已经由 SYS_BRK 映射好了。 */
    uint8_t *block = (uint8_t *)malloc(heap_bytes);
    if (block == 0) {
        printf("malloc: FAILED\n");
        return 1;
    }
    for (uint32_t i = 0; i < heap_bytes; i++) {
        block[i] = (uint8_t)(i * 7u + 3u);
    }
    int ok = 1;
    for (uint32_t i = 0; i < heap_bytes; i++) {
        if (block[i] != (uint8_t)(i * 7u + 3u)) {
            ok = 0;
            break;
        }
    }
    printf("malloc: %u bytes at 0x%08x, verify %s\n",
           heap_bytes, (uint32_t)(uintptr_t)block, ok ? "ok" : "FAILED");

    /* free 之后同样大小的请求应该复用刚才那块（free list + 首次适配） */
    free(block);
    void *again = malloc(heap_bytes);
    printf("free reuse: %s\n", (again == block) ? "yes" : "no");

    printf("returning 0 from main\n");
    /* snprintf：格式化到内存（M6c 第二批）。纯函数，主机侧单测覆盖。 */
    char summary[64];
    snprintf(summary, sizeof(summary), "snprintf: %s %05d %x", "ok", 42, 0xbeefu);
    printf("%s\n", summary);

    return 0;
}
