/* spin.c — 死循环：验证时间片会把程序掐掉，而不是挂死整机
 *
 * M1/M2 里 run 这个程序等于自杀：没有定时器，CPU 在 ring 3 里永远转，内核再也
 * 拿不回控制权（连 Ctrl+C 都没有，因为 shell 根本没在跑）。M3 之后 PIT 每 10 ms
 * 发一次 IRQ0，时间片用完就把程序终止，shell 像什么都没发生一样继续。
 *
 * 这里刻意**不做系统调用**：程序从头到尾待在 ring 3，让时间片统计的是纯用户态
 * 时间。期望输出：
 *   spinning forever in ring 3 (no syscalls)...
 *   [user] time slice expired after 100 ticks (1000 ms), terminating
 *   program exited with status -100 (time slice exhausted)
 */
#include "program.h"
#include "syscall.h"

static void write_str(const char *text);
static uint32_t text_length(const char *text);

void program_entry(void)
{
    volatile uint32_t spins = 0;

    write_str("spinning forever in ring 3 (no syscalls)...\n");

    for (;;) {
        spins++;                 /* volatile：保证这一圈不会被优化没 */
    }
}

static void write_str(const char *text)
{
    sys_write(text, text_length(text));
}

static uint32_t text_length(const char *text)
{
    uint32_t length = 0;

    while (text[length] != '\0') {
        length++;
    }
    return length;
}
