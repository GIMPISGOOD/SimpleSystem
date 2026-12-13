/* frame.c — 物理页框分配器：位图 + E820 限界
 *
 * 只有 768 个页框（3 MiB），所以位图很小，分配就是"找第一个 0 位"。没有空闲
 * 链表、没有伙伴系统——这个规模用不上，而且位图让"用了多少"可以精确回答。
 */
#include "frame.h"
#include "boot_info.h"
#include "string.h"
#include "types.h"

/* 768 个页框 / 32 位 = 24 个 dword */
#define FRAME_COUNT_MAX ((FRAME_LIMIT_MAX - FRAME_BASE) / FRAME_BYTES)

/* 把地址向下取整到页框边界 */
#define FRAME_ALIGN_DOWN(address) ((address) & ~(FRAME_BYTES - 1u))

static uint32_t bitmap[FRAME_COUNT_MAX / 32];
static uint32_t limit = FRAME_BASE;      /* 可分配区间上界（对齐到 4 KiB） */
static uint32_t total;
static uint32_t used;

static int bit_test(uint32_t index)
{
    return (bitmap[index / 32] >> (index % 32)) & 1u;
}

static void bit_set(uint32_t index, int value)
{
    if (value) {
        bitmap[index / 32] |= (1u << (index % 32));
    } else {
        bitmap[index / 32] &= ~(1u << (index % 32));
    }
}

int frame_init(void)
{
    const boot_info_t  *info    = boot_info();
    const e820_entry_t *entries = boot_info_e820();

    memset(bitmap, 0, sizeof(bitmap));
    limit = FRAME_BASE;
    total = 0;
    used = 0;

    /* 找到覆盖 1 MiB 的那条可用内存，把上界截到它的末尾与 4 MiB 的较小者。
     * 不假设"1 MiB 以上都是 RAM"：真机上 1--4 MiB 里常有保留区。 */
    if (info->magic == BOOT_INFO_MAGIC) {
        for (uint32_t i = 0; i < info->e820_count; i++) {
            uint64_t base = entries[i].base;
            uint64_t end  = base + entries[i].length;

            if (entries[i].type != 1 || end <= FRAME_BASE) {
                continue;
            }
            if (base > FRAME_BASE) {
                continue;                  /* 中间有空洞，不从更后面开始 */
            }
            if (end > FRAME_LIMIT_MAX) {
                end = FRAME_LIMIT_MAX;
            }
            limit = FRAME_ALIGN_DOWN((uint32_t)end);
            break;
        }
    }

    if (limit <= FRAME_BASE) {
        return -1;
    }
    total = (limit - FRAME_BASE) / FRAME_BYTES;
    return (total >= 256u) ? 0 : -1;
}

uint32_t frame_alloc(void)
{
    for (uint32_t index = 0; index < total; index++) {
        if (!bit_test(index)) {
            bit_set(index, 1);
            used++;
            return FRAME_BASE + index * FRAME_BYTES;
        }
    }
    return 0;
}

void frame_free(uint32_t address)
{
    if (address < FRAME_BASE || address >= limit) {
        return;
    }
    uint32_t index = (address - FRAME_BASE) / FRAME_BYTES;
    if (index >= total || !bit_test(index)) {
        return;                            /* 越界或重复释放：忽略 */
    }
    bit_set(index, 0);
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
