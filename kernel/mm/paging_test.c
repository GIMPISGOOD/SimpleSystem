/* paging_test.c — 页表自检（`paging` 命令）
 *
 * 分页这类东西最难的不是"写出来"，而是"证明它真的按以为的那样映射着"。
 * 屏幕上看不出区别：漏映射一页和映射错一页都可能要等到某个程序踩上去才暴露，
 * 而那时候现场已经没了。所以这里把整张地图编成一张表，逐条问页表本人。
 *
 * M4b 之后有**两种**地址空间要验：
 *   1. pid 0（内核线程）的空间：0--4 MiB 恒等映射 + guard 页，**没有任何用户窗口**；
 *   2. 随便造一个用户空间：镜像页 + 16 页用户栈，其余不映射，销毁后页框必须全部还回去。
 *
 * 第 2 种走真实的 paging_create_user_space()/paging_destroy_user_space()，
 * 所以这一段同时也在测页框分配与回收。
 */
#include "paging.h"
#include "console.h"
#include "frame.h"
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

/* pid 0 的地图：内核区一直到 4 MiB（包括 1--4 MiB 的页框池），没有用户窗口 */
static const page_probe_t kernel_probes[] = {
    { "kernel image (.text)",        0x00009000u,             FLAGS_PW },
    { "boot info / page 0",          0x00000400u,             FLAGS_PW },
    { "VGA text buffer",             0x000B8000u,             FLAGS_PW },
    { "font plane 2 window",         0x000A0000u,             FLAGS_PW },
    { "boot stack, first page",      KERNEL_STACK_TOP - PAGE_BYTES, FLAGS_PW },
    { "kernel stack guard",          KERNEL_STACK_GUARD,      0 },
    { "frame pool (2 MiB mark)",     0x00200000u,             FLAGS_PW },
    { "program window (pid 0 has none)", PROGRAM_BASE,        0 },
    { "user stack (pid 0 has none)", PROGRAM_STACK_BASE,      0 },
    { "first page above 4 MiB",      KERNEL_MAP_LIMIT,        0 },
};

#define PROBE_COUNT ((int)(sizeof(kernel_probes) / sizeof(kernel_probes[0])))

/* 造出来的用户空间：一个 4 KiB 的镜像 + 16 页栈 */
#define TEST_IMAGE_BYTES PAGE_BYTES

typedef struct {
    const char *name;
    uint32_t    address;
    uint32_t    want;
} space_probe_t;

static const space_probe_t space_probes[] = {
    { "image page 0",           PROGRAM_BASE,                     FLAGS_PWU },
    { "image page 1 (past image)", PROGRAM_BASE + PAGE_BYTES,     0 },
    { "window, last page",      PROGRAM_BASE + PROGRAM_MAX_BYTES - PAGE_BYTES, 0 },
    /* B2 之后栈页只是"预留"（软件位、没有 present）：对 lookup 来说就是"不存在"，
     * 真正的兑现由下面 check_user_space() 里的 paging_fault_in 验证 */
    { "user stack, first page", PROGRAM_STACK_BASE,               0 },
    { "user stack, last page",  PROGRAM_STACK_TOP - PAGE_BYTES,   0 },
    { "user stack guard",       PROGRAM_STACK_BASE - PAGE_BYTES, 0 },
};

#define SPACE_PROBE_COUNT ((int)(sizeof(space_probes) / sizeof(space_probes[0])))

typedef struct {
    const char *name;
    uint32_t    address;
    uint32_t    length;
    int         need_write;
    int         want;              /* 1 = 整段可用，0 = 必须被拒 */
} page_range_t;

/* 区间检查在**用户空间生效时**做（paging_user_range_ok 查的是当前 CR3） */
static const page_range_t space_ranges[] = {
    { "image page as a read buffer",   PROGRAM_BASE, PAGE_BYTES, 0, 1 },
    { "image page as a write buffer",  PROGRAM_BASE, PAGE_BYTES, 1, 1 },
    { "first byte past the image",     PROGRAM_BASE + PAGE_BYTES, 1u, 0, 0 },
    { "user stack guard",              PROGRAM_STACK_BASE - PAGE_BYTES, 1u, 0, 0 },
    { "kernel image from user space",  0x00009000u, 16u, 0, 0 },
    { "32-bit wrap-around",            0xFFFFFFF0u, 0x20u, 0, 0 },
};

#define RANGE_COUNT ((int)(sizeof(space_ranges) / sizeof(space_ranges[0])))

/* ------------------------------------------------------------ 检查 */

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

static void report_mismatch(const char *kind, const char *name, uint32_t address,
                            uint32_t got, uint32_t want)
{
    /* 两行：名字一行、数字一行。拼成一行会超过 80 列，折行之后更难读。 */
    kprintf("  FAIL %s \"%s\"\n", kind, name);
    kprintf("       0x%08x has flags 0x%03x, expected 0x%03x\n", address, got, want);
}

static int check_kernel_probes(void)
{
    int failures = 0;

    for (int i = 0; i < PROBE_COUNT; i++) {
        const page_probe_t *probe = &kernel_probes[i];
        uint32_t entry = 0;
        uint32_t got;

        got = paging_lookup(probe->address, &entry) ? (entry & FLAGS_PWU) : 0;
        if (got != probe->want) {
            report_mismatch("page", probe->name, probe->address, got, probe->want);
            failures++;
        }
    }
    return failures;
}

