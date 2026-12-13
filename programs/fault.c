/* fault.c — 往内核地址写：页表挡住，只杀程序
 *
 * 错误码 bit0=1（页存在但权限不够），所以 #PF 的消息是 "protection violation"。
 * 对照 programs/guard.c：那一个踩的是**不存在**的页（bit0=0）。
 */
#include "userlib.h"

int main(void)
{
    volatile uint8_t *kernel = (volatile uint8_t *)(uintptr_t)0x9000u;

    printf("about to write to 0x9000 from ring 3...\n");

    *kernel = 0x00;

    printf("BUG: ring 3 modified kernel memory\n");
    return 0;
}
