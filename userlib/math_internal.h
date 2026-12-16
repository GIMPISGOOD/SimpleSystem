/* math_internal.h — userlib 数学实现的共享内部接口（不对外公开）
 *
 * 数学实现拆分为多个文件：math.c（基本函数）、math_trig.c（三角）、
 * math_exp.c（指数/对数/幂）、math_hyper.c（双曲与 float 包装）、
 * math_ieee.c（位操作/特殊值 helper）、math_x87.c（x87 算术原语）、
 * math_x87_trig.c（x87 三角原语）。这里只放跨文件共享的常量、位表示、
 * 控制字 helper 与原型。
 *
 * 设计约束：
 *   - 程序用 32 位 PE、-mno-sse -mno-mmx 编译，浮点运算只能走 x87；
 *   - 不能引入任何未定义符号：不使用 64 位整数运算、不做 double <-> 64 位整数
 *     转换、不做 unsigned int -> double 转换（32 位 gcc 会为此生成 __fixdfdi /
 *     __fixunsdfdi / __floatunsidf 之类的 libgcc helper）；
 *   - 不调用外部的 floor/round 等实现，所有函数都在 math_*.c 里从 x87 原语搭出来；
 *   - 不设置 errno（userlib 的 errno 是 errors.c 里的全局变量，引用它会引入
 *     未定义符号，数学模块保持纯函数）。
 *
 * 精度与已知局限：
 *   - 加减乘除/开方/取整/frexp/ldexp/modf 都是 x87 精确或 1 ulp 级；
 *   - exp/log/log10/pow/atan/atan2/asin/acos/sinh/cosh/tanh 目标 ~1e-15 相对
 *     误差（asin/acos 在 |x| -> 1 附近用 (1-x)(1+x) 避免抵消，绝对误差仍小）；
 *   - sin/cos/tan 用 fprem1 以 80 位扩展精度的 2π 做归约（2π 留在 x87 寄存器
 *     里，不经过 double 2π，也不需要 64 位整数）。x87 的 2π 只有 64 位尾数，
 *     2π_ext - 2π ≈ 1.0e-19，归约误差 ≈ (|x|/(2π))*1.0e-19 ≈ |x|*1.6e-20 rad，
 *     随 |x| 线性增长：
 *       |x| <= 2^20（约 1e6） -> 约 1.7e-14 rad
 *       |x| <= 2^30（约 1e9） -> 约 1.7e-11 rad
 *       |x| <= 2^40（约 1e12）-> 约 1.8e-8  rad
 *       |x| <= 2^50（约 1e15）-> 约 1.8e-5  rad
 *       |x| ~ 2^60（约 1e18） -> 误差到 0.02 rad 量级，已不可信
 *     因此本实现适合"常见范围"（|x| 到 10^9 左右仍有 1e-11 以上精度）；没有做
 *     Payne-Hanek 多精度归约，极大参数只保证返回 [-π, π] 内的某个值、不会卡死，
 *     不保证精度。归约后余数存成 double 时还会再舍入约 1e-16 rad（|r| ~ 1 时），
 *     对 |r| 很小时（sin 零点附近）没有影响。
 *   - 特殊值按 C/IEEE 常见规则处理：sqrt(-1)=NaN、log(0)=-Inf、log(负数)=NaN、
 *     pow 的 0/负底数/整指数规则尽力覆盖。
 *
 * 控制字假设：内核初始化每个进程的 x87 状态应为默认控制字 0x037F（最近舍入、
 * 64 位精度、异常全屏蔽）。x87 helper 只在自己改动的区间内保存/恢复控制字。
 */
#ifndef USERLIB_MATH_INTERNAL_H
#define USERLIB_MATH_INTERNAL_H

#include "userlib.h"

/* ---- 常量（double 字面量；编译期舍入到最近的 double） ---- */
#define MATH_PI       3.14159265358979323846
#define MATH_PI_2     1.57079632679489661923
#define MATH_PI_4     0.78539816339744830962
#define MATH_3PI_4    2.35619449019234492885
#define MATH_LN2      0.69314718055994530942
#define MATH_TWO54    18014398509481984.0   /* 2^54，用于把次正规数规格化 */

/* exp 的上下溢阈值：ln(DBL_MAX) ≈ 709.7827，ln(2^-1075) ≈ -745.1332 */
#define MATH_EXP_HI   709.79
#define MATH_EXP_LO   (-745.2)

/* ---- 位表示：x86 小端，u[0] = 低 32 位，u[1] = 高 32 位（符号+指数+尾数高位） ---- */
typedef union {
    double d;
    uint32_t u[2];
} math_bits;

#define MATH_HI 1u
#define MATH_LO 0u

/* ---- 位操作/特殊值 helper（math_ieee.c） ---- */
double math_nan(void);
double math_inf(int negative);
double math_zero(int negative);
double math_fabs(double x);
int math_sign_bit(double x);
int math_is_nan(double x);
int math_is_inf(double x);
int math_is_zero(double x);
int math_is_one(double x);
int math_is_neg_one(double x);
int math_is_odd_integer(double y);

/* ---- exp 核心（math_exp.c）；双曲函数复用它处理溢出/特殊值 ---- */
double math_exp_core(double x);

/* ======================================================================
 * x87 控制字与内联汇编 helper
 * ====================================================================== */

/* x87 栈顶 8 个寄存器全部声明为被破坏：helper 都是 noinline 的，但仍显式写
 * 清楚，避免以后改成内联时把调用者留在 x87 栈上的临时值弄丢。 */
#define MATH_X87_CLOBBERS "st", "st(1)", "st(2)", "st(3)", "st(4)", "st(5)", \
                          "st(6)", "st(7)"

static inline uint16_t math_cw_get(void)
{
    uint16_t cw;
    __asm__ __volatile__("fnstcw %0" : "=m"(cw));
    return cw;
}

static inline void math_cw_set(uint16_t cw)
{
    __asm__ __volatile__("fldcw %0" : : "m"(cw) : "memory");
}

/* 切到默认控制字：RC=00（最近舍入）、PC=11（64 位扩展精度）、异常全屏蔽。
 * 返回旧控制字，调用者算完用 math_cw_set(old) 恢复。 */
static inline uint16_t math_cw_enter(void)
{
    uint16_t old = math_cw_get();
    uint16_t def = 0x037Fu;

    math_cw_set(def);
    return old;
}

/* ---- x87 原语（math_x87.c / math_x87_trig.c） ---- */
double x87_sqrt(double x);
double x87_rndint(double x, uint16_t rc);
double x87_fprem(double x, double y);
double x87_ldexp(double x, int exponent);
double x87_exp(double x);
double x87_exp_minus_ln2(double a);
double x87_expm1(double x);
double x87_log(double x);
double x87_log10(double x);
double x87_pow_positive(double x, double y);
double x87_reduce_2pi(double x);
double x87_sin(double x);
double x87_cos(double x);
double x87_tan(double x);
double x87_atan2(double y, double x);

#endif
