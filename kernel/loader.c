/* loader.c — 从文件系统加载平铺二进制并执行
 *
 * 这一步刻意做得尽可能小：
 *   读取整个文件 -> 校验大小 -> 把函数指针指向 PROGRAM_BASE -> 调用。
 * 没有重定位、没有段解析、没有参数传递——那些属于 M1 之后的工作。
 */
#include "loader.h"
#include "console.h"
#include "fat16.h"
#include "program.h"
#include "types.h"

/* 程序能用的那一个输出接口：直接转发到内核控制台 */
static void program_write(const char *text)
{
    if (text != NULL) {
        console_write(text);
    }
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

    program_api_t api;
    api.magic = PROGRAM_API_MAGIC;
    api.write = program_write;

    program_entry_t entry_point = (program_entry_t)(uintptr_t)PROGRAM_BASE;
    *status = entry_point(&api);

    return FS_OK;
}
