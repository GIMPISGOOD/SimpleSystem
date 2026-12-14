/* time.c — 日历换算：difftime/gmtime/localtime/mktime/asctime/ctime/strftime
 *
 * 纯函数：不 include syscall.h、不碰 int 0x80、没有内联汇编，主机 64 位单测
 * 可以直接链接（tools/unit_test.c）。time()/clock() 这两个必须走系统调用的
 * 包装在 timesys.c。
 *
 * 时间基准与范围：
 *   - Unix 秒：1970-01-01 00:00:00 UTC = 0。没有时区数据库、没有夏令时，
 *     tm_isdst 恒为 0，localtime 就是 gmtime（本玩具内核只维护 UTC）。
 *   - 本文件支持的日历范围是 1970-01-01 00:00:00 .. 2100-12-31 23:59:59
 *     （Unix 秒 0 .. 4133980799，全部能塞进 32 位无符号数）。超出这个范围：
 *     gmtime/localtime/ctime 返回 NULL，mktime 返回 (time_t)-1。
 *   - 为什么上限是 2100 而不是 2099：内核 RTC 的年份是 2000..2099，但 2100 是
 *     整百年且不是闰年（2000 能被 400 整除，是闰年），把 2100 包含进来才能
 *     验证"整百年"那条闰年规则；2101-01-01 起才算"过大"。
 *   - 闰年按公历：能被 4 整除，且（不能被 100 整除或能被 400 整除）。
 *     所以 2000 闰、2100 不闰。
 *
 * 32/64 位可移植性：
 *   - 目标机（-m32）long 是 32 位；主机单测里 long 可能是 64 位（Linux/macOS），
 *     也可能是 32 位（Windows 的 MinGW，LLP64）。内部用 unsigned long / long
 *     做加减与除法，但所有中间量都压在 32 位无符号能表示的范围内（最大
 *     4133980799），两种宽度结果一致；不用 long long（32 位目标上 64 位除法
 *     要 libgcc 辅助函数，freestanding 没有）。
 *   - time_t（long）在目标机是 32 位有符号，最大 2147483647（2038-01-19
 *     03:14:07 UTC，也就是"2038 问题"）；gmtime 在目标上只能收到不超过它的
 *     非负 time_t；mktime 对算出来超过 time_t 上限（按 long 的实际宽度现算：
 *     32 位是 2^31-1，64 位是 2^63-1）的结果返回 (time_t)-1，不静默回绕成
 *     负数。所以 2100 年只有 long=64 位的主机（Linux/macOS）能走公开 API 验证；
 *     在 Windows/MinGW（long=32 位，与目标一致）上公开 API 与目标机一样只到
 *     2038-01-19 03:14:07，2100 由白盒测试直接调 fill_tm/mktime_compute 覆盖。
 *   - 另外 SYS_TIME 的返回值是 int（见 syscall.h），即便内核把 RTC 的
 *     2000..2099 都换算对了，2038 年之后的秒数也放不进有符号 int；那是
 *     内核/ABI 层的限制，与这里的纯函数无关。
 */
#include "userlib.h"

/* 支持范围：1970-01-01 00:00:00 .. 2100-12-31 23:59:59 UTC */
#define TIME_MIN_YEAR    1970
#define TIME_MAX_YEAR    2100
#define TIME_MAX_DAYS    47846UL        /* 2100-12-31 是 1970-01-01 起第 47846 天 */
#define TIME_MAX_SECONDS 4133980799UL   /* = 47846 * 86400 + 86399 */
#define SECONDS_PER_DAY  86400UL

/* mktime 归一化允许的字段幅度：超出就直接失败。一方面避免 32 位 long 在进位
 * 时溢出，另一方面把"简单归一化"的边界写清楚（±100 万秒约 ±11.6 天，
 * ±100 万分钟 / 小时 / 天也足够把"溢出字段进位"的各种用法包进来）。 */
#define MKTIME_FIELD_LIMIT 1000000L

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

/* ---- 日历基础：闰年与月份天数 ---- */

/* 公历闰年：4 年一闰，100 年不闰，400 年再闰。2000 闰、2100 不闰。 */
static int is_leap_year(int year)
{
    if (year % 400 == 0) {
        return 1;
    }
    if (year % 100 == 0) {
        return 0;
    }
    return year % 4 == 0;
}

static int days_in_year(int year)
{
    return is_leap_year(year) ? 366 : 365;
}

/* month 取值 0..11（调用方先归一化） */
static int days_in_month(int year, int month)
{
    static const unsigned char lengths[12] = {
        31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
    };

    if (month == 1 && is_leap_year(year)) {
        return 29;
    }
    return lengths[month];
}

/* year 年 1 月 1 日之前已经过去的天数（相对 1970-01-01 的月初偏移） */
static int days_before_month(int year, int month)
{
    static const unsigned short offsets[12] = {
        0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334
    };
    int days = offsets[month];

    if (month > 1 && is_leap_year(year)) {
        days++;
    }
    return days;
}

/* 1970-01-01 到 year-01-01 的天数。只允许 year 在 TIME_MIN_YEAR..TIME_MAX_YEAR，
 * 最多循环 130 次，代价可以忽略。 */
