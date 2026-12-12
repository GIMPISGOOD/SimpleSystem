/* loader.h — 程序加载器 */
#ifndef KERNEL_LOADER_H
#define KERNEL_LOADER_H

#include "types.h"

/* 把 path 指向的文件加载到 PROGRAM_BASE 并执行。
 *
 * 返回值：FS_OK 表示"加载并执行完成"，此时 *status 是程序的返回码；
 *         其余为文件系统错误码（见 fat16.h）。
 *
 * 注意：M0 的程序运行在 ring 0，可以读写任意内存。运行时如果崩溃或死循环，
 * 内核会一起陪葬——这是本阶段的已知限制，M1 引入用户态后才会改变。
 */
int program_run(const char *path, int *status);

#endif /* KERNEL_LOADER_H */
