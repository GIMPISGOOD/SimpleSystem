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

    /* 只核对物理内存：M4b 之后程序窗口是**每进程**的，pid 0 的地址空间里
     * 0x400000 本来就是空的（这是 paging 自检的第一条断言）。所以"窗口可用"
     * 这件事改成在 proc_spawn() 里验——那里刚建好地址空间，正好有道理问它。 */
    if (!range_is_usable(PROGRAM_BASE, PROGRAM_MAX_BYTES)) {
        return -1;
    }
    if (!range_is_usable(PROGRAM_STACK_BASE, PROGRAM_STACK_BYTES)) {
        return -1;
    }
    return 0;
}

int program_file_size(const char *path, uint32_t *size)
{
    fs_entry_t entry;
    int result = fs_stat(path, &entry);

    if (result != FS_OK) {
        return result;
    }
    if ((entry.attr & FS_ATTR_DIR) != 0) {
        return FS_ERR_IS_DIR;
    }
    if (entry.size == 0 || entry.size > PROGRAM_MAX_BYTES) {
        return FS_ERR_BAD_NAME;
    }
    *size = entry.size;

    return 0;
}

int program_load(const char *path)
{
    uint32_t size = 0;
    int result = program_file_size(path, &size);

    if (result != 0) {
        return result;
    }

    /* 直接读进目标地址：不需要额外缓冲，也不会有二次拷贝。
     * PROGRAM_BASE 此刻由调用者选定的地址空间解释（见 proc_spawn）。 */
    result = fs_read(path, (void *)(uintptr_t)PROGRAM_BASE, size);
    if (result < 0) {
        return result;
    }
    if ((uint32_t)result != size) {
        return FS_ERR_IO;                     /* 文件在读的过程中变短了 */
    }

    return 0;
}
