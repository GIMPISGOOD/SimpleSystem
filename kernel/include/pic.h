/* pic.h — 8259A 可编程中断控制器 */
#ifndef KERNEL_PIC_H
#define KERNEL_PIC_H

#include "types.h"

#define PIC_IRQ_BASE 0x20   /* 重映射后 IRQ0~15 对应中断向量 0x20~0x2F */

void pic_init(void);
void pic_irq_ack(uint8_t irq);
void pic_irq_mask(uint8_t irq);
void pic_irq_unmask(uint8_t irq);

#endif /* KERNEL_PIC_H */