static unsigned long days_before_year(int year)
{
    unsigned long days = 0;

    for (int y = TIME_MIN_YEAR; y < year; y++) {
        days += (unsigned long)days_in_year(y);
    }
    return days;
}

/* ---- 核心拆分：Unix 秒 -> 日历字段 ----
 * 调用方保证 seconds 在 0..TIME_MAX_SECONDS。不检查范围、不碰静态缓冲，
 * gmtime 与 mktime 共用（mktime 先算总秒数再拆回来，顺便回填归一化字段）。
 * 1970-01-01 是星期四，所以 wday = (天数 + 4) % 7。 */
static void fill_tm(unsigned long seconds, struct tm *out)
{
    unsigned long total_days = seconds / SECONDS_PER_DAY;
    unsigned long time_of_day = seconds % SECONDS_PER_DAY;
    unsigned long day_of_year = total_days;
    unsigned long day_of_month;
    int year = TIME_MIN_YEAR;
    int month = 0;
    int yday;

    while (day_of_year >= (unsigned long)days_in_year(year)) {
        day_of_year -= (unsigned long)days_in_year(year);
        year++;
    }
    yday = (int)day_of_year;

    day_of_month = day_of_year;
    while (day_of_month >= (unsigned long)days_in_month(year, month)) {
        day_of_month -= (unsigned long)days_in_month(year, month);
        month++;
    }

    out->tm_sec = (int)(time_of_day % 60UL);
    out->tm_min = (int)((time_of_day / 60UL) % 60UL);
    out->tm_hour = (int)(time_of_day / 3600UL);
    out->tm_mday = (int)day_of_month + 1;
    out->tm_mon = month;
    out->tm_year = year - 1900;
    out->tm_wday = (int)((total_days + 4UL) % 7UL);
    out->tm_yday = yday;
    out->tm_isdst = 0;
}

/* gmtime 与 localtime 共用的静态缓冲（C 标准允许它们不可重入） */
static struct tm gmtime_storage;

/* 把 Unix 秒拆成 UTC 日历字段。返回静态缓冲，非重入。
 * value 为 NULL、负数或超过 2100-12-31 23:59:59 时返回 NULL。 */
struct tm *gmtime(const time_t *value)
{
    unsigned long seconds;

    if (value == NULL || *value < 0) {
        return NULL;
    }
    seconds = (unsigned long)*value;
    if (seconds > TIME_MAX_SECONDS) {
        return NULL;
    }
    fill_tm(seconds, &gmtime_storage);
    return &gmtime_storage;
}

/* 没有时区也没有夏令时：本地时间就是 UTC，等价 gmtime，共用同一份静态缓冲。 */
struct tm *localtime(const time_t *value)
{
    return gmtime(value);
}

/* 两个 time_t 的差（秒）。目标机上转 double 走 x87 的 fildl，不需要 libm。 */
double difftime(time_t later, time_t earlier)
{
    return (double)later - (double)earlier;
}

/* ---- mktime ---- */

/* time_t（long）能表示的最大非负数：主机 64 位上是 2^63-1，目标 32 位上是
 * 2^31-1。用无符号右移推出来，不假设 long 恰好 32 位。 */
static unsigned long time_t_max_value(void)
{
    return (~(unsigned long)0) >> 1;
}

/* 把 struct tm 归一化并换算成 Unix 秒（内部函数，供 mktime 与白盒测试用）。
 *
 * 归一化：
 *   - tm_mon 任意整数：先按 /12、%12 折到 0..11，tm_year 跟着进出；
 *   - tm_sec/tm_min/tm_hour 逐级进位（如 60 秒 -> 下一分钟，-1 秒 -> 前一分钟）；
 *   - tm_mday 可以越界（0、32、-5…），按绝对天数滚动到相邻月份/年份；
 *   - tm_year 是"年 - 1900"：先按 tm_mon 归一化（如 mon=12 会进一年、mon=-1
 *     会退一年），归一化后的年份必须在 1970..2100（含 2100），否则失败——
 *     所以 tm_year=1969 即使 23:59:60 进位能到 1970 也会直接失败；年份合法后，
 *     日/时进位若最终越过 2100-12-31 或落到 1970-01-01 之前，再按结果范围失败；
 *   - tm_wday/tm_yday/tm_isdst 输入被忽略（写回由 mktime 做）。
 * 字段幅度超过 MKTIME_FIELD_LIMIT 直接失败（防止 32 位 long 溢出）。
 *
 * 失败返回 -1：NULL、字段幅度过大、1970 之前（包括 1969-12-31 23:59:59）、
 * 2101 起。不检查 time_t 宽度上限（那是 mktime 的事：32 位 time_t 装不下
 * 2038 之后的结果）。成功返回 0 并把秒数写到 *total，不修改 *value。 */
