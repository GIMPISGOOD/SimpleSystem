/* time_strftime.c — strftime 的纯函数实现
 *
 * 与 time.c 一样是纯函数、不碰系统调用；日历换算/校验在 time.c，这里只负责
 * 按格式串输出。英文星期/月份名是 C locale（VGA 文本模式只认 ASCII）。
 */
#include "userlib.h"

/* 英文星期/月份名（C locale；VGA 文本模式只认 ASCII） */
static const char weekday_short[7][4] = {
    "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
};
static const char weekday_long[7][10] = {
    "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"
};
static const char month_short[12][4] = {
    "Jan", "Feb", "Mar", "Apr", "May", "Jun",
    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
};
static const char month_long[12][10] = {
    "January", "February", "March", "April", "May", "June",
    "July", "August", "September", "October", "November", "December"
};
/* ---- strftime / asctime / ctime ---- */

/* strftime 的输出游标：capacity 含结尾 '\0'；放不下就置 overflow，最后返回 0。 */
typedef struct {
    char *buffer;
    size_t capacity;
    size_t length;
    int overflow;
} time_output_t;

static void output_char(time_output_t *out, char ch)
{
    if (out->overflow) {
        return;
    }
    if (out->length + 1 >= out->capacity) {   /* 始终给结尾 '\0' 留一字节 */
        out->overflow = 1;
        return;
    }
    out->buffer[out->length++] = ch;
}

static void output_text(time_output_t *out, const char *text)
{
    while (*text != '\0') {
        output_char(out, *text++);
    }
}

/* 以下 put_* 都假定值在合法范围内（调用方先校验过） */
static void put_two(time_output_t *out, int value)
{
    output_char(out, (char)('0' + (value / 10) % 10));
    output_char(out, (char)('0' + value % 10));
}

static void put_three(time_output_t *out, int value)
{
    output_char(out, (char)('0' + (value / 100) % 10));
    output_char(out, (char)('0' + (value / 10) % 10));
    output_char(out, (char)('0' + value % 10));
}

static void put_four(time_output_t *out, int value)
{
    output_char(out, (char)('0' + (value / 1000) % 10));
    output_char(out, (char)('0' + (value / 100) % 10));
    output_char(out, (char)('0' + (value / 10) % 10));
    output_char(out, (char)('0' + value % 10));
}

/* 空格补齐的两位日期：1 -> " 1"，15 -> "15"（%e 用） */
static void put_space_day(time_output_t *out, int day)
{
    if (day < 10) {
        output_char(out, ' ');
    } else {
        output_char(out, (char)('0' + day / 10));
    }
    output_char(out, (char)('0' + day % 10));
}

/* 年份字段：tm_year 是"年 - 1900"；4 位十进制只能表示 0..9999。
 * 先卡 tm_year 本身再相加，避免 tm_year = INT_MAX 时加法溢出。 */
static int get_year(const struct tm *value, int *year)
{
    if (value->tm_year < -1900 || value->tm_year > 8099) {
        return -1;
    }
    *year = value->tm_year + 1900;
    return 0;
}

static int valid_wday(const struct tm *value)
{
    return value->tm_wday >= 0 && value->tm_wday <= 6;
}

static int valid_month(const struct tm *value)
{
    return value->tm_mon >= 0 && value->tm_mon <= 11;
}

static int valid_day(const struct tm *value)
{
    return value->tm_mday >= 1 && value->tm_mday <= 31;
}

static int valid_hour(const struct tm *value)
{
    return value->tm_hour >= 0 && value->tm_hour <= 23;
}

static int valid_minute(const struct tm *value)
{
    return value->tm_min >= 0 && value->tm_min <= 59;
}

static int valid_second(const struct tm *value)
{
    return value->tm_sec >= 0 && value->tm_sec <= 60;   /* 标准允许闰秒 60 */
}

