/* ata.c — ATA PIO 驱动（28 位 LBA）
 *
 * 只轮询不中断：读扇区是同步的，调用方拿到数据后继续跑，逻辑最简单。
 * 探测顺序：主通道 master (0xA0) -> 主通道 slave (0xB0)。
 * 虚拟机里数据盘不一定接在 master 上，两个都试一下能省掉一类"设备没找到"。
 */
#include "ata.h"
#include "io.h"
#include "proc.h"
#include "time.h"
#include "string.h"

#define ATA_IO_BASE    0x1F0
#define ATA_CTRL_BASE  0x3F6

#define ATA_REG_DATA      0
#define ATA_REG_ERROR     1
#define ATA_REG_SECCOUNT  2
#define ATA_REG_LBA_LOW   3
#define ATA_REG_LBA_MID   4
#define ATA_REG_LBA_HIGH  5
#define ATA_REG_DRIVE     6
#define ATA_REG_STATUS    7
#define ATA_REG_COMMAND   7

#define ATA_SR_BSY   0x80
#define ATA_SR_DRDY  0x40
#define ATA_SR_DF    0x20
#define ATA_SR_DRQ   0x08
#define ATA_SR_ERR   0x01

#define ATA_CMD_READ_PIO  0x20
#define ATA_CMD_WRITE_PIO 0x30
#define ATA_CMD_FLUSH     0xE7
#define ATA_CMD_IDENTIFY  0xEC

#define ATA_DRIVE_MASTER 0xA0
#define ATA_DRIVE_SLAVE  0xB0

#define ATA_POLL_LIMIT   2000000u

/* 等待期间被服务的时钟拍数（G1b 的观测点，info 里打印）。
 * 它不为 0 就说明轮询时中断确实是开着的——用户敲键盘不会因为一次读盘丢掉。 */
static uint32_t wait_ticks;

static ata_device_t primary_device;
static uint8_t      primary_select = ATA_DRIVE_MASTER;

static uint8_t ata_status(void)
{
    return inb(ATA_IO_BASE + ATA_REG_STATUS);
}

/* 轮询等待。等待期间把中断打开：时钟照走、键盘照收——轮询本身只占 CPU，
 * 没必要让整台机器陪着一起停。返回前恢复调用者原本的 IF。
 *
 * 前提：调用者已经在 proc_critical_enter() 里，调度器不会在这期间切进程
 * （切走再回来，设备的 BSY/DRQ 早就对不上了）。 */
static int ata_poll(int wait_drq)
{
    uint32_t flags = cpu_flags();
    uint32_t before = time_ticks();
    int result = -1;

    cpu_sti();
    for (uint32_t spin = 0; spin < ATA_POLL_LIMIT; spin++) {
        uint8_t status = ata_status();
        if (wait_drq) {
            if (status & ATA_SR_ERR) {
                result = -2;
                break;
            }
            if ((status & ATA_SR_BSY) == 0 && (status & ATA_SR_DRQ)) {
                result = 0;
                break;
            }
        } else if ((status & ATA_SR_BSY) == 0) {
            result = 0;
            break;
        }
    }
    wait_ticks += time_ticks() - before;
    cpu_restore_flags(flags);
    return result;
}

static int ata_wait_ready(void)
{
    return ata_poll(0);
}

static int ata_wait_drq(void)
{
    return ata_poll(1);
}

uint32_t ata_wait_ticks(void)
{
    return wait_ticks;
}

/* 对指定位置（master/slave）做 IDENTIFY，成功返回 0 */
static int ata_try_identify(uint8_t select, ata_device_t *out)
{
    uint16_t identify[256];

    memset(out, 0, sizeof(*out));

    outb(ATA_IO_BASE + ATA_REG_DRIVE, select);
    for (int i = 0; i < 4; i++) {
        UNUSED(ata_status());                     /* 400ns 建立延迟 */
    }
    outb(ATA_IO_BASE + ATA_REG_SECCOUNT, 0);
    outb(ATA_IO_BASE + ATA_REG_LBA_LOW, 0);
    outb(ATA_IO_BASE + ATA_REG_LBA_MID, 0);
    outb(ATA_IO_BASE + ATA_REG_LBA_HIGH, 0);
    outb(ATA_IO_BASE + ATA_REG_COMMAND, ATA_CMD_IDENTIFY);

    if (ata_status() == 0) {
        return -1;                                /* 该位置没有设备 */
    }
    if (ata_wait_ready() != 0) {
        return -1;
    }
    /* LBA_MID/LBA_HIGH 非 0 说明是 ATAPI (光驱)，本驱动只处理 ATA 硬盘 */
    if (inb(ATA_IO_BASE + ATA_REG_LBA_MID) != 0 || inb(ATA_IO_BASE + ATA_REG_LBA_HIGH) != 0) {
        return -1;
    }
    if (ata_wait_drq() != 0) {
        return -1;
    }

    for (uint32_t i = 0; i < 256; i++) {
        identify[i] = inw(ATA_IO_BASE + ATA_REG_DATA);
    }

    out->sector_count = (uint32_t)identify[60] | ((uint32_t)identify[61] << 16);

    /* 型号是 40 字节、按字存储且高低字节颠倒 */
    for (int i = 0; i < 20; i++) {
        out->model[i * 2]     = (char)(identify[27 + i] >> 8);
        out->model[i * 2 + 1] = (char)(identify[27 + i] & 0xFF);
    }
    out->model[40] = '\0';
    for (int i = 39; i >= 0 && out->model[i] == ' '; i--) {
        out->model[i] = '\0';                     /* IDENTIFY 用空格填充 */
    }

    out->present = 1;
    return 0;
}