static int mktime_compute(const struct tm *value, unsigned long *total)
{
    long year;
    long month;
    long second;
    long minute;
    long hour;
    long day;
    long days;

    if (value == NULL) {
        return -1;
    }
    if (value->tm_sec < -MKTIME_FIELD_LIMIT || value->tm_sec > MKTIME_FIELD_LIMIT
        || value->tm_min < -MKTIME_FIELD_LIMIT || value->tm_min > MKTIME_FIELD_LIMIT
        || value->tm_hour < -MKTIME_FIELD_LIMIT || value->tm_hour > MKTIME_FIELD_LIMIT
        || value->tm_mday < -MKTIME_FIELD_LIMIT || value->tm_mday > MKTIME_FIELD_LIMIT
        || value->tm_mon < -MKTIME_FIELD_LIMIT || value->tm_mon > MKTIME_FIELD_LIMIT
        || value->tm_year < -MKTIME_FIELD_LIMIT || value->tm_year > MKTIME_FIELD_LIMIT) {
        return -1;
    }

    /* 月份先归一化：用除法一步到位，tm_mon 再大也不会死循环 */
    year = (long)value->tm_year + 1900L;
    month = (long)value->tm_mon;
    year += month / 12;
    month %= 12;
    if (month < 0) {
        month += 12;
        year--;
    }
    if (year < (long)TIME_MIN_YEAR || year > (long)TIME_MAX_YEAR) {
        return -1;
    }

    /* 时/分/秒逐级进位 */
    second = (long)value->tm_sec;
    minute = (long)value->tm_min;
    hour = (long)value->tm_hour;
    day = (long)value->tm_mday;

    minute += second / 60;
    second %= 60;
    if (second < 0) {
        second += 60;
        minute--;
    }

    hour += minute / 60;
    minute %= 60;
    if (minute < 0) {
        minute += 60;
        hour--;
    }

    /* 天：年份/月份给出月初偏移，tm_mday 直接按天数加上去，越界自然滚动 */
    days = (long)days_before_year((int)year)
           + (long)days_before_month((int)year, (int)month)
           + day - 1;
    days += hour / 24;
    hour %= 24;
    if (hour < 0) {
        hour += 24;
        days--;
    }

    if (days < 0 || days > (long)TIME_MAX_DAYS) {
        return -1;
    }
    *total = (unsigned long)days * SECONDS_PER_DAY
             + (unsigned long)hour * 3600UL
             + (unsigned long)minute * 60UL
             + (unsigned long)second;
    if (*total > TIME_MAX_SECONDS) {
        return -1;
    }
    return 0;
}

/* 按 UTC（即"本地"）把 struct tm 换成 Unix 秒。
 *
 * 归一化与算法范围（1970..2100）见 mktime_compute；这里再检查结果能否装进
 * time_t：目标机 time_t 是 32 位 long，2038-01-19 03:14:07 之后返回 -1；主机
 * 若 long 是 64 位则可一直表示到 2100。成功时把归一化后的字段与
 * wday/yday/isdst 写回 *value 并返回秒数；失败返回 (time_t)-1（不改 *value）。 */
time_t mktime(struct tm *value)
{
    unsigned long total;
    struct tm broken;

    if (value == NULL || mktime_compute(value, &total) != 0) {
        return (time_t)-1;
    }
    if (total > time_t_max_value()) {
        return (time_t)-1;
    }

    /* 拆回日历字段：既得到 wday/yday，也把归一化后的字段写回调用方。
     * 逐字段赋值而不是结构体整体赋值，避免编译器生成 memcpy 调用。 */
    fill_tm(total, &broken);
    value->tm_sec = broken.tm_sec;
    value->tm_min = broken.tm_min;
    value->tm_hour = broken.tm_hour;
    value->tm_mday = broken.tm_mday;
    value->tm_mon = broken.tm_mon;
    value->tm_year = broken.tm_year;
    value->tm_wday = broken.tm_wday;
    value->tm_yday = broken.tm_yday;
    value->tm_isdst = 0;
    return (time_t)total;
}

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

/* asctime 的静态缓冲：25 个字符 + '\0'，例如 "Mon Jan  1 00:00:00 1970\n"。
 * 与 gmtime 的静态缓冲分开，所以 ctime() 里"先拆日历再格式化"不会互相覆盖。 */
static char asctime_buffer[26];

/* 按 "Www Mmm dd hh:mm:ss yyyy\n" 格式化；返回静态缓冲，非重入。
 * 字段非法（wday/mon 越界、日期/时间/年份越界，同 strftime 的校验）或 value
 * 为 NULL 时返回 NULL。 */
char *asctime(const struct tm *value)
{
    if (value == NULL) {
        return NULL;
    }
    /* 和 strftime 的 %c 同格式，只是末尾多一个换行；容量 26 恰好装下 25 字符 */
    if (strftime(asctime_buffer, sizeof(asctime_buffer),
                 "%a %b %e %H:%M:%S %Y\n", value) == 0) {
        return NULL;
    }
    return asctime_buffer;
}

/* ctime(t) = asctime(localtime(t))。value 为 NULL 或超出支持范围时返回 NULL。 */
char *ctime(const time_t *value)
{
    struct tm *broken = localtime(value);

    if (broken == NULL) {
        return NULL;
    }
    return asctime(broken);
}
