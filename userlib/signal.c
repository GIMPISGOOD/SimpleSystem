/* signal.c — 只有用户态的同步 raise()
 *
 * 这个内核没有"向另一个进程投递信号"的原语（没有进程组、没有内核态信号队列），
 * 所以这里只实现同进程同步触发：raise(n) 直接调用 signal(n) 注册的处理器。
 * SIG_DFL 的动作是终止进程（退出码 128+n），SIG_IGN 忽略；自定义处理器返回后会
 * 继续执行 raise() 的下一条语句——不做栈展开、不恢复被中断的计算状态。
 */
#include "userlib.h"
#include "syscall.h"

#define SIGNAL_COUNT 32

static void (*signal_handlers[SIGNAL_COUNT])(int);

static int signal_valid(int number)
{
    return number >= 0 && number < SIGNAL_COUNT;
}

void (*signal(int number, void (*handler)(int)))(int)
{
    void (*previous)(int);

    if (!signal_valid(number)) {
        errno = EINVAL;
        return SIG_ERR;
    }
    previous = signal_handlers[number];
    signal_handlers[number] = handler;
    return previous;
}

int raise(int number)
{
    void (*handler)(int);

    if (!signal_valid(number)) {
        errno = EINVAL;
        return -1;
    }
    handler = signal_handlers[number];
    if (handler == SIG_IGN) {
        return 0;
    }
    if (handler == SIG_DFL || handler == SIG_ERR) {
        /* 默认动作：终止。没有 atexit、不冲刷 stdio（和 abort 一个路子）。 */
        sys_exit(128 + number);
    }
    handler(number);
    return 0;
}
