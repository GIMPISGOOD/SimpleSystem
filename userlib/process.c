/* process.c — 进程收尾：exit/abort
 *
 * 程序的 main 返回后由 crt0 调 sys_exit，所以正常路径不经过这里；这两个函数是
 * 给"中途放弃"用的（错误分支、断言失败）。abort 的退出码沿用 128+6 的习惯，
 * 这样在 shell 的 "program exited with status ..." 里能一眼认出来。
 */
#include "syscall.h"
#include "userlib.h"

void exit(int status)
{
    sys_exit(status);
    for (;;) {
        /* sys_exit 不会返回；真返回了就挂在这里 */
    }
}

void abort(void)
{
    sys_write("abort\n", 6);
    exit(134);
}