/* %c：追加 "%a %b %e %H:%M:%S %Y"（和 asctime 去掉换行后的格式一致） */
static int append_date_time(time_output_t *out, const struct tm *value)
{
    int year;

    if (!valid_wday(value) || !valid_month(value) || !valid_day(value)
        || !valid_hour(value) || !valid_minute(value) || !valid_second(value)
        || get_year(value, &year) != 0) {
        return -1;
    }

    output_text(out, weekday_short[value->tm_wday]);
    output_char(out, ' ');
    output_text(out, month_short[value->tm_mon]);
    output_char(out, ' ');
    put_space_day(out, value->tm_mday);
    output_char(out, ' ');
    put_two(out, value->tm_hour);
    output_char(out, ':');
    put_two(out, value->tm_min);
    output_char(out, ':');
    put_two(out, value->tm_sec);
    output_char(out, ' ');
    put_four(out, year);
    return 0;
}

/* %x = "%m/%d/%y" */
static int append_short_date(time_output_t *out, const struct tm *value)
{
    int year;

    if (!valid_month(value) || !valid_day(value) || get_year(value, &year) != 0) {
        return -1;
    }
    put_two(out, value->tm_mon + 1);
    output_char(out, '/');
    put_two(out, value->tm_mday);
    output_char(out, '/');
    put_two(out, year % 100);
    return 0;
}

/* %X = "%H:%M:%S" */
static int append_time_of_day(time_output_t *out, const struct tm *value)
{
    if (!valid_hour(value) || !valid_minute(value) || !valid_second(value)) {
        return -1;
    }
    put_two(out, value->tm_hour);
    output_char(out, ':');
    put_two(out, value->tm_min);
    output_char(out, ':');
    put_two(out, value->tm_sec);
    return 0;
}

/* strftime：格式化到 buffer。
 *
 * 支持的转换（C locale，UTF 无关的 ASCII）：
 *   %a %A   星期缩写/全名（Sun..Sat / Sunday..Saturday）
 *   %b %B   月份缩写/全名（Jan..Dec / January..December）
 *   %c      "%a %b %e %H:%M:%S %Y"（如 "Mon Jan  1 00:00:00 1970"）
 *   %d      两位日期 01..31       %e  空格补齐日期 " 1".."31"
 *   %H      24 小时制 00..23      %I  12 小时制 01..12（0 点/12 点都是 12）
 *   %j      年内第几天 001..366   %m  月份 01..12
 *   %M      分钟 00..59           %p  "AM"/"PM"
 *   %S      秒 00..60             %w  星期几 0..6（0 = 周日）
 *   %x      "%m/%d/%y"            %X  "%H:%M:%S"
 *   %y      两位年份 00..99       %Y  四位年份 0000..9999
 *   %Z      时区名：没有时区，固定输出 "UTC"
 *   %%      字面 '%'              %n  换行    %t  制表
 *   %q 之类不认识的转换：原样输出 "%q" 两个字符；格式串末尾单独的 '%' 也原样输出。
 *
 * 返回值与失败：
 *   - 成功返回写入的字符数（不含结尾 '\0'）；
 *   - 结果（含结尾 '\0'）超过 capacity、buffer/format/value 为 NULL、
 *     capacity 为 0、或者用到的 tm 字段非法（如 wday 不在 0..6、mon 不在 0..11、
 *     mday 不在 1..31、hour 不在 0..23、min 不在 0..59、sec 不在 0..60、
 *     tm_year 不在 -1900..8099）时返回 0，且 buffer[0] 置 '\0'（capacity > 0 时）。
 *   - 只校验当前转换真正用到的字段：例如 "%Y" 不会因为 tm_wday 没填而失败
 *     （零初始化的 struct tm 只填 tm_year 也能格式化 %Y），但 "%a"/"%c" 会。
 *   - 不认识的字段不会被偷偷忽略；与 C 标准一样不写超出 capacity 的字节。
 */