int ata_init(void)
{
    memset(&primary_device, 0, sizeof(primary_device));

    if (ata_try_identify(ATA_DRIVE_MASTER, &primary_device) == 0) {
        primary_select = ATA_DRIVE_MASTER;
        return 0;
    }
    if (ata_try_identify(ATA_DRIVE_SLAVE, &primary_device) == 0) {
        primary_select = ATA_DRIVE_SLAVE;
        return 0;
    }
    return -1;
}

const ata_device_t *ata_device(void)
{
    return &primary_device;
}

int ata_read(uint32_t lba, uint8_t count, void *buffer)
{
    uint16_t *out = (uint16_t *)buffer;
    int status;

    if (!primary_device.present || count == 0) {
        return -1;
    }
    proc_critical_enter();

    /* 0x40 = LBA 寻址使能位，漏掉它就会退回 CHS 模式，读出来的扇区全是错的。
     * master: 0xA0 | 0x40 = 0xE0；slave: 0xB0 | 0x40 = 0xF0 */
    outb(ATA_IO_BASE + ATA_REG_DRIVE, (uint8_t)(primary_select | 0x40 | ((lba >> 24) & 0x0F)));
    for (int i = 0; i < 4; i++) {
        UNUSED(ata_status());
    }

    outb(ATA_IO_BASE + ATA_REG_SECCOUNT, count);
    outb(ATA_IO_BASE + ATA_REG_LBA_LOW,  (uint8_t)(lba & 0xFF));
    outb(ATA_IO_BASE + ATA_REG_LBA_MID,  (uint8_t)((lba >> 8) & 0xFF));
    outb(ATA_IO_BASE + ATA_REG_LBA_HIGH, (uint8_t)((lba >> 16) & 0xFF));
    outb(ATA_IO_BASE + ATA_REG_COMMAND, ATA_CMD_READ_PIO);

    for (uint32_t sector = 0; sector < count; sector++) {
        if (ata_wait_drq() != 0) {
            proc_critical_leave();
            return -2;
        }
        for (uint32_t i = 0; i < ATA_SECTOR_SIZE / 2; i++) {
            out[sector * (ATA_SECTOR_SIZE / 2) + i] = inw(ATA_IO_BASE + ATA_REG_DATA);
        }
    }
    proc_critical_leave();
    status = 0;
    return status;
}

int ata_write(uint32_t lba, uint8_t count, const void *buffer)
{
    const uint16_t *src = (const uint16_t *)buffer;
    int status;

    if (!primary_device.present || count == 0) {
        return -1;
    }
    proc_critical_enter();

    outb(ATA_IO_BASE + ATA_REG_DRIVE, (uint8_t)(primary_select | 0x40 | ((lba >> 24) & 0x0F)));
    for (int i = 0; i < 4; i++) {
        UNUSED(ata_status());
    }

    outb(ATA_IO_BASE + ATA_REG_SECCOUNT, count);
    outb(ATA_IO_BASE + ATA_REG_LBA_LOW,  (uint8_t)(lba & 0xFF));
    outb(ATA_IO_BASE + ATA_REG_LBA_MID,  (uint8_t)((lba >> 8) & 0xFF));
    outb(ATA_IO_BASE + ATA_REG_LBA_HIGH, (uint8_t)((lba >> 16) & 0xFF));
    outb(ATA_IO_BASE + ATA_REG_COMMAND, ATA_CMD_WRITE_PIO);

    for (uint32_t sector = 0; sector < count; sector++) {
        if (ata_wait_drq() != 0) {
            proc_critical_leave();
            return -2;
        }
        for (uint32_t i = 0; i < ATA_SECTOR_SIZE / 2; i++) {
            outw(ATA_IO_BASE + ATA_REG_DATA, src[sector * (ATA_SECTOR_SIZE / 2) + i]);
        }
        /* 一个扇区搬完后设备会进入写盘忙状态，下一轮 ata_wait_drq 会等它 */
        UNUSED(ata_status());
    }

    /* 刷缓存：保证数据真正落到介质上，而不是停在设备的写缓存里 */
    outb(ATA_IO_BASE + ATA_REG_COMMAND, ATA_CMD_FLUSH);
    status = ata_wait_ready();
    proc_critical_leave();
    return status;
}
