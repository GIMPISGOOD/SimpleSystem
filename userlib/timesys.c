/* timesys.c — time() 与 clock() 的系统调用包装
 *
 * 这两个函数必须走 int 0x80，所以单独成文件；不碰 syscall 的日历换算在
 * time.c（纯函数，主机 64 位单测可以直接链接）。分开的另一个好处是：程序
 * 只用到 gmtime/mktime/strftime 时，--gc-sections 不会把这两个包装带进 PE。
 *
 * ABI 限制（不是本文件的 bug，写在这里省得下次再查）：
 *   - SYS_TIME 的返回值在有符号 int 里（见 syscall.h 的 sys_time()）：Unix 秒
 *     超过 2147483647（2038-01-19 03:14:07 UTC）就放不下。内核 RTC 的年份是
 *     2000..2099，真到 2038 年之后 SYS_TIME 只能返回负错误码，这里的 time()
 *     会按失败返回 (time_t)-1；目标机上 time_t 本身也是 32 位 long，同样只有
 *     这个范围。主机 64 位单测里 time_t 是 64 位，time.c 的纯函数可到 2100。
 */
#include "errno.h"
#include "syscall.h"
#include "userlib.h"

/* 读 RTC 的 Unix 秒。成功（>= 0）时转成 time_t 并在 result 非 NULL 时写回；
 * 失败返回 (time_t)-1，errno 已由 sys_time() 写成负数错误码（不要在这里覆盖，
 * 调用方要看 errno 时还能拿到内核原来的那一个）。 */
time_t time(time_t *result)
{
    int now = sys_time();

    if (now < 0) {
        return (time_t)-1;
    }
    if (result != NULL) {
        *result = (time_t)now;
    }
    return (time_t)now;
}

/* 开机以来的 PIT 节拍数。CLOCKS_PER_SEC 与 PIT 频率都是 100 Hz，一拍恰好
 * 是一个 clock tick，所以不需要乘除换算：clock() / CLOCKS_PER_SEC = 秒。
 *
 * 注意两点：
 *   1. 它是"系统 uptime 节拍"，不是 C 标准意义的"本进程消耗的 CPU 时间"；
 *      玩具内核里这样够用，单进程忙等时两者也差不多。
 *   2. sys_ticks() 是 32 位无符号计数，每拍加一：2^32 / 100 ≈ 49.7 天回绕
 *      一次（回到 0 再往上走）。目标机上 clock_t（long）是 32 位有符号：
 *      节拍数超过 2^31-1（约 24.8 天）后 (clock_t) 转换按补码变成负数，
 *      再过 24.8 天随无符号计数回绕回到 0。这里不做补偿——返回的就是
 *      "开机以来的原始节拍"，要算间隔请用无符号差值或只在短时间内比较；
 *      主机上的 long 宽度不定（Linux/macOS 64 位，Windows MinGW 32 位），
 *      这里只按 long 的实际宽度截断，不做特殊处理。 */
clock_t clock(void)
{
    return (clock_t)sys_ticks();
}
