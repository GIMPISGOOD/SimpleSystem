/* math.c — 公开的基本双精度数学函数
 *
 * 本文件放 fabs/sqrt/floor/ceil/trunc/round/fmod/modf/frexp/ldexp；
 * 三角、指数/对数/幂、双曲与 float 包装分别在同目录的 math_*.c。
 * 设计约束、精度边界与内部接口见 math_internal.h。
 */
#include "math_internal.h"

double fabs(double value)
{
    return math_fabs(value);
}

/* sqrt：负数（含 -Inf）返回 NaN；-0 保持 -0（x87 fsqrt(-0) = -0）。 */
double sqrt(double value)
{
    if (math_is_nan(value)) {
        return math_nan();
    }
    if (math_sign_bit(value) && !math_is_zero(value)) {
        return math_nan();          /* x < 0 或 -Inf */
    }
    return x87_sqrt(value);
}

double floor(double value)
{
    return x87_rndint(value, 0x0400u);      /* 向 -Inf 舍入 */
}

double ceil(double value)
{
    return x87_rndint(value, 0x0800u);      /* 向 +Inf 舍入 */
}

double trunc(double value)
{
    return x87_rndint(value, 0x0C00u);      /* 向零舍入 */
}

/* round：四舍五入、恰好 .5 时远离零（与 floor(x+0.5) 不同）。
 * 先用向零舍入取整数部分 t，再按 |x-t| 是否 >= 0.5 决定朝远离零方向加 1。
 * 这样 0.49999999999999994（x+0.5 会舍入成 1.0）也能得到正确的 0；
 * NaN/Inf 时 frac 为 NaN，比较为假，直接返回 t（NaN/Inf）。 */
double round(double value)
{
    double t = x87_rndint(value, 0x0C00u);
    double frac = value - t;

    if (math_fabs(frac) >= 0.5) {
        t += math_sign_bit(value) ? -1.0 : 1.0;
    }
    return t;
}

/* fmod：结果符号与 x 相同（C 语义），|结果| < |y|。 */
double fmod(double x, double y)
{
    if (math_is_nan(x) || math_is_nan(y)) {
        return math_nan();
    }
    if (math_is_inf(x)) {
        return math_nan();          /* fmod(±Inf, y) = NaN */
    }
    if (math_is_zero(y)) {
        return math_nan();          /* fmod(x, ±0) = NaN */
    }
    if (math_is_inf(y)) {
        return x;                   /* fmod(有限, ±Inf) = x */
    }
    if (math_is_zero(x)) {
        return x;                   /* 保留 ±0 */
    }
    if (math_fabs(x) < math_fabs(y)) {
        return x;                   /* |x| < |y| 时余数就是 x */
    }
    return x87_fprem(x, y);
}

/* modf：小数部分与 x 同号，整数部分写 *integer 并返回小数部分。
 * ±Inf：整数部分 = ±Inf，小数部分 = ±0；NaN：两处都 NaN；
 * -0：整数 -0、小数 -0；负整数：小数 -0。 */
double modf(double value, double *integer)
{
    double t;
    double frac;

    if (math_is_nan(value)) {
        *integer = value;
        return value;
    }
    if (math_is_inf(value)) {
        *integer = value;
        return math_zero(math_sign_bit(value));
    }
    t = x87_rndint(value, 0x0C00u);
    frac = value - t;
    if (frac == 0.0) {
        frac = math_zero(math_sign_bit(value));
    }
    *integer = t;
    return frac;
}

/* frexp：value = m * 2^e，0.5 <= |m| < 1；只用位操作。
 * 规格化数：直接改指数域（把指数换成 1022，即 0.5*(1.f)），e = E - 1022。
 * 次正规数：先乘 2^54（精确的幂次缩放）变成规格化数，e 再减 54。
 * ±0 / ±Inf / NaN：返回原值，*exponent = 0。 */
double frexp(double value, int *exponent)
{
    math_bits b;
    int expfield;
    int e;
    int extra;

    b.d = value;
    expfield = (int)((b.u[MATH_HI] >> 20) & 0x7FFu);
    extra = 0;
    if (expfield == 0x7FF) {
        *exponent = 0;
        return value;
    }
    if (expfield == 0) {
        math_bits mant;

        mant = b;
        mant.u[MATH_HI] &= 0x000FFFFFu;
        if (mant.u[MATH_HI] == 0u && mant.u[MATH_LO] == 0u) {
            *exponent = 0;
            return value;           /* ±0 */
        }
        b.d = value * MATH_TWO54;   /* 精确规格化到正常范围 */
        expfield = (int)((b.u[MATH_HI] >> 20) & 0x7FFu);
        extra = 54;
    }
    e = expfield - 1022 - extra;
    b.u[MATH_HI] = (b.u[MATH_HI] & 0x800FFFFFu) | (1022u << 20);
    *exponent = e;
    return b.d;
}

/* ldexp：value * 2^exponent。
 * ±0/±Inf/NaN 原样返回；指数超出 ±5000 时必然溢出/下溢（value 最小
 * 2^-1074，2^±5000 足以把任何有限非零值推到 Inf/0）；其余交给 fscale。
 * 结果就近舍入到 double（次正规与溢出在 fstpl 时由 x87 处理）。 */
double ldexp(double value, int exponent)
{
    if (math_is_zero(value) || math_is_inf(value) || math_is_nan(value)) {
        return value;
    }
    if (exponent > 5000) {
        return math_inf(math_sign_bit(value));
    }
    if (exponent < -5000) {
        return math_zero(math_sign_bit(value));
    }
    return x87_ldexp(value, exponent);
}
