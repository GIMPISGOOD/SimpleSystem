/* syscall.h — 用户程序与内核之间的系统调用 ABI（int 0x80）
 *
 * 调用约定（和 Linux i386 一个路子：参数全走寄存器，不用压栈）：
 *     eax = 调用号
 *     ebx = 参数 1，ecx = 参数 2，edx = 参数 3
 *     返回值放在 eax
 *
 * 用户侧的全部“汇编”就是一条 int 0x80，没有任何库：
 *     mov eax, SYS_WRITE
 *     mov ebx, buffer
 *     mov ecx, length
 *     int 0x80
 *
 * 返回值约定：>= 0 表示成功（SYS_WRITE 返回写入的字节数），< 0 是错误码。
 * 内核永远不会把原始指针直接解引用：它先检查缓冲区是否落在程序自己的地址
 * 范围里（镜像窗口或用户栈），越界就返回 SYS_ERR_FAULT。
 */
#ifndef KERNEL_SYSCALL_H
#define KERNEL_SYSCALL_H

#include "types.h"

/* ---- 调用号 ---- */
#define SYS_EXIT   1       /* exit(status)：结束程序，status 成为 run 命令看到的退出码 */
#define SYS_WRITE  2       /* write(buffer, length)：输出 length 个字节，不认 '\0' */

/* ---- 错误码 ---- */
#define SYS_ERR_INVALID  (-1)   /* 不认识的调用号 */
#define SYS_ERR_FAULT    (-2)   /* 缓冲区不在程序自己的地址范围里 */

/* ---- 内核侧：安装 int 0x80 的门与处理函数 ---- */
void syscall_init(void);

/* ---- 用户侧：程序直接调用这两个包装，编译器会内联成一条 int 0x80 ---- */
static inline int sys_write(const char *buffer, uint32_t length)
{
    int result;

    __asm__ __volatile__("int $0x80"
                         : "=a"(result)
                         : "a"(SYS_WRITE), "b"(buffer), "c"(length)
                         : "memory");
    return result;
}

static inline void sys_exit(int status)
{
    __asm__ __volatile__("int $0x80"
                         :
                         : "a"(SYS_EXIT), "b"(status)
                         : "memory");

    /* 正常情况不会走到这里：user_exit() 已经把栈恢复到内核里去了。
     * 万一真的返回（比如内核改坏了），原地停住，别让 CPU 跑飞。 */
    for (;;) {
    }
}

#endif /* KERNEL_SYSCALL_H */
