/* setjmp.h — 非局部跳转（阶段 26）
 *
 * jmp_buf 是调用者保存现场的不透明数组；内部布局必须和 setjmp.c 的汇编一致：
 *   i386 / PE32 : 6 个 32 位字（ebx esi edi ebp esp eip）
 *   x86_64      : 30 个 64 位字（主机单测用：GPR + rsp/eip + xmm6..15）
 * 目标程序只编译 i386，x86_64 分支只会在主机侧单元测试里被链接。
 */
#ifndef USERLIB_SETJMP_H
#define USERLIB_SETJMP_H

#if defined(__x86_64__)
typedef unsigned long long jmp_buf[30];
#else
typedef unsigned int jmp_buf[6];
#endif

#if defined(__GNUC__)
int setjmp(jmp_buf env) __attribute__((returns_twice));
void longjmp(jmp_buf env, int value) __attribute__((noreturn));
#else
int setjmp(jmp_buf env);
void longjmp(jmp_buf env, int value);
#endif

#endif /* USERLIB_SETJMP_H */
