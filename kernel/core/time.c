/* time.c — PIT 通道 0 的节拍
 *
 * 8253/8254 的三个通道里，通道 0 的出口直接连到 8259A 的 IRQ0，也是系统固件
 * "预期"用来做计时的那一路。把输入时钟 1.193182 MHz 除以 11932 就得到 100 Hz
 * ——除数必须落在 1..65536 之间，65536 要写成 0。
 *
 * 这里只维护节拍计数，然后把每一拍交给进程层（proc_tick）。M3 时这里还装着
 * "时间片到点终止程序"的策略，M4 加进程表之后策略搬到了 proc.c：时间层不该
 * 替调度做决定。
 */
#include "time.h"
#include "io.h"
#include "pic.h"
#include "display.h"
#include "proc.h"
#include "idt.h"
#include "types.h"

/* ---- PIT 端口 ---- */
#define PIT_CHANNEL0  0x40
#define PIT_COMMAND   0x43

/* 命令字：通道 0 | 先低后高（3）| 模式 2 速率发生器（2）| 二进制（0） */
#define PIT_CMD_CHANNEL0_RATE2  0x34

/* 计数器锁存命令：通道 0，不重新编程，先把当前计数值锁进内部寄存器 */
#define PIT_CMD_LATCH_CHANNEL0  0x00

#define PIT_DIVISOR ((uint16_t)((TIME_PIT_BASE + TIME_HZ / 2u) / TIME_HZ))

/* 只在 IRQ0 里写、在主循环里读。32 位对齐的读写在单核上原子，所以读出来
 * 就是"某一时刻的值"，不需要关中断。 */
static volatile uint32_t tick_count;

static int time_irq(registers_t *regs)
{
    tick_count++;
    display_tick();          /* 像素后端的块状光标靠它闪烁 */
    proc_tick(regs);

    return 0;
}

/* 读回通道 0 当前的计数值（先锁存，免得读到"半个数"）。
 * 这不是为了精度，而是为了确认"两个字节真的写进去了、计数器真的在动"——
 * 与字形上传那里"寄存器还原对了才算成功"是同一个思路。 */
static uint16_t read_counter(void)
{
    outb(PIT_COMMAND, PIT_CMD_LATCH_CHANNEL0);
    uint8_t low  = inb(PIT_CHANNEL0);
    uint8_t high = inb(PIT_CHANNEL0);

    return (uint16_t)((uint16_t)low | ((uint16_t)high << 8));
}

int time_init(void)
{
    outb(PIT_COMMAND, PIT_CMD_CHANNEL0_RATE2);
    outb(PIT_CHANNEL0, (uint8_t)(PIT_DIVISOR & 0xFFu));
    outb(PIT_CHANNEL0, (uint8_t)((PIT_DIVISOR >> 8) & 0xFFu));

    uint16_t counter = read_counter();

    interrupt_register((uint8_t)(PIC_IRQ_BASE + 0), time_irq);
    pic_irq_unmask(0);

    /* 计数值只可能落在 1..PIT_DIVISOR（模式 2 从除数往下数到 1 再重装）。
     * 0 或"比除数还大"说明通道没在按我们的命令走（PIT 坏了，或者写成了别的
     * 通道/模式），这时候宁可让自检行变红，也不要假装定时器可用。 */
    if (counter == 0 || counter > PIT_DIVISOR) {
        return -1;
    }
    return 0;
}

uint32_t time_ticks(void)
{
    return tick_count;
}
