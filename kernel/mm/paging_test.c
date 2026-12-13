/* paging_test.c — 页表自检（`paging` 命令）
 *
 * 分页这类东西最难的不是"写出来"，而是"证明它真的按以为的那样映射着"。
 * 屏幕上看不出区别：漏映射一页和映射错一页都可能要等到某个程序踩上去才暴露，
 * 而那时候现场已经没了。所以这里把整张地图编成一张表，逐条问页表本人：
 *
 *   - 该在的页在不在、权限对不对（内核区 supervisor、用户区 user）；
 *   - 该不在的页（guard 页、程序窗口之外、1 MiB 以上）是不是真的没有；
 *   - 系统调用入口的那道检查（paging_user_range_ok）对边界地址的答案对不对。
 *
 * 只打印失败项。全过时只有一行汇总，所以它可以常驻在 `paging` 命令里。
 */
#include "paging.h"
#include "console.h"
#include "program.h"
#include "types.h"

/* 三个位就够描述"谁能干什么"；其余的硬件位（Accessed/Dirty）不该被断言 */
#define FLAGS_PWU (PAGE_PRESENT | PAGE_WRITE | PAGE_USER)
#define FLAGS_PW  (PAGE_PRESENT | PAGE_WRITE)

typedef struct {
    const char *name;
    uint32_t    address;
    uint32_t    want;              /* 期望的 P/W/U 三位；0 = 必须未映射 */
} page_probe_t;

/* 地图的每一段都至少有一条探针落在上面，另外几条专挑边界：
 * 每段的第一页、最后一页、以及紧挨着它的那一页。 */
static const page_probe_t page_probes[] = {
    { "kernel image (.text)",        0x00009000u,             FLAGS_PW },
    { "boot info / page 0",          0x00000400u,             FLAGS_PW },
    { "VGA text buffer",             0x000B8000u,             FLAGS_PW },
    { "font plane 2 window",         0x000A0000u,             FLAGS_PW },
    { "boot stack, first page",      KERNEL_STACK_TOP - PAGE_BYTES, FLAGS_PW },
    { "kernel stack guard",          KERNEL_STACK_GUARD,      0 },
    { "first page above 1 MiB",      KERNEL_MAP_LIMIT,        0 },
    { "program window, first page",  PROGRAM_BASE,            FLAGS_PWU },
    { "program window, last page",   PROGRAM_BASE + PROGRAM_MAX_BYTES - PAGE_BYTES,
                                                              FLAGS_PWU },
    { "first page past the window",  PROGRAM_BASE + PROGRAM_MAX_BYTES, 0 },
    { "user stack, first page",      PROGRAM_STACK_BASE,      FLAGS_PWU },
    { "user stack, last page",       PROGRAM_STACK_TOP - PAGE_BYTES, FLAGS_PWU },
    { "user stack guard",            PROGRAM_STACK_BASE - PAGE_BYTES, 0 },
};

typedef struct {
    const char *name;
    uint32_t    address;
    uint32_t    length;
    int         need_write;
    int         want;              /* 1 = 整段可用，0 = 必须被拒 */
} page_range_t;

static const page_range_t page_ranges[] = {
    { "program window as a syscall buffer",
      PROGRAM_BASE, PROGRAM_MAX_BYTES, 1, 1 },
    { "user stack as a syscall buffer",
      PROGRAM_STACK_BASE, PROGRAM_STACK_BYTES, 1, 1 },
    /* 跨页：缓冲区从一页的末尾跨到下一页开头，两页都得单独查 */
    { "buffer crossing a page boundary",
      PROGRAM_BASE + PAGE_BYTES - 16u, 32u, 1, 1 },
    /* 内核地址：能读也不行，U 位为 0 */
    { "kernel image as a syscall buffer",
      0x00009000u, 16u, 0, 0 },
    { "kernel image as a writable buffer",
      0x00009000u, 16u, 1, 0 },
    { "first byte past the program window",
      PROGRAM_BASE + PROGRAM_MAX_BYTES, 1u, 0, 0 },
    /* 从 guard 页最后一字节跨进用户栈一页：整段必须被拒 */
    { "buffer straddling the stack guard",
      PROGRAM_STACK_BASE - 16u, 32u, 0, 0 },
    /* 32 位回绕：0xFFFFFFF0 + 0x20 会绕回 0，不能当成"长度 0x10 的合法区间" */
    { "buffer that wraps the 32-bit address space",
      0xFFFFFFF0u, 0x20u, 0, 0 },
};

#define PROBE_COUNT ((int)(sizeof(page_probes) / sizeof(page_probes[0])))
#define RANGE_COUNT ((int)(sizeof(page_ranges) / sizeof(page_ranges[0])))

/* ------------------------------------------------------------ 单项检查 */

static int check_state(void)
{
    int failures = 0;

    if (!paging_enabled()) {
        kprintf("  FAIL paging is not enabled (CR0.PG is clear)\n");
        failures++;
    }
    /* CR3 的低 12 位是标志位，真正的页目录地址必须 4 KiB 对齐 */
    if ((paging_directory() & 0xFFFu) != 0) {
        kprintf("  FAIL CR3=0x%08x is not page aligned\n", paging_directory());
        failures++;
    }
    /* CR0 的最高位就是 PG；paging_enabled() 只是软件标志，这里问硬件 */
    if ((paging_cr0() & 0x80000000u) == 0) {
        kprintf("  FAIL CR0=0x%08x has no PG bit\n", paging_cr0());
        failures++;
    }
    return failures;
}

static int check_probes(void)
{
    int failures = 0;

    for (int i = 0; i < PROBE_COUNT; i++) {
        const page_probe_t *probe = &page_probes[i];
        uint32_t entry = 0;
        uint32_t got;

        got = paging_lookup(probe->address, &entry) ? (entry & FLAGS_PWU) : 0;
        if (got != probe->want) {
            /* 两行：名字一行、数字一行。拼成一行会超过 80 列，控制台折行之后
             * 更难读（实测过：折行正好把 "expected" 和它的值拆开）。 */
            kprintf("  FAIL page \"%s\"\n", probe->name);
            kprintf("       0x%08x has flags 0x%03x, expected 0x%03x\n",
                    probe->address, got, probe->want);
            failures++;
        }
    }
    return failures;
}

static int check_ranges(void)
{
    int failures = 0;

    for (int i = 0; i < RANGE_COUNT; i++) {
        const page_range_t *range = &page_ranges[i];
        int got = paging_user_range_ok(range->address, range->length, range->need_write);

        if (got != range->want) {
            kprintf("  FAIL range \"%s\"\n", range->name);
            kprintf("       0x%08x + %u (%s): %s, expected %s\n",
                    range->address, range->length,
                    range->need_write ? "write" : "read",
                    got ? "accepted" : "rejected",
                    range->want ? "accepted" : "rejected");
            failures++;
        }
    }
    return failures;
}

/* ------------------------------------------------------------ 入口 */

int paging_selftest(void)
{
    const int total = PROBE_COUNT + RANGE_COUNT + 3;
    int failures = 0;

    failures += check_state();
    failures += check_probes();
    failures += check_ranges();

    kprintf("paging checks: %d passed, %d failed\n", total - failures, failures);
    return failures;
}
