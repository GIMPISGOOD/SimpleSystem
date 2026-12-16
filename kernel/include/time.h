/* time.h — PIT 定时器（M3 引入，M4 之后只负责"节拍"本身）
 *
 * 8253/8254 的通道 0 出口接在 8259A 的 IRQ0 上，把 1.193182 MHz 除以 11932 得到
 * 100 Hz。这个模块只做两件事：编程 PIT、维护开机以来的节拍数。
 *
 * **每一拍要做什么由进程层决定**（见 kernel/proc/proc.c 的 proc_tick）：M3 时是
 * "时间片到点就杀程序"，M4 之后是"累计 CPU、轮转、预算超了才杀"。把策略放在
 * 时间层里会让它替调度做决定，所以这里只往上递一拍。
 */
#ifndef KERNEL_TIME_H
#define KERNEL_TIME_H

#include "types.h"

/* 节拍频率。PIT 输入时钟 1.193182 MHz，100 Hz 对应除数 11932
 * （实际 100.0005 Hz，误差 5 ppm，对玩具系统足够）。 */
#define TIME_HZ        100u
#define TIME_PIT_BASE  1193182u

/* 编程 PIT 通道 0、注册 IRQ0 处理函数并放开屏蔽。
 * 返回 0 = 成功；-1 = 读回的计数器不像话（写进去了但没在递减）。 */
int time_init(void);

/* 开机以来的节拍数（只在中断里写，32 位读是原子的） */
uint32_t time_ticks(void);

#endif /* KERNEL_TIME_H */
