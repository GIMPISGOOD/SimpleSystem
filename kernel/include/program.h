/* program.h — 用户程序的加载布局与 ABI
 *
 * 程序是一个平铺二进制（objcopy -O binary 的产物），由内核读进 PROGRAM_BASE，
 * 然后在 ring 3 从镜像第一个字节开始执行。
 *
 * 程序侧必须满足：
 *   1. 入口符号固定为 program_entry，签名 void program_entry(void)；
 *   2. 它必须是源文件里第一个定义的函数（编译时用 -fno-toplevel-reorder 固定
 *      顺序，构建脚本还会断言它的链接地址正好等于 PROGRAM_BASE）；
 *   3. 它不能 return。用户栈上没有返回地址，ret 只会跳到一个垃圾地址；
 *      结束程序的唯一方式是 sys_exit()（见 syscall.h）。
 *
 * 程序能做的一切都通过 int 0x80：它没有 kprintf、没有 VGA 缓冲、也没有端口
 * 访问权限（TSS 没有 I/O 位图）。M1 仍然没有分页，所以“不能读写内核内存”
 * 这一点只靠约定和系统调用入口的指针检查来维持，真正的隔离是 M2 的事。
 */
#ifndef KERNEL_PROGRAM_H
#define KERNEL_PROGRAM_H

#include "types.h"

#define PROGRAM_BASE        0x400000u          /* 4 MiB：镜像加载地址 */
#define PROGRAM_MAX_BYTES   (512u * 1024u)     /* 镜像含 .bss 的上限 */

/* 用户程序的时间片（M3）。到点由 IRQ0 直接终止程序，退出码是
 * PROGRAM_STATUS_TIMEOUT。异常终止的退出码仍然是 -(向量号 + 1)，
 * 程序自己调用 sys_exit(status) 时就是 status，三者互不冲突。 */
#define PROGRAM_TIMEOUT_MS  1000u
#define PROGRAM_STATUS_TIMEOUT (-100)

/* 用户栈：64 KiB，栈顶在 8 MiB，向下生长。
 * 和镜像分开是有意的——程序把栈写穿时不会踩到自己的代码和数据。 */
#define PROGRAM_STACK_TOP   0x800000u
#define PROGRAM_STACK_BYTES (64u * 1024u)
#define PROGRAM_STACK_BASE  (PROGRAM_STACK_TOP - PROGRAM_STACK_BYTES)

#endif /* KERNEL_PROGRAM_H */
