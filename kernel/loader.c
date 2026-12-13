/* loader.c — 把文件读进用户地址空间，然后交给 ring 3 执行
 *
 * 这里刻意只做三件事：检查内存、读文件、切换特权级。
 * 没有重定位、没有段解析、没有参数传递——那些属于 M5（ELF32）的工作。
 */
#include "loader.h"
#include "boot_info.h"
#include "fat16.h"
#include "paging.h"
#include "program.h"
#include "time.h"
#include "types.h"
#include "usermode.h"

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

int program_run(const char *path, int *status)
{
    fs_entry_t entry;
    int result;

    if (status == NULL) {
        return FS_ERR_BAD_NAME;
    }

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

    /* 时间片从进入 ring 3 开始算。死循环程序会被 IRQ0 终止，program_run 拿到的
     * 退出码是 PROGRAM_STATUS_TIMEOUT，和"程序自己退出"走的是同一条返回路径。 */
    time_slice_start(PROGRAM_TIMEOUT_MS);

    /* 进入 ring 3；程序调用 SYS_EXIT 后这个函数才返回，返回值就是退出码 */
    *status = user_enter(PROGRAM_BASE, PROGRAM_STACK_TOP);

    time_slice_stop();

    return FS_OK;
}
