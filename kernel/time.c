/* time.c — PIT 通道 0 的节拍，以及"时间片用完就终止程序"这条策略
 *
 * 8253/8254 的三个通道里，通道 0 的出口直接连到 8259A 的 IRQ0，也是唯一被
 * 系统固件"预期"用来做计时的那一路。把输入时钟 1.193182 MHz 除以 11932 就得到
 * 100 Hz——注意除数必须落在 1..65536 之间，65536 要写成 0。
 *
 * 这一层只提供两件事：节拍计数，和"到点终止当前用户程序"的判定。
 * 终止的动作（user_exit）在 IRQ 处理函数里做，所以 EOI 必须自己发——
 * 见 time_irq() 里的注释，那是本模块唯一一处容易出静默故障的地方。
 */
#include "time.h"
#include "console.h"
#include "idt.h"
#include "io.h"
#include "pic.h"
#include "program.h"
#include "types.h"
#include "usermode.h"

/* ---- PIT 端口 ---- */
#define PIT_CHANNEL0  0x40
#define PIT_COMMAND   0x43

/* 命令字：通道 0 | 先低后高（3）| 模式 2 速率发生器（2）| 二进制（0） */
#define PIT_CMD_CHANNEL0_RATE2  0x34

/* 计数器锁存命令：通道 0，不重新编程，先把当前计数值锁进内部寄存器 */
#define PIT_CMD_LATCH_CHANNEL0  0x00

#define PIT_DIVISOR ((uint16_t)((TIME_PIT_BASE + TIME_HZ / 2u) / TIME_HZ))

/* 只在 IRQ0 里写、在主循环里读。32 位对齐的读写在单核上是原子的，
 * 所以不需要关中断就能拿到一个"某时刻的值"。 */
static volatile uint32_t tick_count;
static volatile uint32_t slice_deadline;
static volatile uint32_t slice_ticks;
static volatile uint32_t slice_ms;
static volatile int      slice_active;

static void time_irq(registers_t *regs)
{
    tick_count++;

    if (!slice_active) {
        return;
    }
    /* 中断打断的是内核（程序正在 int 0x80 里）：这一次不算数，也不检查。
     * 见 time.h 里"只统计 ring 3 的节拍"的说明。 */
    if ((regs->cs & 3u) != 3u) {
        return;
    }
    if ((int32_t)(tick_count - slice_deadline) < 0) {
        return;                            /* 时间片还没用完（按有符号比较，抗回绕） */
    }

    /* 到点了。必须在 user_exit() 之前自己发 EOI：
     * user_exit() 直接 ret 回 program_run，不会返回到 isr_dispatch() 里那句
     * pic_irq_ack()。不回 EOI 的话 IRQ0 会一直压在"服务中"状态，
     * 计时器从此静止——而且是静默的：键盘（IRQ1）照样能用，只有时间不再前进。 */
    slice_active = 0;
    pic_irq_ack(0);

    console_set_color(VGA_YELLOW, VGA_BLACK);
    kprintf("[user] time slice expired after %u ticks (%u ms), terminating\n",
            slice_ticks, slice_ms);
    console_set_color(VGA_LIGHT_GREY, VGA_BLACK);

    user_exit(PROGRAM_STATUS_TIMEOUT);     /* 不返回：栈回到 program_run 的调用点 */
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

uint32_t time_ms_to_ticks(uint32_t ms)
{
    /* 先除后乘，避免 ms * TIME_HZ 溢出；结果至少 1 个节拍 */
    uint32_t whole = (ms / 1000u) * TIME_HZ;
    uint32_t rest  = (ms % 1000u) * TIME_HZ;

    uint32_t ticks = whole + (rest + 999u) / 1000u;

    return (ticks == 0u) ? 1u : ticks;
}

void time_slice_start(uint32_t ms)
{
    slice_ticks = time_ms_to_ticks(ms);
    slice_ms = ms;
    slice_deadline = tick_count + slice_ticks;
    slice_active = 1;
}

void time_slice_stop(void)
{
    slice_active = 0;
}
