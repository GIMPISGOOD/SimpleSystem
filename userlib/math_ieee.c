/* math_ieee.c — x87 数学实现的位操作与特殊值 helper
 *
 * 只做 32 位整数位运算，不依赖 libm/libgcc；接口与设计见 math_internal.h。
 */
#include "math_internal.h"

double math_nan(void)
{
    math_bits b;
    b.u[MATH_HI] = 0x7FF80000u;   /* 静默 NaN，尾数非 0 */
    b.u[MATH_LO] = 0u;
    return b.d;
}

double math_inf(int negative)
{
    math_bits b;
    b.u[MATH_HI] = negative ? 0xFFF00000u : 0x7FF00000u;
    b.u[MATH_LO] = 0u;
    return b.d;
}

double math_zero(int negative)
{
    math_bits b;
    b.u[MATH_HI] = negative ? 0x80000000u : 0u;
    b.u[MATH_LO] = 0u;
    return b.d;
}

double math_fabs(double x)
{
    math_bits b;
    b.d = x;
    b.u[MATH_HI] &= 0x7FFFFFFFu;
    return b.d;
}

int math_sign_bit(double x)
{
    math_bits b;
    b.d = x;
    return (int)((b.u[MATH_HI] >> 31) & 1u);
}

int math_is_nan(double x)
{
    math_bits b;
    b.d = x;
    if ((b.u[MATH_HI] & 0x7FFFFFFFu) > 0x7FF00000u) {
        return 1;
    }
    return ((b.u[MATH_HI] & 0x7FFFFFFFu) == 0x7FF00000u) && (b.u[MATH_LO] != 0u);
}

int math_is_inf(double x)
{
    math_bits b;
    b.d = x;
    return ((b.u[MATH_HI] & 0x7FFFFFFFu) == 0x7FF00000u) && (b.u[MATH_LO] == 0u);
}

/* x 是 +0 或 -0 */
int math_is_zero(double x)
{
    math_bits b;
    b.d = x;
    return ((b.u[MATH_HI] & 0x7FFFFFFFu) == 0u) && (b.u[MATH_LO] == 0u);
}

/* x 精确等于 1.0 / -1.0（位比较，不碰浮点比较） */
int math_is_one(double x)
{
    math_bits b;
    b.d = x;
    return (b.u[MATH_HI] == 0x3FF00000u) && (b.u[MATH_LO] == 0u);
}

int math_is_neg_one(double x)
{
    math_bits b;
    b.d = x;
    return (b.u[MATH_HI] == 0xBFF00000u) && (b.u[MATH_LO] == 0u);
}

/* 有限 double y 是否为奇数整数。
 *
 * 舍入到 double 的整数：
 *   |y| < 1       -> 只有 0，不是奇数；
 *   |y| >= 2^53   -> 全部是偶数（ulp >= 2）；
 *   1 <= |y| < 2^52  -> 小数位必须全 0，最低整数位 = 尾数第 (52-e) 位；
 *   |y| in [2^52, 2^53) -> 都是整数，奇偶看尾数最低位。
 * 只用 32 位整数移位/掩码，不涉及 64 位整数。 */
int math_is_odd_integer(double y)
{
    math_bits b;
    uint32_t hi;
    uint32_t lo;
    uint32_t frac_hi;
    int e;

    b.d = y;
    hi = b.u[MATH_HI] & 0x7FFFFFFFu;
    lo = b.u[MATH_LO];
    if (hi >= 0x7FF00000u) {
        return 0;                       /* Inf/NaN 不是有限整数 */
    }
    e = (int)(hi >> 20) - 1023;         /* 无偏指数 */
    if (e < 0 || e > 52) {
        return 0;                       /* |y| < 1 或 |y| >= 2^53（全偶数） */
    }
    frac_hi = hi & 0x000FFFFFu;         /* 52 位尾数的高 20 位；低 32 位在 lo */
    if (e == 0) {
        return (frac_hi == 0u) && (lo == 0u);   /* 只有 ±1 是奇数 */
    }
    {
        int k = 52 - e;                 /* 小数位数；整数要求尾数低 k 位全 0 */

        if (k >= 32) {
            if (lo != 0u) {
                return 0;
            }
            if (k > 32) {
                uint32_t mask = (1u << (k - 32)) - 1u;
                if ((frac_hi & mask) != 0u) {
                    return 0;
                }
                return ((frac_hi >> (k - 32)) & 1u) != 0u;
            }
            /* k == 32：低 32 位全为小数位，奇偶看尾数第 32 位 */
            return (frac_hi & 1u) != 0u;
        }
        {
            uint32_t mask = (1u << k) - 1u;
            if ((lo & mask) != 0u) {
                return 0;
            }
            return ((lo >> k) & 1u) != 0u;
        }
    }
}
