/* setjmp.c — setjmp/longjmp 的机器实现（阶段 26）
 *
 * 为什么不用 __builtin_setjmp：GCC 15 在 Windows x64 上把它当普通内建处理时，
 * 若 setjmp 之后紧跟 longjmp（中间没有别的副作用），会保存错误的恢复地址
 * （实测跳到函数入口造成无限递归 / 栈溢出）。手写保存现场更可控，也让主机
 * 单测测到的是和固件同一套语义。
 *
 * 于是用顶层内联汇编写两个架构：
 *   - i386（目标程序，PE32/COFF，C 符号带下划线 _setjmp/_longjmp）
 *   - x86_64 Windows（主机单测，C 符号无下划线）
 * 内联汇编是 AT&T 语法；顶层 asm 不做 % 操作数替换。
 *
 * 语义遵循 C 标准：setjmp 首次返回 0；longjmp 返回 value，value 为 0 时返回 1。
 * 只保存被调用者保存寄存器（i386: ebx/esi/edi/ebp；Win64 还含 rdi/rsi/r12-r15
 * 和 xmm6-xmm15），调用者保存寄存器本来就是易失的。
 * longjmp 不会恢复信号掩码 / x87 控制字（标准不要求，和现有精简 libc 一致）。
 */
#include "setjmp.h"

#if defined(__x86_64__)

/* Windows x64 ABI：第 1 个参数 rcx，第 2 个参数 edx。 */
__asm__(
    ".text\n"
    ".globl setjmp\n"
    "setjmp:\n"
    "movq %rbx, 0(%rcx)\n"
    "movq %rbp, 8(%rcx)\n"
    "movq %rdi, 16(%rcx)\n"
    "movq %rsi, 24(%rcx)\n"
    "movq %r12, 32(%rcx)\n"
    "movq %r13, 40(%rcx)\n"
    "movq %r14, 48(%rcx)\n"
    "movq %r15, 56(%rcx)\n"
    "leaq 8(%rsp), %rax\n"
    "movq %rax, 64(%rcx)\n"
    "movq (%rsp), %rax\n"
    "movq %rax, 72(%rcx)\n"
    "movdqu %xmm6, 80(%rcx)\n"
    "movdqu %xmm7, 96(%rcx)\n"
    "movdqu %xmm8, 112(%rcx)\n"
    "movdqu %xmm9, 128(%rcx)\n"
    "movdqu %xmm10, 144(%rcx)\n"
    "movdqu %xmm11, 160(%rcx)\n"
    "movdqu %xmm12, 176(%rcx)\n"
    "movdqu %xmm13, 192(%rcx)\n"
    "movdqu %xmm14, 208(%rcx)\n"
    "movdqu %xmm15, 224(%rcx)\n"
    "xorl %eax, %eax\n"
    "ret\n"
    "\n"
    ".globl longjmp\n"
    "longjmp:\n"
    "movl %edx, %eax\n"
    "testl %eax, %eax\n"
    "jnz 1f\n"
    "movl $1, %eax\n"
    "1:\n"
    "movq 0(%rcx), %rbx\n"
    "movq 8(%rcx), %rbp\n"
    "movq 16(%rcx), %rdi\n"
    "movq 24(%rcx), %rsi\n"
    "movq 32(%rcx), %r12\n"
    "movq 40(%rcx), %r13\n"
    "movq 48(%rcx), %r14\n"
    "movq 56(%rcx), %r15\n"
    "movdqu 80(%rcx), %xmm6\n"
    "movdqu 96(%rcx), %xmm7\n"
    "movdqu 112(%rcx), %xmm8\n"
    "movdqu 128(%rcx), %xmm9\n"
    "movdqu 144(%rcx), %xmm10\n"
    "movdqu 160(%rcx), %xmm11\n"
    "movdqu 176(%rcx), %xmm12\n"
    "movdqu 192(%rcx), %xmm13\n"
    "movdqu 208(%rcx), %xmm14\n"
    "movdqu 224(%rcx), %xmm15\n"
    "movq 72(%rcx), %rdx\n"
    "movq 64(%rcx), %rsp\n"
    "jmp *%rdx\n"
);

#else

/* i386 cdecl（PE32/COFF）：[esp] = 返回地址，[esp+4] = 第 1 个参数。 */
__asm__(
    ".text\n"
    ".globl _setjmp\n"
    "_setjmp:\n"
    "movl 4(%esp), %eax\n"
    "movl %ebx, 0(%eax)\n"
    "movl %esi, 4(%eax)\n"
    "movl %edi, 8(%eax)\n"
    "movl %ebp, 12(%eax)\n"
    "leal 4(%esp), %edx\n"
    "movl %edx, 16(%eax)\n"
    "movl (%esp), %edx\n"
    "movl %edx, 20(%eax)\n"
    "xorl %eax, %eax\n"
    "ret\n"
    "\n"
    ".globl _longjmp\n"
    "_longjmp:\n"
    "movl 4(%esp), %ecx\n"
    "movl 8(%esp), %eax\n"
    "movl 0(%ecx), %ebx\n"
    "movl 4(%ecx), %esi\n"
    "movl 8(%ecx), %edi\n"
    "movl 12(%ecx), %ebp\n"
    "movl 16(%ecx), %esp\n"
    "testl %eax, %eax\n"
    "jnz 1f\n"
    "movl $1, %eax\n"
    "1:\n"
    "jmp *20(%ecx)\n"
);

#endif
