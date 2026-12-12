/* loader.h — 用户程序加载器 */
#ifndef KERNEL_LOADER_H
#define KERNEL_LOADER_H

#include "types.h"

/* 检查 PROGRAM_BASE 的镜像窗口和用户栈是否真的落在 E820 报告的可用内存里。
 * 没有分页，内核没法用页错误兜住“写到了不存在的地址”，只能提前问 BIOS。
 * 返回 0 表示可用；返回 -1 表示启动信息缺失或这两段内存不可用。 */
int program_init(void);

/* 把 path 指向的文件加载到 PROGRAM_BASE，然后切到 ring 3 执行。
 *
 * 返回值：FS_OK 表示“加载并执行完成”，此时 *status 是程序的退出码；
 *         其余为文件系统错误码（见 fat16.h）。
 *
 * 程序在 ring 3 崩溃（除零、非法指令、越界）不会带走内核：异常处理会把它
 * 终止，*status 变成 -(向量号 + 1)。死循环仍然会卡住整个系统——那要靠
 * M3 的定时器和抢占式调度。 */
int program_run(const char *path, int *status);

#endif /* KERNEL_LOADER_H */
