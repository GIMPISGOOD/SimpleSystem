/* math_trig.c — 公开的三角函数实现（sin/cos/tan/atan/atan2/asin/acos）
 *
 * x87 归约与 fsin/fcos/fptan/fpatan 原语在 math_x87_trig.c。
 */
#include "math_internal.h"

/* sin：±0 原样返回；±Inf 返回 NaN；NaN 返回 NaN。 */
double sin(double value)
{
    if (math_is_nan(value) || math_is_inf(value)) {
        return math_nan();
    }
    if (math_is_zero(value)) {
        return value;
    }
    return x87_sin(value);
}

double cos(double value)
{
    if (math_is_nan(value) || math_is_inf(value)) {
        return math_nan();
    }
    if (math_is_zero(value)) {
        return 1.0;
    }
    return x87_cos(value);
}

double tan(double value)
{
    if (math_is_nan(value) || math_is_inf(value)) {
        return math_nan();
    }
    if (math_is_zero(value)) {
        return value;
    }
    return x87_tan(value);
}

/* atan2 核心（不含 NaN 检查）：先处理 IEEE 规定的 ±0 / ±Inf 特例，
 * 有限非零输入交给 fpatan。 */
static double math_atan2_core(double y, double x)
{
    if (math_is_zero(y)) {
        if (math_sign_bit(x)) {
            return math_sign_bit(y) ? -MATH_PI : MATH_PI;
        }
        return y;                   /* atan2(±0, 正数) = ±0 */
    }
    if (math_is_inf(y)) {
        if (math_is_inf(x)) {
            int neg = math_sign_bit(y);

            if (math_sign_bit(x)) {
                return neg ? -MATH_3PI_4 : MATH_3PI_4;
            }
            return neg ? -MATH_PI_4 : MATH_PI_4;
        }
        return math_sign_bit(y) ? -MATH_PI_2 : MATH_PI_2;
    }
    if (math_is_inf(x)) {
        if (math_sign_bit(x)) {
            return math_sign_bit(y) ? -MATH_PI : MATH_PI;
        }
        return math_sign_bit(y) ? -0.0 : 0.0;
    }
    if (math_is_zero(x)) {
        return math_sign_bit(y) ? -MATH_PI_2 : MATH_PI_2;
    }
    return x87_atan2(y, x);
}

double atan2(double y, double x)
{
    if (math_is_nan(y) || math_is_nan(x)) {
        return math_nan();
    }
    return math_atan2_core(y, x);
}

/* atan(x) = atan2(x, 1) */
double atan(double value)
{
    if (math_is_nan(value)) {
        return math_nan();
    }
    return math_atan2_core(value, 1.0);
}

/* 1 - x^2，写成 (1-x)*(1+x)：|x| <= 1 时两个因子都精确/无抵消，
 * 在 |x| -> 1 时比 1 - x*x 的精度好得多（asin/acos 共用）。 */
static double math_one_minus_square(double x)
{
    return (1.0 - x) * (1.0 + x);
}

/* asin(x) = atan2(x, sqrt(1-x^2))，|x| <= 1；|x| > 1 返回 NaN。 */
double asin(double value)
{
    double t;

    if (math_is_nan(value)) {
        return math_nan();
    }
    if (value > 1.0 || value < -1.0) {
        return math_nan();
    }
    if (math_is_one(value)) {
        return MATH_PI_2;
    }
    if (math_is_neg_one(value)) {
        return -MATH_PI_2;
    }
    if (math_is_zero(value)) {
        return value;               /* 保留 ±0 */
    }
    t = math_one_minus_square(value);
    if (t < 0.0) {
        t = 0.0;
    }
    return math_atan2_core(value, x87_sqrt(t));
}

/* acos(x) = atan2(sqrt(1-x^2), x)，|x| <= 1；|x| > 1 返回 NaN。 */
double acos(double value)
{
    double t;

    if (math_is_nan(value)) {
        return math_nan();
    }
    if (value > 1.0 || value < -1.0) {
        return math_nan();
    }
    if (math_is_one(value)) {
        return 0.0;
    }
    if (math_is_neg_one(value)) {
        return MATH_PI;
    }
    t = math_one_minus_square(value);
    if (t < 0.0) {
        t = 0.0;
    }
    return math_atan2_core(x87_sqrt(t), value);
}
