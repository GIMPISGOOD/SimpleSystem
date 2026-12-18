/* pipe.h — 管道对象（D1a）
 *
 * 只负责"一个 512 字节的环 + 两个引用计数"。不认识进程、不阻塞。
 * 返回值约定见 pipe.c 顶部：读 0 = 暂时没数据、-1 = EOF、-2 = 无效；
 * 写 0 = 满了、-1 = 没有读者。
 */
#ifndef KERNEL_PIPE_H
#define KERNEL_PIPE_H

#include "types.h"

int  pipe_create(void);                  /* 成功返回 0..3，失败 -1 */
void pipe_release_reader(int id);
void pipe_release_writer(int id);
int  pipe_write(int id, const void *data, uint32_t length);
int  pipe_read(int id, void *buffer, uint32_t length);
int  pipe_available(int id);

/* 阶段 28：统一等待队列。读端没数据/写端满时调用，返回 1 = 被唤醒，
 * 0 = 超时；调用者醒来后必须重新读写判断。 */
int  pipe_wait_readable(int id, uint32_t timeout_ticks);
int  pipe_wait_writable(int id, uint32_t timeout_ticks);

/* 初始化 + 自检；返回 0 = 全部断言通过（启动自检会打印这一行） */
int  pipe_init(void);

#endif /* KERNEL_PIPE_H */
