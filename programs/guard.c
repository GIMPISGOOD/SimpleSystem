/* guard.c — 验证用户栈下面的 guard 页
 *
 * 用户栈是 0x7F0000--0x800000，栈顶 0x800000 向下生长；紧挨着它下面的那一页
 * （0x7EF000）故意不映射。真实的栈溢出是一帧一帧压下去的，但结果一样：
 * 碰到 0x7F0000 以下的第一个未映射页就 #PF。
 *
 * 这里直接把 esp 挪到 0x7EF000 再写一个字节——一步跨过去，好处是 CR2 是个
 * 固定的、可以断言的数字，而不是"要看编译器把栈帧摆在哪"。
 *
 * 期望输出（错误码 bit0=0 表示页不存在，与 fault.c 的"保护违规"不同）：
 *   about to set esp below the user stack...
 *   [user] page fault: CR2=0x007ef000 (page not present, write, user) eip=0x...
 *   [user] program terminated: Page Fault (#14) at eip=0x...
 *   program exited with status -15
 */
#include "program.h"
#include "syscall.h"

static void write_str(const char *text);
static uint32_t text_length(const char *text);

void program_entry(void)
{
    write_str("about to set esp below the user stack...\n");

    /* PROGRAM_STACK_BASE - 4096 = 0x7EF000：栈下面那一页，页表里没有它。
     * 从这一刻起 esp 指向未映射的页，所以下面这句写操作必 #PF。 */
    __asm__ __volatile__("movl %0, %%esp\n\t"
                         "movl $1, (%%esp)\n\t"
                         : : "i"(PROGRAM_STACK_BASE - 4096u) : "memory");

    write_str("BUG: the stack guard let a write through\n");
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
