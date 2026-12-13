/* rtc.c — CMOS 实时时钟（端口 0x70 索引 / 0x71 数据）
 *
 * 三件容易错的事，都在这里处理掉：
 *   1. 读之前等 UIP 位清零，否则可能读到"一半新一半旧"的时间；
 *   2. 寄存器 0x0B 的 bit2 决定是不是 BCD（有的虚拟机给二进制）；
 *   3. bit1 = 24 小时制；不是的话 hour 的 bit7 是 PM 标志。
 */
#include "rtc.h"
#include "io.h"
#include "types.h"

#define CMOS_INDEX 0x70
#define CMOS_DATA  0x71

static uint8_t cmos_read(uint8_t reg)
{
    outb(CMOS_INDEX, reg);
    return inb(CMOS_DATA);
}

static int rtc_updating(void)
{
    return (cmos_read(0x0A) & 0x80) != 0;
}

static uint8_t bcd_to_binary(uint8_t value)
{
    return (uint8_t)((value & 0x0F) + ((value >> 4) * 10));
}

int rtc_read(rtc_time_t *out)
{
    uint8_t second, minute, hour, day, month, year, status_b;

    if (out == NULL) {
        return -1;
    }
    for (uint32_t spin = 0; spin < 100000u && rtc_updating(); spin++) {
        /* 等一次更新结束；真机上最多 2 ms */
    }

    second = cmos_read(0x00);
    minute = cmos_read(0x02);
    hour   = cmos_read(0x04);
    day    = cmos_read(0x07);
    month  = cmos_read(0x08);
    year   = cmos_read(0x09);
    status_b = cmos_read(0x0B);

    if ((status_b & 0x04) == 0) {                 /* 不是二进制 -> BCD */
        second = bcd_to_binary(second);
        minute = bcd_to_binary(minute);
        hour   = bcd_to_binary((uint8_t)(hour & 0x7F));
        day    = bcd_to_binary(day);
        month  = bcd_to_binary(month);
        year   = bcd_to_binary(year);
    }
    if ((status_b & 0x02) == 0 && (hour & 0x80) != 0) {
        hour = (uint8_t)(((hour & 0x7F) + 12) % 24);   /* PM */
    }

    out->year   = (uint16_t)(2000 + year);
    out->month  = month;
    out->day    = day;
    out->hour   = hour;
    out->minute = minute;
    out->second = second;

    if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59) {
        return -1;
    }
    return 0;
}

int rtc_init(void)
{
    rtc_time_t now;

    return rtc_read(&now);
}
