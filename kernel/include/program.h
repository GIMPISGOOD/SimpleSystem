/* program.h — M0 阶段的程序 ABI
 *
 * 这是"程序"和内核之间唯一的契约。M0 的定位是"能加载、能执行"，
 * 程序仍然运行在 ring 0、和内核共享同一个地址空间，所以接口只是几个
 * 函数指针；到 M1 引入 int 0x80 系统调用后，这一层会被替换掉。
 *
 * 程序必须满足：
 *   1. 是一个平铺二进制（objcopy -O binary 的产物），第一条指令就是入口；
 *   2. 入口符号名固定为 program_entry，签名如下；它必须是源文件里第一个
 *      定义的函数（编译时用 -fno-toplevel-reorder 固定顺序，构建脚本还会
 *      断言它的链接地址正好等于 PROGRAM_BASE）；
 *   3. 正常 return 表示结束，返回值即退出码。
 */
#ifndef KERNEL_PROGRAM_H
#define KERNEL_PROGRAM_H

#include "types.h"

#define PROGRAM_BASE        0x400000u        /* 4 MiB，位于 E820 的可用内存区 */
#define PROGRAM_MAX_BYTES   (512u * 1024u)
#define PROGRAM_API_MAGIC   0x30524750u      /* 'PRG0' */

typedef struct {
    uint32_t magic;                          /* 必须是 PROGRAM_API_MAGIC */
    void (*write)(const char *text);         /* 输出到控制台，'\0' 结尾 */
} program_api_t;

typedef int (*program_entry_t)(const program_api_t *api);

#endif /* KERNEL_PROGRAM_H */
