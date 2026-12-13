/* loader.h — 用户程序加载器 */
#ifndef KERNEL_LOADER_H
#define KERNEL_LOADER_H

#include "types.h"

/* 检查 PROGRAM_BASE 的镜像窗口和用户栈是否真的落在 E820 报告的可用内存里。
 * 没有分页，内核没法用页错误兜住“写到了不存在的地址”，只能提前问 BIOS。
 * 返回 0 表示可用；返回 -1 表示启动信息缺失或这两段内存不可用。 */
int program_init(void);

/* 把 path 指向的文件读进 PROGRAM_BASE（共享的 512 KiB 镜像窗口）。
 * 不创建进程、不进 ring 3 —— 那是 kernel/proc.c 的事：
 *   proc_spawn() 先 program_load()，再摆好内核栈等调度器。
 *
 * 返回值：0 = 成功；<0 = 文件系统错误码（见 fat16.h）。
 * 窗口是共享的，所以"同时只能装一个程序"，这个约束由 proc_spawn() 检查。 */
int program_file_size(const char *path, uint32_t *size);

/* 把文件读进**当前地址空间**的 PROGRAM_BASE。调用者负责先 paging_activate()
 * 切到目标进程的地址空间——proc_spawn() 就是这么做的。 */
int program_load(const char *path);

#endif /* KERNEL_LOADER_H */
