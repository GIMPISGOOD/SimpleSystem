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

/* 公历闰年（格里高利历）：4 年一闰，整百不闰，400 年再闰。2000..2099 里
 * 只有 2000 是整百（能被 400 整除，是闰年），所以这条通用规则够用。 */
static int is_leap_year(int year)
{
    return (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
}

/* 见 rtc.h：字段当 UTC 转 Unix 秒，校验日历合法性，结果必须落在 32 位有符号
 * time_t 里（<= 2038-01-19 03:14:07 UTC），否则返回 -1。 */
int rtc_unix_time(const rtc_time_t *time, int32_t *out)
{
    static const uint8_t month_days[12] = {
        31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
    };
    uint32_t days = 0;
    uint32_t seconds;
    int limit;

    if (time == NULL || out == NULL) {
        return -1;
    }
    /* RTC 的两位年份在 rtc_read 里展开成 2000..2099，这里就只收这一段：
     * 超出这个范围不是 RTC 能给出的时间，按非法字段处理。 */
    if (time->year < 2000 || time->year > 2099) {
        return -1;
    }
    if (time->month < 1 || time->month > 12) {
        return -1;
    }
    if (time->hour > 23 || time->minute > 59 || time->second > 59) {
        return -1;
    }
    limit = month_days[time->month - 1];
    if (time->month == 2 && is_leap_year(time->year)) {
        limit = 29;                          /* 2000/2004/... 的 2 月有 29 天 */
    }
    if (time->day < 1 || time->day > limit) {
        return -1;
    }

    for (int year = 1970; year < time->year; year++) {
        days += is_leap_year(year) ? 366u : 365u;
    }
    for (int month = 1; month < time->month; month++) {
        days += month_days[month - 1];
        if (month == 2 && is_leap_year(time->year)) {
            days += 1u;
        }
    }
    days += (uint32_t)(time->day - 1);

    /* 2000..2099 的秒数最大约 4.10e9，uint32 装得下（2106 年才会溢出）。
     * 但 SYS_TIME 返回的是 32 位有符号 int：2038-01-19 03:14:07 之后放不下，
     * 按失败返回 -1，不让用户拿到一个负数再当成错误码。 */
    seconds = days * 86400u + (uint32_t)time->hour * 3600u
            + (uint32_t)time->minute * 60u + (uint32_t)time->second;
    if (seconds > 0x7FFFFFFFu) {
        return -1;
    }
    *out = (int32_t)seconds;
    return 0;
}
