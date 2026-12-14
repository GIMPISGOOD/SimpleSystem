/* rtc.h — CMOS 实时时钟
 *
 * 只做一件小事：把 0x70/0x71 里的 BCD 时间读成十进制，顺便处理"正在更新"
 * （UIP）与 12/24 小时制。写 FAT 目录项的时间戳、`date` 命令都用它。
 */
#ifndef KERNEL_RTC_H
#define KERNEL_RTC_H

#include "types.h"

typedef struct {
    uint16_t year;                       /* 例如 2026 */
    uint8_t  month;                      /* 1..12 */
    uint8_t  day;                        /* 1..31 */
    uint8_t  hour;                       /* 0..23 */
    uint8_t  minute;
    uint8_t  second;
} rtc_time_t;

/* 读当前时间；返回 0 = 成功，-1 = 读出来的值不像时间（真机/虚拟机差异） */
int rtc_init(void);
int rtc_read(rtc_time_t *out);

/* 把 rtc_time_t 的字段当 UTC 转成 Unix 秒（自 1970-01-01 00:00:00 起，不含
 * 闰秒和时区；RTC 的两位年份在 rtc_read 里已经按 2000..2099 展开）。
 * 接受年份 2000..2099（RTC 能给出的范围），并校验月/日（含闰年 2 月 29 日）
 * /时/分/秒。
 * 返回 0 = 成功并写入 *out；-1 = 字段非法，或结果超出 32 位有符号 time_t
 * （即晚于 2038-01-19 03:14:07 UTC；SYS_TIME 的 int 返回值放不下，按失败处理，
 * 不让用户拿到一个负数再当成错误码）。 */
int rtc_unix_time(const rtc_time_t *time, int32_t *out);

#endif /* KERNEL_RTC_H */
