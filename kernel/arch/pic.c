/* pic.c — 8259A 初始化与屏蔽控制 */
#include "pic.h"
#include "io.h"

#define PIC1_CMD   0x20
#define PIC1_DATA  0x21
#define PIC2_CMD   0xA0
#define PIC2_DATA  0xA1

#define ICW1_INIT  0x10
#define ICW1_ICW4  0x01
#define ICW4_8086  0x01

void pic_init(void)
{
    /* 保存原掩码（可选，这里直接全部屏蔽，后面按需开 IRQ1） */
    outb(PIC1_CMD, ICW1_INIT | ICW1_ICW4);
    io_wait();
    outb(PIC2_CMD, ICW1_INIT | ICW1_ICW4);
    io_wait();

    /* 重映射：IRQ0~7 -> 0x20~0x27，IRQ8~15 -> 0x28~0x2F
     * 这样就不会和 CPU 自己的异常向量 0x00~0x1F 撞车。 */
    outb(PIC1_DATA, PIC_IRQ_BASE);
    io_wait();
    outb(PIC2_DATA, PIC_IRQ_BASE + 8);
    io_wait();

    /* 主片 IRQ2 上挂着从片 */
    outb(PIC1_DATA, 0x04);
    io_wait();
    outb(PIC2_DATA, 0x02);
    io_wait();

    outb(PIC1_DATA, ICW4_8086);
    io_wait();
    outb(PIC2_DATA, ICW4_8086);
    io_wait();

    /* 默认全部屏蔽，由各驱动显式打开自己需要的 IRQ */
    outb(PIC1_DATA, 0xFF);
    outb(PIC2_DATA, 0xFF);
}

void pic_irq_ack(uint8_t irq)
{
    if (irq >= 8) {
        outb(PIC2_CMD, 0x20);
    }
    outb(PIC1_CMD, 0x20);
}

void pic_irq_mask(uint8_t irq)
{
    uint16_t port = (irq < 8) ? PIC1_DATA : PIC2_DATA;
    uint8_t  bit  = (uint8_t)(irq & 7);
    outb(port, (uint8_t)(inb(port) | (1u << bit)));
}

void pic_irq_unmask(uint8_t irq)
{
    uint16_t port = (irq < 8) ? PIC1_DATA : PIC2_DATA;
    uint8_t  bit  = (uint8_t)(irq & 7);
    outb(port, (uint8_t)(inb(port) & ~(1u << bit)));
}