/* M7：确认池子真的变大了，而且窗口能把 4 MiB 以上的页框映射进来读写。
 * 这一条是"内核能不能用上 >4 MiB 内存"的唯一直接证据。 */
static int check_high_memory(void)
{
    int failures = 0;

    if (frame_total() <= 768u) {
        kprintf("  FAIL frame pool did not grow: %u frames\n", frame_total());
        failures++;
    }

    /* 分配器永远从最低的空闲页框开始给，所以要先"占住"低池那一批，
     * 才能拿到一个真正在 4 MiB 以上的页框——那才是恒等映射覆盖不到的地方。 */
    static uint32_t held[900];
    uint32_t held_count = 0;
    uint32_t frame = 0;

    for (uint32_t i = 0; i < 900u; i++) {
        uint32_t candidate = frame_alloc();
        if (candidate == 0) {
            break;
        }
        if (candidate >= 0x00400000u) {
            frame = candidate;
            break;
        }
        held[held_count++] = candidate;
    }

    if (frame == 0) {
        kprintf("  FAIL could not reach a frame above 4 MiB (pool %u frames)\n",
                frame_total());
        for (uint32_t i = 0; i < held_count; i++) {
            frame_free(held[i]);
        }
        return failures + 1;
    }

    /* 经窗口写一个图案，解除映射后再映射一次读回来：证明窗口指向的确实是那一页 */
    uint32_t *page = (uint32_t *)paging_window_map(0, frame);
    if (page == 0) {
        kprintf("  FAIL window map returned NULL\n");
        frame_free(frame);
        return failures + 1;
    }
    page[0] = 0x5A5A1234u;
    page[1023] = 0xA5A54321u;
    paging_window_unmap(0);

    page = (uint32_t *)paging_window_map(0, frame);
    if (page[0] != 0x5A5A1234u || page[1023] != 0xA5A54321u) {
        kprintf("  FAIL window round-trip mismatch (0x%08x, 0x%08x)\n",
                page[0], page[1023]);
        failures++;
    }
    paging_window_unmap(0);

    /* 解除映射之后，窗口内那一页必须回到"不可访问" */
    uint32_t entry = 0;
    if (paging_lookup(WINDOW_BASE, &entry)) {
        kprintf("  FAIL the window slot is still mapped after unmap\n");
        failures++;
    }

    frame_free(frame);
    for (uint32_t i = 0; i < held_count; i++) {
        frame_free(held[i]);
    }
    return failures;
}

static int check_user_space(void)
{
    const uint32_t kernel_directory = paging_kernel_directory();
    uint32_t directory = 0;
    uint32_t used_before = frame_used();
    int failures = 0;

    if (paging_create_user_space(TEST_IMAGE_BYTES, &directory) != 0) {
        kprintf("  FAIL cannot create a user address space (out of frames)\n");
        return 1;
    }

    for (int i = 0; i < SPACE_PROBE_COUNT; i++) {
        const space_probe_t *probe = &space_probes[i];
        uint32_t entry = 0;
        uint32_t got;

        got = paging_lookup_in(directory, probe->address, &entry) ? (entry & FLAGS_PWU) : 0;
        if (got != probe->want) {
            report_mismatch("space page", probe->name, probe->address, got, probe->want);
            failures++;
        }
    }

    /* 区间检查必须在**这个**空间生效时做：paging_user_range_ok 查的是当前 CR3 */
    paging_activate(directory);
    for (int i = 0; i < RANGE_COUNT; i++) {
        const page_range_t *range = &space_ranges[i];
        int got = paging_user_range_ok(range->address, range->length, range->need_write);

        if (got != range->want) {
            kprintf("  FAIL range \"%s\"\n", range->name);
            kprintf("       0x%08x + %u: %s, expected %s\n",
                    range->address, range->length,
                    got ? "accepted" : "rejected",
                    range->want ? "accepted" : "rejected");
            failures++;
        }
    }
    /* B2：栈是预留页——区间检查必须认它，fault-in 之后必须真的出现一页 */
    if (!paging_user_range_ok(PROGRAM_STACK_BASE, PROGRAM_STACK_BYTES, 1)) {
        kprintf("  FAIL the reserved stack is rejected by the range check\n");
        failures++;
    }
    uint32_t before_fill = frame_used();
    if (!paging_fault_in(PROGRAM_STACK_TOP - PAGE_BYTES)) {
        kprintf("  FAIL faulting in the reserved stack page failed\n");
        failures++;
    } else if (frame_used() != before_fill + 1u ||
               !paging_lookup(PROGRAM_STACK_TOP - PAGE_BYTES, NULL)) {
        kprintf("  FAIL the reserved stack page did not materialise\n");
        failures++;
    }

    paging_activate(kernel_directory);

    paging_destroy_user_space(directory);

    /* 销毁之后页框必须一个不少地回来——漏一个就是每 spawn 一次漏 4 KiB */
    if (frame_used() != used_before) {
        kprintf("  FAIL destroying the space leaked frames: %u used, expected %u\n",
                frame_used(), used_before);
        failures++;
    }

    return failures;
}

/* ------------------------------------------------------------ 入口 */

int paging_selftest(void)
{
    const int total = 3 + PROBE_COUNT + SPACE_PROBE_COUNT + RANGE_COUNT + 1;
    int failures = 0;

    failures += check_state();
    failures += check_kernel_probes();
    failures += check_high_memory();
    failures += check_user_space();

    kprintf("paging checks: %d passed, %d failed\n", total - failures, failures);
    return failures;
}
