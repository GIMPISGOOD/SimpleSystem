/* math_x87_trig.c — x87 三角函数原语与 2π 归约
 *
 * 2π 用 fldpi 两次相加留在 x87 寄存器里，不落 double；详见 math_internal.h。
 */
#include "math_internal.h"

/* ---- 三角函数：fprem1 以 2π 归约，再 fsin / fcos / fptan ----
 *
 * 2π 用 fldpi 两次相加得到 80 位扩展精度值（64 位尾数）。关键：这个 2π 必须
 * 一直留在 x87 寄存器里当 fprem1 的除数，不能先 fstpl 存成 double——存成
 * double 就只剩 53 位尾数（2*double(π)），归约误差会从 |x|*1.6e-20 rad 放大到
 * |x|*2.4e-16 rad（1e6 处 sin 误差 3.6e-11，踩过）。
 * fprem1 在 x87 内部用扩展精度做精确余数，结果是 [-π, π]；C2=1 表示商还没
 * 约简完，继续循环（|x| > 2^63 时才会出现；那时精度本来已不可信）。
 * 不经过 double 的 2π，也不做 x - floor(x/(2π))*2π。
 *
 * 局限：π 的 80 位扩展表示本身只有 64 位尾数，2π_ext - 2π ≈ 1.0e-19，归约
 * 误差 ≈ (|x|/(2π)) * 1.0e-19 ≈ |x| * 1.6e-20 rad（详见文件头注释）。
 * 对 |x| <= 2^30 误差约 1.7e-11 rad，|x| 更大时逐渐不可信；|x| 到 1e300 仍
 * 能返回有限值（不会死循环），但数值没有意义。 */

/* 2π 归约的单步：在 x87 栈上现算 2π（fldpi 两次相加，80 位），再压 r 做
 * fprem1；2π 始终不落内存。C2=1 时返回的部分余数继续喂给下一步。
 * 调用者已把控制字切到默认（x87_reduce_2pi 里）。 */
static __attribute__((noinline)) double x87_prem_two_pi_step(double r, int *c2)
{
    unsigned int status;
    double out;

    __asm__ __volatile__(
        "fldpi\n\t"
        "fldpi\n\t"
        "faddp %%st, %%st(1)\n\t"       /* st0 = 2π（80 位扩展精度） */
        "fldl %[r]\n\t"                 /* st0 = r, st1 = 2π */
        "fprem1\n\t"                    /* st0 = 部分余数，商就近舍入 */
        "fnstsw %%ax\n\t"               /* 取状态字（C2 在 bit10） */
        "fstpl %[out]\n\t"              /* 存余数并弹出 */
        "fstp %%st(0)\n\t"              /* 弹出 2π */
        : [out] "=m"(out), "=a"(status)
        : [r] "m"(r)
        : "cc", "memory", MATH_X87_CLOBBERS
    );
    *c2 = (int)((status & 0x0400u) != 0u);
    return out;
}

/* 2π 归约：fprem1（商就近舍入）反复取余直到 C2=0，结果落在 [-π, π]。
 * 控制字进入时切默认、退出恢复。 */
__attribute__((noinline)) double x87_reduce_2pi(double x)
{
    uint16_t cw = math_cw_enter();
    double r = x;
    int c2;

    do {
        r = x87_prem_two_pi_step(r, &c2);
    } while (c2);
    math_cw_set(cw);
    return r;
}

__attribute__((noinline)) double x87_sin(double x)
{
    uint16_t cw = math_cw_enter();
    double r = x87_reduce_2pi(x);
    double out;

    __asm__ __volatile__(
        "fldl %[r]\n\t"
        "fsin\n\t"                      /* st0 = sin(r) */
        "fstpl %[out]\n\t"
        : [out] "=m"(out)
        : [r] "m"(r)
        : MATH_X87_CLOBBERS
    );
    math_cw_set(cw);
    return out;
}

__attribute__((noinline)) double x87_cos(double x)
{
    uint16_t cw = math_cw_enter();
    double r = x87_reduce_2pi(x);
    double out;

    __asm__ __volatile__(
        "fldl %[r]\n\t"
        "fcos\n\t"                      /* st0 = cos(r) */
        "fstpl %[out]\n\t"
        : [out] "=m"(out)
        : [r] "m"(r)
        : MATH_X87_CLOBBERS
    );
    math_cw_set(cw);
    return out;
}

/* fptan 的结果：ST(0) = 1.0，ST(1) = tan(r)（Intel 语义，已在本机实测）。
 * 所以先弹出 1.0，再弹出 tan。 */
__attribute__((noinline)) double x87_tan(double x)
{
    uint16_t cw = math_cw_enter();
    double r = x87_reduce_2pi(x);
    double out;

    __asm__ __volatile__(
        "fldl %[r]\n\t"
        "fptan\n\t"                     /* st0 = 1.0, st1 = tan(r) */
        "fstp %%st(0)\n\t"              /* 弹出 1.0，st0 = tan(r) */
        "fstpl %[out]\n\t"
        : [out] "=m"(out)
        : [r] "m"(r)
        : MATH_X87_CLOBBERS
    );
    math_cw_set(cw);
    return out;
}

/* atan2(y, x)：fpatan 直接按两操作数符号处理象限与 ±0/±Inf 边界；
 * 调用前 math_atan2_core() 已包掉 NaN、y=0、x/y 为 Inf、x=0 等特例，
 * 这里只处理有限非零 x、y。 */
__attribute__((noinline)) double x87_atan2(double y, double x)
{
    uint16_t cw = math_cw_enter();
    double r;

    __asm__ __volatile__(
        "fldl %[y]\n\t"                 /* st0 = y */
        "fldl %[x]\n\t"                 /* st0 = x, st1 = y */
        "fpatan\n\t"                    /* st0 = atan2(y, x) */
        "fstpl %[r]\n\t"
        : [r] "=m"(r)
        : [y] "m"(y), [x] "m"(x)
        : MATH_X87_CLOBBERS
    );
    math_cw_set(cw);
    return r;
}
