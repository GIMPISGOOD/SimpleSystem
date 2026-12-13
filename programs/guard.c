/* guard.c — 把 esp 挪到用户栈下面那一页（0x7EF000，故意不映射）
 *
 * 真实的栈溢出是一帧一帧压下去的，结果一样：碰到 0x7F0000 以下的第一个未映射
 * 页就 #PF。这里一步跨过去，好处是 CR2 是个固定的、可以断言的数字。
 */
#include "userlib.h"

int main(void)
{
    printf("about to set esp below the user stack...\n");

    /* PROGRAM_STACK_BASE - 4096 = 0x7EF000 */
    __asm__ __volatile__("movl %0, %%esp\n\t"
                         "movl $1, (%%esp)\n\t"
                         : : "i"(0x007EF000u) : "memory");

    printf("BUG: the stack guard let a write through\n");
    return 0;
}
