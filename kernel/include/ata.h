/* ata.h — ATA PIO 驱动（28 位 LBA）
 *
 * 只支持主通道(master)的中断/轮询读取，够用且足够简单。
 */
#ifndef KERNEL_ATA_H
#define KERNEL_ATA_H

#include "types.h"

#define ATA_SECTOR_SIZE 512

typedef struct {
    int      present;
    uint32_t sector_count;
    char     model[41];
} ata_device_t;

/* 探测主通道 master，成功返回 0 */
int ata_init(void);

const ata_device_t *ata_device(void);

/* G1b：等待期间被服务的时钟拍数（0 表示从来没在等待中途碰上过节拍）。
 * 用来证明"轮询时中断是开着的"，info 里打印。 */
uint32_t ata_wait_ticks(void);

/* 从 lba 起读 count 个扇区到 buf（buf 至少 count 字节）。成功返回 0 */
int ata_read(uint32_t lba, uint8_t count, void *buf);

/* 从 buf 写 count 个扇区到 lba 起的位置，返回前会发 FLUSH CACHE。成功返回 0 */
int ata_write(uint32_t lba, uint8_t count, const void *buf);

#endif /* KERNEL_ATA_H */