size_t strftime(char *buffer, size_t capacity, const char *format,
                const struct tm *value)
{
    time_output_t out;
    const char *cursor;
    int year;
    int hour12;

    if (buffer == NULL || format == NULL || value == NULL || capacity == 0) {
        return 0;
    }
    out.buffer = buffer;
    out.capacity = capacity;
    out.length = 0;
    out.overflow = 0;
    buffer[0] = '\0';

    for (cursor = format; *cursor != '\0'; cursor++) {
        if (*cursor != '%') {
            output_char(&out, *cursor);
            continue;
        }
        cursor++;
        if (*cursor == '\0') {
            /* 格式串以 '%' 结尾：输出一个 '%' 就收尾，别越界往后读 */
            output_char(&out, '%');
            break;
        }

        switch (*cursor) {
        case 'a':
            if (!valid_wday(value)) {
                goto fail;
            }
            output_text(&out, weekday_short[value->tm_wday]);
            break;
        case 'A':
            if (!valid_wday(value)) {
                goto fail;
            }
            output_text(&out, weekday_long[value->tm_wday]);
            break;
        case 'b':
            if (!valid_month(value)) {
                goto fail;
            }
            output_text(&out, month_short[value->tm_mon]);
            break;
        case 'B':
            if (!valid_month(value)) {
                goto fail;
            }
            output_text(&out, month_long[value->tm_mon]);
            break;
        case 'c':
            if (append_date_time(&out, value) != 0) {
                goto fail;
            }
            break;
        case 'd':
            if (!valid_day(value)) {
                goto fail;
            }
            put_two(&out, value->tm_mday);
            break;
        case 'e':
            if (!valid_day(value)) {
                goto fail;
            }
            put_space_day(&out, value->tm_mday);
            break;
        case 'H':
            if (!valid_hour(value)) {
                goto fail;
            }
            put_two(&out, value->tm_hour);
            break;
        case 'I':
            if (!valid_hour(value)) {
                goto fail;
            }
            hour12 = value->tm_hour % 12;
            if (hour12 == 0) {
                hour12 = 12;
            }
            put_two(&out, hour12);
            break;
        case 'j':
            if (value->tm_yday < 0 || value->tm_yday > 365) {
                goto fail;
            }
            put_three(&out, value->tm_yday + 1);
            break;
        case 'm':
            if (!valid_month(value)) {
                goto fail;
            }
            put_two(&out, value->tm_mon + 1);
            break;
        case 'M':
            if (!valid_minute(value)) {
                goto fail;
            }
            put_two(&out, value->tm_min);
            break;
        case 'n':
            output_char(&out, '\n');
            break;
        case 'p':
            if (!valid_hour(value)) {
                goto fail;
            }
            output_text(&out, value->tm_hour < 12 ? "AM" : "PM");
            break;
        case 'S':
            if (!valid_second(value)) {
                goto fail;
            }
            put_two(&out, value->tm_sec);
            break;
        case 't':
            output_char(&out, '\t');
            break;
        case 'w':
            if (!valid_wday(value)) {
                goto fail;
            }
            output_char(&out, (char)('0' + value->tm_wday));
            break;
        case 'x':
            if (append_short_date(&out, value) != 0) {
                goto fail;
            }
            break;
        case 'X':
            if (append_time_of_day(&out, value) != 0) {
                goto fail;
            }
            break;
        case 'y':
            if (get_year(value, &year) != 0) {
                goto fail;
            }
            put_two(&out, year % 100);
            break;
        case 'Y':
            if (get_year(value, &year) != 0) {
                goto fail;
            }
            put_four(&out, year);
            break;
        case 'Z':
            /* 没有时区概念：换算本来就是 UTC */
            output_text(&out, "UTC");
            break;
        case '%':
            output_char(&out, '%');
            break;
        default:
            /* 不认识的转换：原样输出 '%' 和那个字符（如 "%q" -> "%q"） */
            output_char(&out, '%');
            output_char(&out, *cursor);
            break;
        }
    }

    if (out.overflow) {
        goto fail;
    }
    buffer[out.length] = '\0';
    return out.length;

fail:
    buffer[0] = '\0';
    return 0;
}
