# 定时器与时间片（M3）

> 这一篇讲 PIT 100 Hz 怎样让死循环的用户程序不再挂死整机，以及 M3 的两个取舍：
> 只统计 ring 3 的节拍、到点必须在换栈之前发 EOI。要改 `kernel/time.c` 或排查
> "时间不走/键盘还能用"时读它。

M3 只解决一件事：**死循环的用户程序不再挂死整机**。

![时间片用完，程序被终止](../screenshots/06-cpu-budget.png)

```
system> run spin.exe
spinning forever in ring 3 (no syscalls)...
[user] cpu budget exceeded (100 ticks), terminating pid 1
program exited with status -100 (cpu budget exhausted)
system> _
```

PIT 通道 0 的输入是 1.193182 MHz，除以 11932 得到 100 Hz；它的输出直接接在
8259A 的 IRQ0 上。M3 时的做法是"进入 ring 3 记一个 deadline，到点就 `user_exit`
杀掉"。M4 加了进程表之后，同一个节拍改为：累计这个进程的 CPU 时间、轮转时间片；
前台程序累计到 100 拍（1 秒）就终止（退出码 `-100`），后台程序没有预算。

两个从 M3 留下来的取舍：

**1. 只统计 ring 3 里的节拍。** 中断打断内核时（程序正在 `int 0x80` 里）直接跳过，
所以永远不会在系统调用中途把内核的调用栈剪掉。代价是"一直在做系统调用的程序"
能活得比 1 秒长——但它每次都在主动交还控制权，本来也不会挂死系统。

**2. 到点必须在换栈之前发 EOI。** 计时器处理函数只做标记（`proc_tick`），真正的
切换在 `isr_dispatch()` 的 `pic_irq_ack()` 之后（`proc_resched`）。顺序反了或者
漏了，IRQ0 就一直压在"服务中"状态——而且故障是**静默的**：键盘（IRQ1）照样能用，
只有时间不再前进。M3 时是"在 `user_exit()` 之前自己发一次"，M4 改成"先 EOI 再切"，
效果相同但不需要重复发 EOI。

这一阶段本身**不做**上下文切换：M3 的时间片只会"杀掉"，不会"切到下一个"。
轮转是下一节（M4，见 [06-processes.md](06-processes.md)）的事。

自检仍然走"看得见"的路子：`time_init()` 写完之后会把通道 0 的计数器**读回来**
（先锁存再读两字节），值必须落在 `1..11932`，否则自检行变红——这和字形上传那里
"寄存器还原对了才算成功"是同一个思路。

另外，启动自检的顺序里 timer 排在 `sti` 之前：中断此刻还是关的，所以"挂上 IRQ0"
与"时间开始走"是两件事，前者在初始化里验证，后者由 `run spin.exe` 端到端验证。

---

相关：进程表、轮转与前台 CPU 预算见 [06-processes.md](06-processes.md)；时间片
用例为什么能证明 PIT 真在走，见 [13-testing.md](13-testing.md)。
