/* frame.c — 物理页框分配器：位图 + E820 多段
 *
 * 阶段 17（M7）之后池子不再只有 3 MiB：E820 里所有 1 MiB 以上的可用内存都进池，
 * 上限 FRAME_LIMIT_MAX（256 MiB，位图小又够用）。QEMU 默认 128 MiB 内存时约有三万
 * 个页框，而不是 768 个。
 *
 * 两张位图：
 *   usable —— 这一段属于可用内存（E820 说的），才能被分配
 *   used   —— 已经分配出去了
 * 分开而不是"1 = 不可用或已用"，是为了让释放能区分"给了谁"和"根本不存在"：
 * 释放一个从未属于池子的地址不能被当成"又空出一个页框"。
 *
 * **页表必须从低池拿**：恒等映射只覆盖 0--4 MiB，页目录/页表的内核访问全靠它，
 * 所以 paging.c 用 frame_alloc_low()（只扫 1--4 MiB）。数据页（镜像、栈、堆）
 * 可以住在任何地方，内核通过 0xF0000000 的窗口读写（见 paging_window_map）。
 */
#include "frame.h"
#include "boot_info.h"
#include "string.h"
#include "types.h"

#define FRAME_COUNT_MAX  ((FRAME_LIMIT_MAX - FRAME_BASE) / FRAME_BYTES)
#define BITMAP_WORDS     (FRAME_COUNT_MAX / 32u)

/* 低池上界：恒等映射只到 4 MiB，页表只能住在这下面 */
#define FRAME_LOW_LIMIT  0x00400000u

/* 引用计数表：65280 个页框各一个 uint8_t = 65280 字节，正好 16 个低池页框。
 * 这些页框由 frame_init() 自己从低池划走（位图里标 used，但不计入对外的
 * `used` 计数——它们不是分配出去的数据页）。 */
#define REF_BYTES_PER_PAGE FRAME_BYTES
#define REF_PAGES          ((FRAME_COUNT_MAX + REF_BYTES_PER_PAGE - 1u) / REF_BYTES_PER_PAGE)

static uint32_t usable_bitmap[BITMAP_WORDS];
static uint32_t used_bitmap[BITMAP_WORDS];
static uint32_t ref_pages[REF_PAGES];
static uint32_t total;
static uint32_t used;
static uint32_t limit = FRAME_BASE;

static int bit_test(const uint32_t *bitmap, uint32_t index)
{
    return (bitmap[index / 32u] >> (index % 32u)) & 1u;
}

static void bit_set(uint32_t *bitmap, uint32_t index, int value)
{
    if (value) {
        bitmap[index / 32u] |= (1u << (index % 32u));
    } else {
        bitmap[index / 32u] &= ~(1u << (index % 32u));
    }
}

/* 引用计数字节。表页框恒等映射在低池里，所以可以直接当指针用。 */
static uint8_t *ref_at(uint32_t index)
{
    return (uint8_t *)(uintptr_t)ref_pages[index / REF_BYTES_PER_PAGE] +
           (index % REF_BYTES_PER_PAGE);
}

static int is_ref_page(uint32_t address)
{
    for (uint32_t i = 0; i < REF_PAGES; i++) {
        if (ref_pages[i] == address) {
            return 1;
        }
    }
    return 0;
}

static int frame_index_of(uint32_t address, uint32_t *index_out)
{
    if ((address & (FRAME_BYTES - 1u)) != 0u) {
        return 0;
    }
    if (address < FRAME_BASE || address >= FRAME_BASE + FRAME_COUNT_MAX * FRAME_BYTES) {
        return 0;
    }
    *index_out = (address - FRAME_BASE) / FRAME_BYTES;
    return 1;
}

/* 从低池拿一页作元数据：标位图（不让 alloc 再发出去），但不计 used。 */
static uint32_t alloc_meta_low(void)
{
    uint32_t count = (FRAME_LOW_LIMIT - FRAME_BASE) / FRAME_BYTES;

    for (uint32_t index = 0; index < count; index++) {
        if (bit_test(usable_bitmap, index) && !bit_test(used_bitmap, index)) {
            bit_set(used_bitmap, index, 1);
            return FRAME_BASE + index * FRAME_BYTES;
        }
    }
    return 0;
}

/* 把一个 [base, end) 区间标成"可用"（两端都按页对齐，且已经夹在池子里） */
static void mark_usable(uint32_t base, uint32_t end)
{
    for (uint32_t address = base; address + FRAME_BYTES <= end; address += FRAME_BYTES) {
        uint32_t index = (address - FRAME_BASE) / FRAME_BYTES;

        if (index >= FRAME_COUNT_MAX) {
            break;
        }
        if (!bit_test(usable_bitmap, index)) {
            bit_set(usable_bitmap, index, 1);
            total++;
        }
    }
}

