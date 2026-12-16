/* math_exp.c — 公开的指数/对数/幂与 hypot/fmin/fmax 实现
 *
 * x87 原语在 math_x87.c；math_exp_core 也供 math_hyper.c 复用。
 */
#include "math_internal.h"

/* exp 核心：NaN -> NaN；x > 709.79 -> +Inf；x < -745.2 -> +0；
 * 其余走 x87_exp。阈值外不会调用到 fscale 的越界指数。 */
double math_exp_core(double x)
{
    if (math_is_nan(x)) {
        return math_nan();
    }
    if (x > MATH_EXP_HI) {
        return math_inf(0);
    }
    if (x < MATH_EXP_LO) {
        return math_zero(0);
    }
    return x87_exp(x);
}

double exp(double value)
{
    return math_exp_core(value);
}

/* log：x=+0/-0 -> -Inf；x<0（含 -Inf）-> NaN；+Inf -> +Inf。 */
double log(double value)
{
    if (math_is_nan(value)) {
        return math_nan();
    }
    if (math_is_zero(value)) {
        return math_inf(1);         /* -Inf */
    }
    if (math_sign_bit(value)) {
        return math_nan();          /* 负数 / -Inf */
    }
    if (math_is_inf(value)) {
        return math_inf(0);
    }
    return x87_log(value);
}

double log10(double value)
{
    if (math_is_nan(value)) {
        return math_nan();
    }
    if (math_is_zero(value)) {
        return math_inf(1);
    }
    if (math_sign_bit(value)) {
        return math_nan();
    }
    if (math_is_inf(value)) {
        return math_inf(0);
    }
    return x87_log10(value);
}

/* pow(x, y) 的特殊值规则（C/IEEE）：
 *   pow(x, ±0) = 1（x 任意，含 NaN/Inf）；pow(1, y) = 1（y 任意，含 NaN）；
 *   pow(-1, ±Inf) = 1；|x|>1 或 |x|<1 配合 y=±Inf 给 Inf/0；
 *   x=±0、x=±Inf 按 y 的符号与奇偶给 ±0/±Inf；
 *   负底数：y 为整数才有效（奇数得负、偶数得正），非整数得 NaN。
 * 有限正底数走 x87_pow_positive（80 位扩展精度算 y*log2(x) 再 2^t）。 */
double pow(double x, double y)
{
    int x_nan = math_is_nan(x);
    int y_nan = math_is_nan(y);
    int x_inf = math_is_inf(x);
    int y_inf = math_is_inf(y);
    int x_zero = math_is_zero(x);
    int x_sign = math_sign_bit(x);
    int y_sign = math_sign_bit(y);
    int odd;

    if (math_is_zero(y)) {
        return 1.0;
    }
    if (math_is_one(x)) {
        return 1.0;
    }
    if (x_nan || y_nan) {
        return math_nan();
    }
    if (math_is_neg_one(x)) {
        if (y_inf) {
            return 1.0;             /* pow(-1, ±Inf) = 1 */
        }
        if (x87_rndint(y, 0x0C00u) != y) {
            return math_nan();      /* 负底数 + 非整数指数 */
        }
        return math_is_odd_integer(y) ? -1.0 : 1.0;
    }
    if (x_inf) {
        if (y_inf) {
            return y_sign ? math_zero(0) : math_inf(0);
        }
        odd = math_is_odd_integer(y);
        if (y_sign) {
            return math_zero(x_sign && odd);
        }
        return math_inf(x_sign && odd);
    }
    if (y_inf) {
        double ax = math_fabs(x);
        int gt_one = (ax > 1.0);

        if (y_sign) {
            return gt_one ? math_zero(0) : math_inf(0);
        }
        return gt_one ? math_inf(0) : math_zero(0);
    }
    if (x_zero) {
        odd = math_is_odd_integer(y);
        if (y_sign) {
            return math_inf(x_sign && odd);
        }
        return math_zero(x_sign && odd);
    }
    if (x_sign) {
        double mag;

        if (x87_rndint(y, 0x0C00u) != y) {
            return math_nan();      /* 负底数 + 非整数指数 */
        }
        odd = math_is_odd_integer(y);
        mag = x87_pow_positive(-x, y);
        return odd ? -mag : mag;
    }
    return x87_pow_positive(x, y);
}

/* hypot(x, y) = sqrt(x^2 + y^2)，先取 a=max(|x|,|y|)、b=min(|x|,|y|)，
 * 再算 a * sqrt(1 + (b/a)^2)：不用先平方，避免 a 很大时 x^2+y^2 溢出、
 * a 很小时下溢。求 a 的平方根那一步仍由 x87 fsqrt 完成。
 * 特殊值：任一 Inf -> +Inf（即使另一个是 NaN）；否则任一 NaN -> NaN；
 * 两个 0 -> +0。 */
double hypot(double x, double y)
{
    double a = math_fabs(x);
    double b = math_fabs(y);
    double r;
    double root;

    if (math_is_inf(a) || math_is_inf(b)) {
        return math_inf(0);
    }
    if (math_is_nan(a) || math_is_nan(b)) {
        return math_nan();
    }
    if (a < b) {
        double tmp = a;

        a = b;
        b = tmp;
    }
    if (a == 0.0) {
        return 0.0;
    }
    r = b / a;
    root = x87_sqrt(1.0 + r * r);
    return a * root;
}

/* fmin/fmax：一个 NaN、一个非 NaN 时返回非 NaN；两个都 NaN 返回 NaN。
 * 0 的符号：fmin 取 -0，fmax 取 +0。 */
double fmin(double a, double b)
{
    if (math_is_nan(a)) {
        return b;
    }
    if (math_is_nan(b)) {
        return a;
    }
    if (math_is_zero(a) && math_is_zero(b)) {
        return math_sign_bit(a) ? a : b;    /* 取 -0 */
    }
    return (a < b) ? a : b;
}

double fmax(double a, double b)
{
    if (math_is_nan(a)) {
        return b;
    }
    if (math_is_nan(b)) {
        return a;
    }
    if (math_is_zero(a) && math_is_zero(b)) {
        return math_sign_bit(a) ? b : a;    /* 取 +0 */
    }
    return (a > b) ? a : b;
}
