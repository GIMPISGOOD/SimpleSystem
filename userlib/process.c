/* process.c — 进程收尾：exit/abort、atexit、getenv/system 的玩具实现
 *
 * main 返回后 crt0 调 exit()（不再是直接 SYS_EXIT），所以正常路径也会走
 * atexit 处理器并冲刷 stdio。abort() 按标准不走 atexit，直接以 134 退出。
 */
#include "errno.h"
#include "syscall.h"
#include "userlib.h"

#define ATEXIT_MAX 32

static void (*exit_handlers[ATEXIT_MAX])(void);
static int exit_handler_count;
static int exit_running;

/* 登记退出处理器；满了或指针为空返回 -1。成功返回 0。 */
int atexit(void (*handler)(void))
{
    if (handler == NULL || exit_handler_count >= ATEXIT_MAX) {
        return -1;
    }
    exit_handlers[exit_handler_count++] = handler;
    return 0;
}

void exit(int status)
{
    if (!exit_running) {
        exit_running = 1;
        while (exit_handler_count > 0) {
            exit_handler_count--;
            exit_handlers[exit_handler_count]();
        }
        fflush(NULL);
    }
    sys_exit(status);
    for (;;) {
        /* sys_exit 不会返回；真返回了就挂在这里 */
    }
}

void abort(void)
{
    sys_write("abort\n", 6);
    sys_exit(134);
    for (;;) {
    }
}

/* 这个系统没有环境变量表，也没有子 shell：两个函数都只是"存在且可链接"。 */
char *getenv(const char *name)
{
    (void)name;
    return NULL;
}

int system(const char *command)
{
    if (command == NULL) {
        return 0;                            /* 没有命令处理器 */
    }
    errno = ULIB_ERR_INVALID;                /* ENOSYS */
    return -1;
}
