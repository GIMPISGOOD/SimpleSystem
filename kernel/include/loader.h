/* loader.h — 用户程序加载器（PE32）
 *
 * 程序是一个 PE32 可执行文件：MinGW 的 `ld` 本来就直接产这个，以前为了得到平铺
 * 二进制又用 objcopy 压扁了一次。现在直接加载 PE，省掉压扁这一步，还白拿三件事：
 * 格式可校验（不是 PE 就拒绝，而不是"跳到文件第一个字节"）、入口显式
 * （AddressOfEntryPoint）、镜像按节区摆放（不再为 4 KiB 对齐补零，文件小一半）。
 *
 * 不支持的：重定位（固定基址加载，.reloc 原样忽略）、导入表（程序不链任何库）、
 * 64 位 / ARM。
 */
#ifndef KERNEL_LOADER_H
#define KERNEL_LOADER_H

#include "types.h"

/* 不是有效的 PE 程序。与文件系统错误码区分开，shell 好给出"not a PE image" */
#define PROG_ERR_FORMAT (-20)

/* 检查 PROGRAM_BASE 的镜像窗口和用户栈是否真的落在 E820 报告的可用内存里。
 * 返回 0 表示可用；-1 表示启动信息缺失或这两段内存不可用。 */
int program_init(void);

/* 只读文件头：校验 PE 结构，返回 SizeOfImage（决定要建多大的地址空间）。
 * 不写任何内存，也不要求当前的 CR3 指向目标进程。 */
int program_probe(const char *path, uint32_t *image_size);

/* 把文件加载到**当前地址空间**的 PROGRAM_BASE（调用者先 paging_activate 切过去），
 * 逐节区拷贝、按 VirtualSize 补零。*entry 得到绝对入口地址。
 * 返回值：0 = 成功；PROG_ERR_FORMAT = 不是有效 PE；其余为文件系统错误码。 */
int program_load(const char *path, uint32_t *entry);

#endif /* KERNEL_LOADER_H */
