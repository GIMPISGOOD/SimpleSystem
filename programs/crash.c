/* crash.c — ring 3 执行特权指令：只杀程序，不杀内核
 *
 * M5a-2 之后程序写普通的 main()，入口由 userlib/crt0.asm 提供：
 * crt0 调 main，拿到返回值再 sys_exit。
 */
#include "userlib.h"

int main(void)
{
    printf("about to execute 'cli' in ring 3...\n");

    /* IOPL=0，所以 cli 在 ring 3 是不被允许的 */
    __asm__ __volatile__("cli");

    /* 正常永远走不到这里 */
    printf("BUG: privileged instruction was allowed\n");
    return 0;
}
