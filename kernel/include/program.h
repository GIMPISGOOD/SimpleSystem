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

/* 用户程序的退出码约定（proc_run_file / ps 里看到的数字）：
 *   >= 0     程序自己调用 sys_exit(status)
 *   -100     CPU 预算用尽被内核终止（前台 1 秒，见 PROC_FOREGROUND_TICKS）
 *   -101     被 kill 命令终止
 *   -(n+1)   第 n 号异常终止：-14 = #GP，-15 = #PF
 *   其余负数 文件系统错误（加载失败时 run 直接打印，不产生进程） */
#define PROGRAM_STATUS_TIMEOUT (-100)
#define PROGRAM_STATUS_KILLED  (-101)

/* 用户虚拟空间的上界：4 MiB--2 GiB 都是用户区（每进程多张页表）。
 * 程序镜像仍在低端 0x400000；栈挪到用户区顶端，向下生长。
 *
 * 阶段 27 之前栈顶是 0x800000：只靠页目录 1 号项就能覆盖程序和栈，但也把
 * 整个用户可映射范围限制在 4 MiB。现在栈顶是 0x80000000，栈下面留一页
 * guard（0x7FFEF000），mmap 从 guard 下面的空洞向下分配。 */
#define USER_SPACE_TOP      0x80000000u
#define PROGRAM_STACK_TOP   0x80000000u
#define PROGRAM_STACK_BYTES (64u * 1024u)
#define PROGRAM_STACK_BASE  (PROGRAM_STACK_TOP - PROGRAM_STACK_BYTES)
#define PROGRAM_STACK_GUARD (PROGRAM_STACK_BASE - 0x1000u)

#endif /* KERNEL_PROGRAM_H */
