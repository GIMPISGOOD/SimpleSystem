/* loader.c — 把用户程序读进共享的镜像窗口
 *
 * 这里只做两件事：检查内存是否可用（E820 + 页表），以及把文件读进 PROGRAM_BASE。
 * 进程创建、ring 3 入口与调度都在 kernel/proc.c；没有重定位、没有段解析、
 * 没有参数传递——那些属于 M5（ELF32）的工作。
 */
#include "loader.h"
#include "boot_info.h"
#include "fat16.h"
#include "paging.h"
#include "program.h"
#include "types.h"

/* [base, base + length) 是否完整落在同一条 E820 可用内存里 */
static int range_is_usable(uint32_t base, uint32_t length)
{
    const boot_info_t  *info    = boot_info();
    const e820_entry_t *entries = boot_info_e820();
    uint64_t end = (uint64_t)base + length;

    for (uint32_t i = 0; i < info->e820_count; i++) {
        if (entries[i].type != 1) {
            continue;
        }
        if ((uint64_t)base >= entries[i].base &&
            end <= entries[i].base + entries[i].length) {
            return 1;
        }
    }
    return 0;
}

int program_init(void)
{
    if (boot_info()->magic != BOOT_INFO_MAGIC) {
        return -1;
    }

    /* 两道检查要一起过，它们回答的不是同一个问题：
     *   E820     ——那块物理内存是真的可用 RAM 吗（不是空洞、不是保留区）；
     *   页表     ——它是不是以"ring 3 可写"的身份映射着的。
     * 少了后者，程序会在一堆不存在的页上跑；少了前者，映射着一块不存在的内存。 */
    if (!range_is_usable(PROGRAM_BASE, PROGRAM_MAX_BYTES)) {
        return -1;
    }
    if (!range_is_usable(PROGRAM_STACK_BASE, PROGRAM_STACK_BYTES)) {
        return -1;
    }
    if (!paging_user_range_ok(PROGRAM_BASE, PROGRAM_MAX_BYTES, 1)) {
        return -1;
    }
    if (!paging_user_range_ok(PROGRAM_STACK_BASE, PROGRAM_STACK_BYTES, 1)) {
        return -1;
    }
    return 0;
}

int program_load(const char *path)
{
    fs_entry_t entry;
    int result;

    result = fs_stat(path, &entry);
    if (result != FS_OK) {
        return result;
    }
    if ((entry.attr & FS_ATTR_DIR) != 0) {
        return FS_ERR_IS_DIR;
    }
    if (entry.size == 0 || entry.size > PROGRAM_MAX_BYTES) {
        return FS_ERR_BAD_NAME;
    }

    /* 直接读进目标地址：不需要额外缓冲，也不会有二次拷贝 */
    result = fs_read(path, (void *)(uintptr_t)PROGRAM_BASE, PROGRAM_MAX_BYTES);
    if (result < 0) {
        return result;
    }
    if ((uint32_t)result != entry.size) {
        return FS_ERR_IO;                     /* 文件在读的过程中变短了 */
    }

    return 0;
}
