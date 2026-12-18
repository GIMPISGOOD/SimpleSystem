/* guard.c — 把 esp 挪到用户栈下面那一页（0x7FFEF000，故意不映射）
 *
 * 真实的栈溢出是一帧一帧压下去的，结果一样：碰到栈 guard 页就 #PF。这里一步
 * 跨过去，好处是 CR2 是个固定的、可以断言的数字。
 */
#include "program.h"
#include "userlib.h"

int main(void)
{
    printf("about to set esp below the user stack...\n");

    /* 阶段 27：用户栈搬到 0x7FFF0000--0x80000000，guard = 0x7FFEF000 */
    __asm__ __volatile__("movl %0, %%esp\n\t"
                         "movl $1, (%%esp)\n\t"
                         : : "i"(PROGRAM_STACK_GUARD) : "memory");

    printf("BUG: the stack guard let a write through\n");
    return 0;
}
