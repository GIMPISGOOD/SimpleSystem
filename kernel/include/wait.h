/* wait.h — 通用等待队列（阶段 28）
 *
 * 一个等待队列就是 16 位 pid 掩码：进程阻塞时把自己的位挂上去，唤醒方
 * 把位清掉并把进程标成 READY。进程同时只等一个队列，PCB 里记着队列指针
 * 和剩余超时节拍，所以超时由 proc_tick 统一处理，不需要每个调用点自己轮询。
 *
 * 调用者必须先在关中断（或系统调用上下文 IF=0）里检查条件，再调
 * waitq_sleep()；检查与挂起之间不能有唤醒机会，否则会丢失唤醒。
 * 返回 1 = 被唤醒，0 = 超时。timeout_ticks == 0 表示无限等。
 */
#ifndef KERNEL_WAIT_H
#define KERNEL_WAIT_H

#include "types.h"

typedef struct {
    uint32_t mask;                       /* 等待者的 pid 位图（PROC_MAX <= 32） */
} waitq_t;

static inline void waitq_init(waitq_t *q)
{
    q->mask = 0;
}

void waitq_wake_all(waitq_t *q);
void waitq_wake_one(waitq_t *q);
int  waitq_sleep(waitq_t *q, uint32_t timeout_ticks);

#endif /* KERNEL_WAIT_H */
