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
#define PROG_ERR_FORMAT (-401)

/* 检查 PROGRAM_BASE 的镜像窗口和用户栈是否真的落在 E820 报告的可用内存里。
 * 返回 0 表示可用；-1 表示启动信息缺失或这两段内存不可用。 */
int program_init(void);

/* 解析出来的 PE 信息（都是"校验通过之后才可信"的值） */
typedef struct {
    uint32_t entry;            /* 绝对入口地址 */
    uint32_t image_size;       /* SizeOfImage */
    uint32_t section_table;    /* 节区表在头缓冲里的偏移 */
    uint32_t section_count;
} pe_info_t;

/* **纯函数**：只解析传进来的头缓冲，不碰磁盘、不碰全局状态。
 * 除了读字段，它把加载器依赖的所有结构约束都验一遍（魔数、机器类型、
 * ImageBase、SizeOfImage、入口范围、每个节区的 VA 与文件偏移）。
 * 抽成纯函数是为了能在主机上做单元测试（tools/unit_test.c 会喂它构造的头部，
 * 包括各种畸形组合）——这是加载器最需要被"打"的地方。
 *
 * 返回 0 = 有效；PROG_ERR_FORMAT = 不是能加载的 PE32。 */
int pe_parse(const uint8_t *header, uint32_t header_bytes, uint32_t file_size,
             pe_info_t *out);

/* 只读文件头：校验 PE 结构，返回 SizeOfImage（决定要建多大的地址空间）。
 * 不写任何内存，也不要求当前的 CR3 指向目标进程。 */
int program_probe(const char *path, uint32_t *image_size);

/* 把文件加载到**当前地址空间**的 PROGRAM_BASE（调用者先 paging_activate 切过去），
 * 逐节区拷贝、按 VirtualSize 补零。*entry 得到绝对入口地址。
 * 返回值：0 = 成功；PROG_ERR_FORMAT = 不是有效 PE；其余为文件系统错误码。 */
int program_load(const char *path, uint32_t *entry);

#endif /* KERNEL_LOADER_H */
