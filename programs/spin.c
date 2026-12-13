/* spin.c — 死循环：验证时间片/CPU 预算会把程序掐掉，而不是挂死整机
 *
 * 刻意不做系统调用，所以统计到的节拍都是纯用户态时间。前台 run 有 1 秒预算，
 * 超了以 -100 终止；后台 spawn 没有预算，靠 kill 收掉。
 */
#include "userlib.h"

int main(void)
{
    volatile uint32_t spins = 0;

    printf("spinning forever in ring 3 (no syscalls)...\n");

    for (;;) {
        spins++;
    }
}
