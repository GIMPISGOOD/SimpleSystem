/* file.h — 引用计数的内核文件对象（阶段 28a）
 *
 * 文件对象放在低池的一整个 4 KiB 页框里（恒等映射，内核可直接当指针），
 * 避免把 path[512] 之类的大字段放进 .bss（阶段 27 之后 .bss 离 guard 只剩
 * 约 7.5 KiB）。fd 表槽位只存对象指针 + fd 标志，dup 会共享同一个对象，
 * 所以读写偏移也是共享的（POSIX 的 open file description 语义）。
 *
 * 对象本身的页框引用计数复用 frame.c 的 frame_get/frame_free：新建时
 * ref=1，dup 加一，close 减一，减到 0 页框回池。
 */
#ifndef KERNEL_FILE_H
#define KERNEL_FILE_H

#include "fat16.h"
#include "types.h"

#define FILE_KIND_FILE 0
#define FILE_KIND_DIR  1

typedef struct {
    int      kind;
    int      readable;
    int      writable;
    int      append;
    uint32_t offset;                     /* 读写偏移（dup 共享） */
    uint32_t size;
    uint32_t flags;                      /* 打开模式/动作位（SYS_O_*） */
    uint32_t dir_index;                  /* 目录已读到的逻辑序号 */
    char     path[FS_PATH_MAX];          /* 解析后的绝对路径 */
} file_obj_t;

/* 分配一个清零的对象（ref=1）；页框不够返回 NULL。 */
file_obj_t *file_create(void);
void file_get(file_obj_t *file);
void file_put(file_obj_t *file);

#endif /* KERNEL_FILE_H */
