/* time.h — PIT 定时器与用户程序的时间片（M3）
 *
 * M3 只做一件事：**让死循环的用户程序不再挂死整机**。做法是 PIT 通道 0 每 10 ms
 * 发一次 IRQ0，进入 ring 3 时记一个 deadline；到点时把程序终止掉，shell 照常活着。
 *
 * 这一阶段**不做**上下文切换：没有保存/恢复现场，也没有"另一个程序接着跑"。
 * 真正的调度要等 M4 的进程表与每进程内核栈——那时 deadline 才会变成"时间片用完
 * 就切到下一个进程"，而不是"直接杀掉"。
 */
#ifndef KERNEL_TIME_H
#define KERNEL_TIME_H

#include "types.h"

/* 节拍频率。PIT 的输入时钟是 1.193182 MHz，100 Hz 对应除数 11932
 * （实际 100.0005 Hz，误差 5 ppm，对玩具系统足够）。 */
#define TIME_HZ        100u
#define TIME_PIT_BASE  1193182u

/* 编程 PIT 通道 0、注册 IRQ0 处理函数并放开屏蔽。
 * 返回 0 = 成功；-1 = 读回的计数器不像话（写进去了但没在递减）。 */
int time_init(void);

/* 开机以来的节拍数（只在中断里写，32 位读是原子的） */
uint32_t time_ticks(void);

/* 毫秒换算成节拍，向上取整（0 ms 也至少 1 个节拍） */
uint32_t time_ms_to_ticks(uint32_t ms);

/* 时间片：从进入 ring 3 起，ms 毫秒后终止这个程序。
 *
 * 只统计**在 ring 3 里跑**的节拍：中断打断内核时（程序正在系统调用里）不检查，
 * 所以永远不会在系统调用中途把内核的调用栈剪掉。对死循环程序来说，两种算法
 * 没有区别；对"一直在做系统调用"的程序，宁可多给它一点时间。 */
void time_slice_start(uint32_t ms);

/* 程序正常结束（或被异常终止）后清掉时间片，避免下一个程序继承旧 deadline */
void time_slice_stop(void);

#endif /* KERNEL_TIME_H */
