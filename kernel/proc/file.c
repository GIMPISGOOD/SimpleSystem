/* file.c — 文件对象分配与引用计数（阶段 28a）
 *
 * 对象常驻低池页框：内核恒等映射直接访问，不需要窗口映射。页框的引用
 * 计数表在 frame.c 里，dup/close 直接调用 frame_get/frame_free 即可。
 * 对象必须页对齐，前面不能放别的数据结构（file_put 用对象地址作为页框
 * 地址归还）。
 */
#include "file.h"
#include "frame.h"
#include "string.h"

file_obj_t *file_create(void)
{
    uint32_t frame = frame_alloc_low();

    if (frame == 0) {
        return NULL;
    }
    file_obj_t *file = (file_obj_t *)(uintptr_t)frame;

    memset(file, 0, sizeof(*file));
    file->offset = 0;
    return file;
}

void file_get(file_obj_t *file)
{
    if (file != NULL) {
        frame_get((uint32_t)(uintptr_t)file);
    }
}

void file_put(file_obj_t *file)
{
    if (file != NULL) {
        frame_free((uint32_t)(uintptr_t)file);
    }
}
