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

#endif /* KERNEL_RTC_H */
