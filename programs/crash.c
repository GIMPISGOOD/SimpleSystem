/* crash.c — 验证“用户程序违规不会带走内核”
 *
 * 在 ring 3 执行 cli（关中断）是特权指令，CPU 会抛 #GP(0)。内核的异常处理
 * 发现 cs 的低两位是 3（CPL=3），就只终止这个程序：shell 打印退出码，然后
 * 继续接受命令。这条路径同时覆盖了“CPU 自己压了错误码”的异常栈帧。
 *
 * 期望输出：
 *   about to execute 'cli' in ring 3...
 *   [user] program terminated: General Protection (#13) at eip=0x...
 *   program exited with status -14
 */
#include "program.h"
#include "syscall.h"

static void write_str(const char *text);
static uint32_t text_length(const char *text);

void program_entry(void)
{
    write_str("about to execute 'cli' in ring 3...\n");

    /* IOPL=0，所以 cli 在 ring 3 是不被允许的 */
    __asm__ __volatile__("cli");

    /* 正常永远走不到这里：真走到了说明特权级检查没生效 */
    write_str("BUG: privileged instruction was allowed\n");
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
