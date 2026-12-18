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
#include "vma.h"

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
    { "high user space (pid 0 has none)", 0x40000000u,        0 },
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
    { "user stack guard",       PROGRAM_STACK_GUARD,              0 },
    { "high user space, no VMA", 0x40000000u,                     0 },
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
     * 才能拿到一个真正在 4 MiB 以上的页框——那才是恒等映射覆盖不到的地方。
     * 占住的链存在页框自己里面：不占 .bss，免得把镜像顶到 guard 页。 */
    uint32_t held_head = 0;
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
        uint32_t *holder = (uint32_t *)paging_window_map(0, candidate);
        holder[0] = held_head;
        paging_window_unmap(0);
        held_head = candidate;
    }

    if (frame == 0) {
        kprintf("  FAIL could not reach a frame above 4 MiB (pool %u frames)\n",
                frame_total());
        while (held_head != 0) {
            uint32_t *holder = (uint32_t *)paging_window_map(0, held_head);
            uint32_t next = holder[0];
            paging_window_unmap(0);
            frame_free(held_head);
            held_head = next;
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
    while (held_head != 0) {
        uint32_t *holder = (uint32_t *)paging_window_map(0, held_head);
        uint32_t next = holder[0];
        paging_window_unmap(0);
        frame_free(held_head);
        held_head = next;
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

/* ------------------------------------------------------------ 阶段 27：VMA / COW / OOM */

static int check_vma(void)
{
    const uint32_t used_before = frame_used();
    vma_t *list = NULL;
    int failures = 0;

    if (vma_add(&list, 0x10000000u, 0x10001000u,
                VMA_PROT_READ | VMA_PROT_WRITE, VMA_KIND_ANON) != 0 ||
        vma_add(&list, 0x10002000u, 0x10004000u,
                VMA_PROT_READ, VMA_KIND_ANON) != 0) {
        kprintf("  FAIL cannot build a VMA list\n");
        vma_destroy(&list);
        return 1;
    }
    if (vma_find(list, 0x10000000u) == NULL ||
        vma_find(list, 0x10001000u) != NULL ||
        vma_find(list, 0x10002800u) == NULL) {
        kprintf("  FAIL vma_find returned wrong node\n");
        failures++;
    }
    if (!vma_overlaps(list, 0x10000000u, 0x10000800u) ||
        vma_overlaps(list, 0x10001000u, 0x10002000u) ||
        !vma_cover(list, 0x10000000u, 0x10001000u) ||
        vma_cover(list, 0x10000000u, 0x10004000u)) {
        kprintf("  FAIL vma overlap/cover check\n");
        failures++;
    }
    if (vma_split_at(&list, 0x10000800u) != 0) {
        kprintf("  FAIL vma_split_at failed\n");
        failures++;
    } else {
        vma_t *left = vma_find(list, 0x10000000u);
        vma_t *right = vma_find(list, 0x10000800u);

        if (left == NULL || right == NULL ||
            left->end != 0x10000800u || right->start != 0x10000800u) {
            kprintf("  FAIL vma pieces\n");
            failures++;
        }
    }
    if (vma_remove_range(&list, 0x10000800u, 0x10002000u) != 0 ||
        vma_find(list, 0x10000800u) != NULL ||
        vma_find(list, 0x10000000u) == NULL ||
        vma_find(list, 0x10002000u) == NULL) {
        kprintf("  FAIL vma trim\n");
        failures++;
    }
    if (vma_remove_range(&list, 0x10000000u, 0x10004000u) != 0 ||
        list != NULL) {
        kprintf("  FAIL vma empty\n");
        failures++;
    }

    /* 200 个节点会跨两个 slab 页；用完必须把两页都还给页框池 */
    int added = 0;
    for (uint32_t i = 0; i < 200u; i++) {
        uint32_t start = 0x20000000u + i * 0x2000u;
        if (vma_add(&list, start, start + PAGE_BYTES,
                    VMA_PROT_READ, VMA_KIND_ANON) != 0) {
            break;
        }
        added++;
    }
    if (added != 200) {
        kprintf("  FAIL slab %d\n", added);
        failures++;
    }
    vma_destroy(&list);
    if (frame_used() != used_before) {
        kprintf("  FAIL slab leak %u/%u\n",
                frame_used(), used_before);
        failures++;
    }
    return failures;
}

static int entry_lookup(uint32_t address, uint32_t *entry)
{
    return paging_lookup(address, entry);
}

static int check_cow(void)
{
    const uint32_t kernel_directory = paging_kernel_directory();
    const uint32_t used_before = frame_used();
    uint32_t directory = 0;
    const uint32_t addr_a = 0x40000000u;
    const uint32_t addr_b = 0x40001000u;
    const uint32_t addr_c = 0x40002000u;
    const uint32_t addr_d = 0x40003000u;
    int failures = 0;

    if (paging_create_user_space(TEST_IMAGE_BYTES, &directory) != 0) {
        kprintf("  FAIL cannot create a space for COW test\n");
        return 1;
    }
    paging_activate(directory);

    uint32_t frame = frame_alloc();
    uint32_t new_a = 0;
    uint32_t new_b = 0;
    if (frame == 0) {
        kprintf("  FAIL COW test cannot allocate a frame\n");
        failures++;
        goto done;
    }
    uint32_t *page = (uint32_t *)paging_window_map(0, frame);
    page[0] = 0x11223344u;
    page[1023] = 0xAABBCCDDu;
    paging_window_unmap(0);

    if (paging_map_cow_user(addr_a, frame) != 0 ||
        paging_map_cow_user(addr_b, frame) != 0) {
        kprintf("  FAIL cow map\n");
        failures++;
        frame_free(frame);
        goto done;
    }
    uint32_t entry_a = 0;
    uint32_t entry_b = 0;
    if (!entry_lookup(addr_a, &entry_a) || !entry_lookup(addr_b, &entry_b) ||
        (entry_a & (PAGE_PRESENT | PAGE_USER | PAGE_SOFT_COW | PAGE_WRITE)) !=
            (PAGE_PRESENT | PAGE_USER | PAGE_SOFT_COW) ||
        (entry_b & (PAGE_PRESENT | PAGE_USER | PAGE_SOFT_COW | PAGE_WRITE)) !=
            (PAGE_PRESENT | PAGE_USER | PAGE_SOFT_COW) ||
        frame_refcount(frame) != 3u ||
        !paging_user_range_ok(addr_a, PAGE_BYTES, 1)) {
        kprintf("  FAIL COW mapping state is wrong\n");
        failures++;
    }

    uint32_t before_break = frame_used();
    if (!paging_cow_break(addr_a)) {
        kprintf("  FAIL cow break A\n");
        failures++;
    } else if (frame_used() != before_break + 1u ||
               !entry_lookup(addr_a, &entry_a) ||
               (entry_a & PAGE_FRAME_MASK) == (frame & PAGE_FRAME_MASK) ||
               (entry_a & (PAGE_PRESENT | PAGE_USER | PAGE_WRITE | PAGE_SOFT_COW)) !=
                   (PAGE_PRESENT | PAGE_USER | PAGE_WRITE) ||
               frame_refcount(frame) != 2u) {
        kprintf("  FAIL cow A\n");
        failures++;
    } else {
        new_a = entry_a & PAGE_FRAME_MASK;
        page = (uint32_t *)paging_window_map(1, new_a);
        if (page[0] != 0x11223344u || page[1023] != 0xAABBCCDDu) {
            kprintf("  FAIL COW break(A) copied wrong contents\n");
            failures++;
        }
        paging_window_unmap(1);
    }

    if (!paging_cow_break(addr_b)) {
        kprintf("  FAIL cow break B\n");
        failures++;
    } else if (frame_used() != before_break + 2u ||
               !entry_lookup(addr_b, &entry_b) ||
               (entry_b & PAGE_FRAME_MASK) == (frame & PAGE_FRAME_MASK) ||
               (entry_b & PAGE_FRAME_MASK) == new_a ||
               (entry_b & (PAGE_PRESENT | PAGE_USER | PAGE_WRITE | PAGE_SOFT_COW)) !=
                   (PAGE_PRESENT | PAGE_USER | PAGE_WRITE) ||
               frame_refcount(frame) != 1u) {
        kprintf("  FAIL cow B\n");
        failures++;
    }
    frame_free(frame);                         /* 释放我们自己拿着一份的旧页 */

    /* 只剩一个引用时，COW break 直接升级权限，不该再复制一页 */
    uint32_t solo = frame_alloc();
    if (solo == 0) {
        kprintf("  FAIL cow upgrade frame\n");
        failures++;
    } else {
        page = (uint32_t *)paging_window_map(0, solo);
        page[0] = 0x55667788u;
        paging_window_unmap(0);
        if (paging_map_cow_user(addr_c, solo) != 0) {
            kprintf("  FAIL COW upgrade setup failed\n");
            failures++;
            frame_free(solo);
        } else {
            frame_free(solo);                  /* 映射是唯一引用 */
            uint32_t before_upgrade = frame_used();
            if (!paging_cow_break(addr_c) ||
                frame_used() != before_upgrade ||
                !entry_lookup(addr_c, &entry_a) ||
                (entry_a & PAGE_FRAME_MASK) != (solo & PAGE_FRAME_MASK) ||
                (entry_a & (PAGE_PRESENT | PAGE_USER | PAGE_WRITE | PAGE_SOFT_COW)) !=
                    (PAGE_PRESENT | PAGE_USER | PAGE_WRITE)) {
                kprintf("  FAIL cow upgrade\n");
                failures++;
            }
        }
    }

    /* protect_cow：先映射一份带写权限的页 + 再加一个引用，应该转成 COW */
    uint32_t pair = frame_alloc();
    if (pair == 0) {
        kprintf("  FAIL cow pair frame\n");
        failures++;
    } else if (paging_map_user(addr_d, pair, PAGE_PROT_READ | PAGE_PROT_WRITE) != 0) {
        kprintf("  FAIL COW protect setup mapping failed\n");
        failures++;
        frame_free(pair);
    } else {
        page = (uint32_t *)paging_window_map(0, pair);
        page[0] = 0xCAFEBABEu;
        paging_window_unmap(0);
        frame_get(pair);
        if (paging_protect_cow(addr_d) != 0 ||
            !entry_lookup(addr_d, &entry_a) ||
            (entry_a & (PAGE_PRESENT | PAGE_USER | PAGE_SOFT_COW | PAGE_WRITE)) !=
                (PAGE_PRESENT | PAGE_USER | PAGE_SOFT_COW) ||
            !paging_cow_break(addr_d) ||
            !entry_lookup(addr_d, &entry_a) ||
            (entry_a & PAGE_FRAME_MASK) == (pair & PAGE_FRAME_MASK) ||
            (entry_a & (PAGE_PRESENT | PAGE_USER | PAGE_WRITE | PAGE_SOFT_COW)) !=
                (PAGE_PRESENT | PAGE_USER | PAGE_WRITE) ||
            frame_refcount(pair) != 1u) {
            kprintf("  FAIL cow protect\n");
            failures++;
        } else {
            page = (uint32_t *)paging_window_map(1, entry_a & PAGE_FRAME_MASK);
            if (page[0] != 0xCAFEBABEu) {
                kprintf("  FAIL COW page copied wrong contents\n");
                failures++;
            }
            paging_window_unmap(1);
        }
        frame_free(pair);
    }

done:
    paging_activate(kernel_directory);
    paging_destroy_user_space(directory);
    if (frame_used() != used_before) {
        kprintf("  FAIL cow leak %u/%u\n",
                frame_used(), used_before);
        failures++;
    }
    return failures;
}

static int check_protect(void)
{
    const uint32_t kernel_directory = paging_kernel_directory();
    const uint32_t used_before = frame_used();
    const uint32_t address = 0x40000000u;
    uint32_t directory = 0;
    uint32_t entry = 0;
    int failures = 0;

    if (paging_create_user_space(TEST_IMAGE_BYTES, &directory) != 0) {
        kprintf("  FAIL cannot create a space for protect test\n");
        return 1;
    }
    paging_activate(directory);

    if (paging_reserve_user(address, PAGE_PROT_READ | PAGE_PROT_WRITE) != 0 ||
        !paging_user_range_ok(address, PAGE_BYTES, 1)) {
        kprintf("  FAIL cannot reserve a page for protect test\n");
        failures++;
        goto done;
    }
    /* 预留页改只读后兑现：得到的必须是只读页 */
    if (paging_protect_user_range(address, address + PAGE_BYTES, PAGE_PROT_READ) != 0 ||
        !paging_fault_in(address) ||
        !entry_lookup(address, &entry) ||
        (entry & (PAGE_PRESENT | PAGE_USER | PAGE_WRITE)) !=
            (PAGE_PRESENT | PAGE_USER) ||
        paging_user_range_ok(address, PAGE_BYTES, 1)) {
        kprintf("  FAIL prot ro\n");
        failures++;
    }
    if (paging_protect_user_range(address, address + PAGE_BYTES, PAGE_PROT_NONE) != 0 ||
        !entry_lookup(address, &entry) ||
        (entry & (PAGE_PRESENT | PAGE_USER)) != PAGE_PRESENT ||
        paging_user_range_ok(address, PAGE_BYTES, 0)) {
        kprintf("  FAIL prot none\n");
        failures++;
    }
    if (paging_protect_user_range(address, address + PAGE_BYTES,
                                  PAGE_PROT_READ | PAGE_PROT_WRITE) != 0 ||
        !entry_lookup(address, &entry) ||
        (entry & (PAGE_PRESENT | PAGE_USER | PAGE_WRITE)) !=
            (PAGE_PRESENT | PAGE_USER | PAGE_WRITE) ||
        !paging_user_range_ok(address, PAGE_BYTES, 1)) {
        kprintf("  FAIL protect restore write failed\n");
        failures++;
    }
    paging_unmap_user_range(address, address + PAGE_BYTES);
    if (paging_lookup(address, &entry)) {
        kprintf("  FAIL unmap\n");
        failures++;
    }

done:
    paging_activate(kernel_directory);
    paging_destroy_user_space(directory);
    if (frame_used() != used_before) {
        kprintf("  FAIL prot leak %u/%u\n",
                frame_used(), used_before);
        failures++;
    }
    return failures;
}

/* 把页框池彻底耗尽，验证按需分页在 OOM 时干净失败：
 * 预留的页不变、页框数不变、返回 0；然后按窗口里存的链把页框全部还回去。 */
static int check_oom(void)
{
    const uint32_t kernel_directory = paging_kernel_directory();
    const uint32_t used_before = frame_used();
    const uint32_t address = 0x40000000u;
    uint32_t directory = 0;
    int failures = 0;
    uint32_t head = 0;

    if (paging_create_user_space(TEST_IMAGE_BYTES, &directory) != 0) {
        kprintf("  FAIL cannot create a space for OOM test\n");
        return 1;
    }
    paging_activate(directory);
    if (paging_reserve_user(address, PAGE_PROT_READ | PAGE_PROT_WRITE) != 0) {
        kprintf("  FAIL cannot reserve a page for OOM test\n");
        failures++;
        goto done;
    }

    for (;;) {
        uint32_t frame = frame_alloc();
        if (frame == 0) {
            break;
        }
        uint32_t *page = (uint32_t *)paging_window_map(0, frame);
        page[0] = head;
        paging_window_unmap(0);
        head = frame;
    }
    uint32_t exhausted = frame_used();
    if (paging_fault_in(address) || paging_lookup(address, NULL) ||
        frame_used() != exhausted) {
        kprintf("  FAIL oom fault\n");
        failures++;
    }
    while (head != 0) {
        uint32_t *page = (uint32_t *)paging_window_map(0, head);
        uint32_t next = page[0];
        paging_window_unmap(0);
        frame_free(head);
        head = next;
    }

done:
    paging_activate(kernel_directory);
    paging_destroy_user_space(directory);
    if (frame_used() != used_before) {
        kprintf("  FAIL oom leak %u/%u\n",
                frame_used(), used_before);
        failures++;
    }
    return failures;
}

/* ------------------------------------------------------------ 入口 */

int paging_selftest(void)
{
    const int total = 3 + PROBE_COUNT + SPACE_PROBE_COUNT + RANGE_COUNT + 1
                    + 7 + 18 + 6 + 4;
    int failures = 0;

    failures += check_state();
    failures += check_kernel_probes();
    failures += check_high_memory();
    failures += check_user_space();
    failures += check_vma();
    failures += check_cow();
    failures += check_protect();
    failures += check_oom();

    kprintf("paging checks: %d passed, %d failed\n", total - failures, failures);
    return failures;
}
