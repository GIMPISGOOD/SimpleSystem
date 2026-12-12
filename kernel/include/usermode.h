/* usermode.h — ring 0 与 ring 3 之间的切换
 *
 * 本项目还没有调度器，所以“执行一个用户程序”仍然是一次函数调用：
 * user_enter() 用 iret 掉进 ring 3，程序调用 SYS_EXIT 后 user_exit() 把内核栈
 * 恢复到调用点再 ret，于是调用者看到的就是一个普通的、返回退出码的函数。
 * 这条路径的汇编实现与栈帧说明在 kernel/arch/usermode.asm。
 */
#ifndef KERNEL_USERMODE_H
#define KERNEL_USERMODE_H

#include "types.h"

/* 从 ring 3 的 entry 开始执行，用户栈顶为 stack_top。
 *
 * 只有程序调用 SYS_EXIT（或触发异常被内核终止）时才会返回，
 * 返回值即退出码；异常终止的退出码是 -(向量号 + 1)。 */
int user_enter(uint32_t entry, uint32_t stack_top);

/* 结束当前用户程序并回到 user_enter() 的调用点。不返回。 */
void user_exit(int status) __attribute__((noreturn));

#endif /* KERNEL_USERMODE_H */
