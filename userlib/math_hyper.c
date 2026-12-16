/* math_hyper.c — 双曲函数与单精度 float 包装
 *
 * sinh/cosh/tanh 用 exp/expm1 的组合并按 |x| 分段；float 包装统一转 double
 * 计算后再舍入（x87 80 位扩展精度足够）。
 */
#include "math_internal.h"

/* ---- sinh / cosh / tanh ----
 *
 * 区间划分（a = |x|）：
 *   a < 0.25：用 f2xm1 直接算 expm1(a)、expm1(-a)，避免 exp(a)-exp(-a) 的
 *             相减抵消（sinh 在 0 附近）；cosh 用 1 + (expm1(a)+expm1(-a))/2；
 *             2a*log2(e) <= 0.72，落在 f2xm1 的定义域 |y| <= 1 内。
 *   0.25 <= a < 30：(exp(a) ± exp(-a))/2，两边都不溢出，e^-a 最多 ~1e-13。
 *   a >= 30：e^-a 相对 e^a 小于 1e-26，加/减在 double 里完全被吃掉，
 *             直接返回 e^a/2 = exp(a - ln2)；a - ln2 在 x87 扩展精度里算
 *             （x87_exp_minus_ln2），避免 a 大时 double 舍入把结果误差放大
 *             到 1e-13。这样 a≈709.8 附近 e^a 已溢出到 Inf 但 cosh/sinh
 *             仍有限（cosh 的溢出阈值约 710.475）时不会误报 Inf，真正的
 *             溢出交给 exp 在 a-ln2 > 709.79 时给 Inf。
 */

double sinh(double value)
{
    double a;
    double r;

    if (math_is_nan(value)) {
        return math_nan();
    }
    if (math_is_inf(value)) {
        return value;               /* sinh(±Inf) = ±Inf */
    }
    if (math_is_zero(value)) {
        return value;               /* 保留 ±0 */
    }
    a = math_fabs(value);
    if (a < 0.25) {
        r = (x87_expm1(a) - x87_expm1(-a)) * 0.5;
    } else if (a < 30.0) {
        r = (math_exp_core(a) - math_exp_core(-a)) * 0.5;
    } else {
        /* a >= 30：e^-a 相对 e^a 小于 1e-26，直接 e^a/2。
         * a > 710.5 时 e^a/2 必然溢出（cosh/sinh 的溢出阈值约 710.476），
         * 先给 Inf，避免 a 极大时 (a-ln2)*log2(e) 先溢出成 Inf，再在
         * fsub 里变成 Inf-Inf=NaN。 */
        r = (a > 710.5) ? math_inf(0) : x87_exp_minus_ln2(a);
    }
    return math_sign_bit(value) ? -r : r;
}

double cosh(double value)
{
    double a;
    double r;

    if (math_is_nan(value)) {
        return math_nan();
    }
    if (math_is_inf(value)) {
        return math_inf(0);         /* cosh(±Inf) = +Inf */
    }
    if (math_is_zero(value)) {
        return 1.0;
    }
    a = math_fabs(value);
    if (a < 0.25) {
        r = 1.0 + (x87_expm1(a) + x87_expm1(-a)) * 0.5;
    } else if (a < 30.0) {
        r = (math_exp_core(a) + math_exp_core(-a)) * 0.5;
    } else {
        r = (a > 710.5) ? math_inf(0) : x87_exp_minus_ln2(a);
    }
    return r;
}

double tanh(double value)
{
    double a;
    double r;
    double u;

    if (math_is_nan(value)) {
        return math_nan();
    }
    if (math_is_inf(value)) {
        return math_sign_bit(value) ? -1.0 : 1.0;
    }
    if (math_is_zero(value)) {
        return value;               /* 保留 ±0 */
    }
    a = math_fabs(value);
    if (a < 0.25) {
        /* tanh(x) = expm1(2x) / (expm1(2x) + 2)，0 附近无抵消 */
        u = x87_expm1(2.0 * a);
        r = u / (u + 2.0);
    } else if (a < 20.0) {
        u = math_exp_core(2.0 * a);
        r = (u - 1.0) / (u + 1.0);
    } else {
        r = 1.0;                    /* tanh(20) 与 1 只差 8.5e-18，double 舍入为 1 */
    }
    return math_sign_bit(value) ? -r : r;
}

/* ======================================================================
 * 单精度版本：全部转 double 用上面实现，再 (float) 舍入回单精度。
 * x87 本来就只有 80 位扩展精度，float 精度（24 位）远低于 double，
 * 先按 double 算再舍入的结果足够（误差不超过 1 ulp 左右）。
 * ====================================================================== */

float fabsf(float value)
{
    return (float)fabs((double)value);
}

float sqrtf(float value)
{
    return (float)sqrt((double)value);
}

float floorf(float value)
{
    return (float)floor((double)value);
}

float ceilf(float value)
{
    return (float)ceil((double)value);
}

float fmodf(float x, float y)
{
    return (float)fmod((double)x, (double)y);
}

float sinf(float value)
{
    return (float)sin((double)value);
}

float cosf(float value)
{
    return (float)cos((double)value);
}

float tanf(float value)
{
    return (float)tan((double)value);
}

float expf(float value)
{
    return (float)exp((double)value);
}

float logf(float value)
{
    return (float)log((double)value);
}

float powf(float x, float y)
{
    return (float)pow((double)x, (double)y);
}