int frame_init(void)
{
    const boot_info_t  *info    = boot_info();
    const e820_entry_t *entries = boot_info_e820();

    memset(usable_bitmap, 0, sizeof(usable_bitmap));
    memset(used_bitmap, 0, sizeof(used_bitmap));
    memset(ref_pages, 0, sizeof(ref_pages));
    total = 0;
    used = 0;
    limit = FRAME_BASE;

    if (info->magic != BOOT_INFO_MAGIC) {
        return -1;
    }

    /* 遍历所有可用段：真机的内存不是一整块（0xA0000 图形区、PCI 空洞、
     * 保留段都可能插在中间），所以按段收集而不是"从 1 MiB 一路到顶"。 */
    for (uint32_t i = 0; i < info->e820_count; i++) {
        uint64_t base = entries[i].base;
        uint64_t end  = base + entries[i].length;

        if (entries[i].type != 1) {
            continue;
        }
        if (base < FRAME_BASE) {
            base = FRAME_BASE;                 /* 低 1 MiB 留给 BIOS/引导器 */
        }
        if (end > FRAME_LIMIT_MAX) {
            end = FRAME_LIMIT_MAX;
        }
        if (end <= base) {
            continue;
        }
        base = (base + FRAME_BYTES - 1u) & ~(uint64_t)(FRAME_BYTES - 1u);
        end  = end & ~(uint64_t)(FRAME_BYTES - 1u);
        if (end <= base) {
            continue;
        }
        mark_usable((uint32_t)base, (uint32_t)end);
        if ((uint32_t)end > limit) {
            limit = (uint32_t)end;
        }
    }

    if (total < 256u) {
        return -1;                             /* 连 1 MiB 都凑不出来，别继续了 */
    }

    /* 预留引用计数表所需的低池页框。16 页在 1 MiB 的低池里很便宜，且必须
     * 在返回前就位——之后任何 frame_alloc 返回的页框都要写引用计数。 */
    for (uint32_t i = 0; i < REF_PAGES; i++) {
        uint32_t page = alloc_meta_low();
        if (page == 0) {
            return -1;
        }
        ref_pages[i] = page;
        memset((void *)(uintptr_t)page, 0, FRAME_BYTES);
    }
    return 0;
}

static uint32_t alloc_frame_at(uint32_t index)
{
    bit_set(used_bitmap, index, 1);
    used++;
    *ref_at(index) = 1;
    return FRAME_BASE + index * FRAME_BYTES;
}

uint32_t frame_alloc(void)
{
    for (uint32_t index = 0; index < FRAME_COUNT_MAX; index++) {
        if (bit_test(usable_bitmap, index) && !bit_test(used_bitmap, index)) {
            return alloc_frame_at(index);
        }
    }
    return 0;
}

/* 只从 1--4 MiB 里分配。页目录/页表必须走这个：内核靠恒等映射直接读写它们。 */
uint32_t frame_alloc_low(void)
{
    uint32_t count = (FRAME_LOW_LIMIT - FRAME_BASE) / FRAME_BYTES;

    for (uint32_t index = 0; index < count; index++) {
        if (bit_test(usable_bitmap, index) && !bit_test(used_bitmap, index)) {
            return alloc_frame_at(index);
        }
    }
    return 0;
}

int frame_get(uint32_t address)
{
    uint32_t index;

    if (!frame_index_of(address, &index) || is_ref_page(address)) {
        return 0;
    }
    if (!bit_test(usable_bitmap, index) || !bit_test(used_bitmap, index)) {
        return 0;
    }
    uint8_t *ref = ref_at(index);
    if (*ref == 0 || *ref == 255) {
        return 0;
    }
    (*ref)++;
    return 1;
}

uint32_t frame_refcount(uint32_t address)
{
    uint32_t index;

    if (!frame_index_of(address, &index) || is_ref_page(address)) {
        return 0;
    }
    if (!bit_test(usable_bitmap, index) || !bit_test(used_bitmap, index)) {
        return 0;
    }
    return *ref_at(index);
}

void frame_free(uint32_t address)
{
    uint32_t index;

    if (!frame_index_of(address, &index) || is_ref_page(address)) {
        return;
    }
    if (!bit_test(usable_bitmap, index) || !bit_test(used_bitmap, index)) {
        return;                                /* 不是池子里的页，或者重复释放 */
    }
    uint8_t *ref = ref_at(index);
    if (*ref > 1) {
        (*ref)--;
        return;                                /* 还有其他映射在用这一页 */
    }
    *ref = 0;
    bit_set(used_bitmap, index, 0);
    used--;
}

uint32_t frame_total(void)
{
    return total;
}

uint32_t frame_used(void)
{
    return used;
}

uint32_t frame_limit(void)
{
    return limit;
}
