/* fault.c — 验证"用户程序写内核内存只会杀掉自己"
 *
 * 往 0x9000 写一个字节——那是内核镜像的起点。M1 时代这段代码会**成功**：
 * 没有分页，ring 3 和内核共享同一个物理内存，唯一的防线是"程序不去写"。
 * M2 之后这个页的页表项 U/S=0，ring 3 根本看不见它，写下去就是 #PF。
 *
 * 期望输出（错误码 bit0=1 表示页存在但权限不够，bit1=1 表示写，bit2=1 表示
 * 用户态触发）：
 *   about to write to 0x9000 from ring 3...
 *   [user] page fault: CR2=0x00009000 (protection violation, write, user) eip=0x...
 *   [user] program terminated: Page Fault (#14) at eip=0x...
 *   program exited with status -15
 *
 * 对照 programs/guard.c：那一个踩的是**不存在的**页（错误码 bit0=0）。
 */
#include "program.h"
#include "syscall.h"

static void write_str(const char *text);
static uint32_t text_length(const char *text);

void program_entry(void)
{
    volatile uint8_t *kernel = (volatile uint8_t *)(uintptr_t)0x9000u;

    write_str("about to write to 0x9000 from ring 3...\n");

    *kernel = 0x00;

    /* 走得到这里说明页表没有挡住：要么没开分页，要么那一页的 U 位被置上了 */
    write_str("BUG: ring 3 modified kernel memory\n");
    sys_exit(0);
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
