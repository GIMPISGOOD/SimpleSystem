/* math.c — x87 双精度数学函数（freestanding，零 libm / 零 libgcc 依赖）
 *
 * 设计约束（见 userlib.h 的 math 一节）：
 *   - 程序用 32 位 PE、-mno-sse -mno-mmx 编译，浮点运算只能走 x87；
 *   - 不能引入任何未定义符号：不使用 64 位整数运算、不做 double <-> 64 位整数
 *     转换、不做 unsigned int -> double 转换（32 位 gcc 会为此生成 __fixdfdi /
 *     __fixunsdfdi / __floatunsidf 之类的 libgcc helper）；
 *   - 不调用外部的 floor/round 等实现，所有函数都在本文件里从 x87 原语搭出来。
 *
 * 实现路线：
 *   - 基础运算直接用 x87：fsqrt（sqrt）、frndint（floor/ceil/trunc/round，
 *     通过控制字 RC 位临时切换舍入方向）、fprem（fmod，C2 循环直到余数约简完）、
 *     fscale（ldexp）、fprem1（三角函数的 2π 归约）、fsin/fcos/fptan、
 *     fpatan（atan/atan2）、fyl2x / fyl2xp1（log/log10/pow 的对数部分）、
 *     f2xm1（exp/pow/sinh/tanh 的 2^f - 1）。
 *   - 超越函数在各自的 x87 helper 里先把控制字切到默认（最近舍入、64 位精度、
 *     异常全屏蔽），算完恢复旧值：这样调用者改过控制字也不会让本文件的归约/
 *     舍入失真，同时避免异常未屏蔽时在 x87 指令上触发 #MF。
 *   - 位操作只有 fabs、frexp、fmin/fmax 的符号/NaN/Inf 判别、pow 的奇偶整数
 *     判断等；按小端把 double 看成两个 uint32_t（低字 u[0]、高字 u[1]）。
 *   - 所有无符号 32 位位运算都保留在整数域，不转 double。
 *
 * 精度与已知局限（详见各函数注释）：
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
 *     pow 的 0/负底数/整指数规则尽力覆盖；不设置 errno（userlib 的 errno 是
 *     errors.c 里的全局变量，引用它会引入未定义符号，本文件保持纯函数）。
 *
 * 控制字假设：内核初始化每个进程的 x87 状态应为默认控制字 0x037F（最近舍入、
 * 64 位精度、异常全屏蔽）。本文件只在自己改动的 helper 内保存/恢复控制字。
 */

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

static double math_nan(void)
{
    math_bits b;
    b.u[MATH_HI] = 0x7FF80000u;   /* 静默 NaN，尾数非 0 */
    b.u[MATH_LO] = 0u;
    return b.d;
}

static double math_inf(int negative)
{
    math_bits b;
    b.u[MATH_HI] = negative ? 0xFFF00000u : 0x7FF00000u;
    b.u[MATH_LO] = 0u;
    return b.d;
}

static double math_zero(int negative)
{
    math_bits b;
    b.u[MATH_HI] = negative ? 0x80000000u : 0u;
    b.u[MATH_LO] = 0u;
    return b.d;
}

static double math_fabs(double x)
{
    math_bits b;
    b.d = x;
    b.u[MATH_HI] &= 0x7FFFFFFFu;
    return b.d;
}

static int math_sign_bit(double x)
{
    math_bits b;
    b.d = x;
    return (int)((b.u[MATH_HI] >> 31) & 1u);
}

static int math_is_nan(double x)
{
    math_bits b;
    b.d = x;
    if ((b.u[MATH_HI] & 0x7FFFFFFFu) > 0x7FF00000u) {
        return 1;
    }
    return ((b.u[MATH_HI] & 0x7FFFFFFFu) == 0x7FF00000u) && (b.u[MATH_LO] != 0u);
}

static int math_is_inf(double x)
{
    math_bits b;
    b.d = x;
    return ((b.u[MATH_HI] & 0x7FFFFFFFu) == 0x7FF00000u) && (b.u[MATH_LO] == 0u);
}

/* x 是 +0 或 -0 */
static int math_is_zero(double x)
{
    math_bits b;
    b.d = x;
    return ((b.u[MATH_HI] & 0x7FFFFFFFu) == 0u) && (b.u[MATH_LO] == 0u);
}

/* x 精确等于 1.0 / -1.0（位比较，不碰浮点比较） */
static int math_is_one(double x)
{
    math_bits b;
    b.d = x;
    return (b.u[MATH_HI] == 0x3FF00000u) && (b.u[MATH_LO] == 0u);
}

static int math_is_neg_one(double x)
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
static int math_is_odd_integer(double y)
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

/* 平方根：fsqrt。调用前已由 sqrt() 排除负非零输入。 */
static __attribute__((noinline)) double x87_sqrt(double x)
{
    uint16_t cw = math_cw_enter();
    double r;

    __asm__ __volatile__(
        "fldl %[x]\n\t"
        "fsqrt\n\t"
        "fstpl %[r]\n\t"
        : [r] "=m"(r)
        : [x] "m"(x)
        : MATH_X87_CLOBBERS
    );
    math_cw_set(cw);
    return r;
}

/* 按 rc 指定的舍入方向做 frndint：
 * rc = 0x0400 向下(-Inf)、0x0800 向上(+Inf)、0x0C00 向零、0x0000 最近。
 * 临时把控制字设成 0x037F|rc（保证 64 位精度与其他异常屏蔽），算完恢复。 */
static __attribute__((noinline)) double x87_rndint(double x, uint16_t rc)
{
    uint16_t old = math_cw_get();
    uint16_t cw = (uint16_t)(0x037Fu | rc);
    double r;

    math_cw_set(cw);
    __asm__ __volatile__(
        "fldl %[x]\n\t"
        "frndint\n\t"
        "fstpl %[r]\n\t"
        : [r] "=m"(r)
        : [x] "m"(x)
        : MATH_X87_CLOBBERS
    );
    math_cw_set(old);
    return r;
}

/* fprem / fprem1 的单步：压 y、压 r，做一次部分余数，*c2 返回状态字 C2
 * （bit10）；C2=1 表示余数还没约简完，需要再调一次。
 * 循环放在 C 里而不是内联 asm 里：GAS 的局部数字标签与编译器自己的
 * L<num> 标签容易撞名（踩过：内联 asm 里的 "L%=:" 与 gcc 生成的 L420 重复，
 * 而 "L_%=b" 又被当成普通符号而不是数字局部标签）。
 * 调用者已把控制字切到默认（比如 x87_fprem / x87_reduce_2pi 里）；
 * fprem 的商向零截断（C fmod 语义），fprem1 的商就近舍入（余数落 [-π,π]）。 */
static __attribute__((noinline)) double x87_prem_step(double r, double y,
                                                      int nearest, int *c2)
{
    unsigned int status;
    double out;

    if (nearest) {
        __asm__ __volatile__(
            "fldl %[y]\n\t"             /* st0 = y */
            "fldl %[r]\n\t"             /* st0 = r, st1 = y */
            "fprem1\n\t"                /* st0 = 部分余数 */
            "fnstsw %%ax\n\t"           /* 取状态字（C2 在 bit10） */
            "fstpl %[out]\n\t"          /* 存余数并弹出，st0 = y */
            "fstp %%st(0)\n\t"          /* 弹出 y */
            : [out] "=m"(out), "=a"(status)
            : [r] "m"(r), [y] "m"(y)
            : "cc", "memory", MATH_X87_CLOBBERS
        );
    } else {
        __asm__ __volatile__(
            "fldl %[y]\n\t"
            "fldl %[r]\n\t"
            "fprem\n\t"
            "fnstsw %%ax\n\t"
            "fstpl %[out]\n\t"
            "fstp %%st(0)\n\t"
            : [out] "=m"(out), "=a"(status)
            : [r] "m"(r), [y] "m"(y)
            : "cc", "memory", MATH_X87_CLOBBERS
        );
    }
    *c2 = (int)((status & 0x0400u) != 0u);
    return out;
}

/* fmod：x87 fprem 以 y 为除数反复取余，直到 C2 清零。
 * fprem 的商向零截断，结果符号与 x 相同；一次最多约简约 63 位指数差，
 * 所以大比值需要循环（最多几十次）。调用前 fmod() 已排除 y=0、x=Inf、
 * y=Inf、x=0 与 |x|<|y| 的情况。 */
static __attribute__((noinline)) double x87_fprem(double x, double y)
{
    uint16_t cw = math_cw_enter();
    double r = x;
    int c2;

    do {
        r = x87_prem_step(r, y, 0, &c2);
    } while (c2);
    math_cw_set(cw);
    return r;
}

/* value * 2^exponent：fscale。指数先经 fildl 变成 80 位整数；
 * 调用前 ldexp() 已把 exponent 夹到 [-5000, 5000] 并处理了特殊值。 */
static __attribute__((noinline)) double x87_ldexp(double x, int exponent)
{
    uint16_t cw = math_cw_enter();
    double r;

    __asm__ __volatile__(
        "fildl %[e]\n\t"                /* st0 = e */
        "fldl %[x]\n\t"                 /* st0 = x, st1 = e */
        "fscale\n\t"                    /* st0 = x * 2^trunc(e) */
        "fxch %%st(1)\n\t"              /* st0 = e, st1 = 结果 */
        "fstp %%st(0)\n\t"              /* 弹出 e */
        "fstpl %[r]\n\t"
        : [r] "=m"(r)
        : [x] "m"(x), [e] "m"(exponent)
        : MATH_X87_CLOBBERS
    );
    math_cw_set(cw);
    return r;
}

/* exp(x) = 2^(x * log2(e)) = 2^n * 2^f，n = round(y)，|f| <= 0.5：
 *   fldl2e 取 80 位 log2(e)，乘 x；frndint（最近舍入）取 n；
 *   f2xm1 算 2^f - 1，加 1 得 2^f；fscale 乘 2^n。
 * 输入范围已由 math_exp_core() 限制，不会让 fscale 的指数越界。 */
static __attribute__((noinline)) double x87_exp(double x)
{
    uint16_t cw = math_cw_enter();
    double r;

    __asm__ __volatile__(
        "fldl %[x]\n\t"                 /* st0 = x */
        "fldl2e\n\t"                    /* st0 = log2(e), st1 = x */
        "fmulp %%st, %%st(1)\n\t"       /* st0 = y = x*log2(e) */
        "fld %%st(0)\n\t"               /* 复制 y */
        "frndint\n\t"                   /* st0 = n = round(y) */
        "fxch %%st(1)\n\t"              /* st0 = y, st1 = n */
        "fsub %%st(1), %%st(0)\n\t"     /* st0 = f = y - n */
        "f2xm1\n\t"                     /* st0 = 2^f - 1 */
        "fld1\n\t"
        "faddp %%st, %%st(1)\n\t"       /* st0 = 2^f */
        "fscale\n\t"                    /* st0 = 2^f * 2^n */
        "fxch %%st(1)\n\t"              /* st0 = n, st1 = 结果 */
        "fstp %%st(0)\n\t"              /* 弹出 n */
        "fstpl %[r]\n\t"
        : [r] "=m"(r)
        : [x] "m"(x)
        : MATH_X87_CLOBBERS
    );
    math_cw_set(cw);
    return r;
}

/* exp(a - ln2) = e^a / 2，给 sinh/cosh 的 a >= 30 分支用。
 * 关键：a - ln2 必须在 x87 扩展精度里做，不能在 C 里先算 double 的 a - ln2：
 * a 大时 a 的 ulp 可达 1e-13，先舍入到 double 会让结果相对误差到 1e-13
 * （几百 ulp）；在扩展精度里减完再乘 log2e，误差回到 ~1e-18。
 * 内联汇编的操作数顺序（实测，别凭注释猜）：
 *   AT&T 的 "fsubp %st, %st(1)" 是 st0 = st0 - st1 然后弹出（结果在 st0），
 *   所以必须先压 ln2、再压 a（st0 = a, st1 = ln2），得到 a - ln2；
 *   若先压 a 再压 ln2，得到的是 ln2 - a（sinh(30) 会变成 ~1e-13，踩过）。
 * 其余 2^t 的步骤与 x87_exp 相同。 */
static __attribute__((noinline)) double x87_exp_minus_ln2(double a)
{
    uint16_t cw = math_cw_enter();
    double r;

    __asm__ __volatile__(
        "fldln2\n\t"                    /* st0 = ln2 */
        "fldl %[a]\n\t"                 /* st0 = a, st1 = ln2 */
        "fsubp %%st, %%st(1)\n\t"       /* st0 = st0 - st1 = a - ln2（并弹出） */
        "fldl2e\n\t"                    /* st0 = log2(e), st1 = a-ln2 */
        "fmulp %%st, %%st(1)\n\t"       /* st0 = t = (a-ln2)*log2(e) */
        "fld %%st(0)\n\t"
        "frndint\n\t"                   /* st0 = n */
        "fxch %%st(1)\n\t"              /* st0 = t, st1 = n */
        "fsub %%st(1), %%st(0)\n\t"     /* st0 = f = t - n */
        "f2xm1\n\t"
        "fld1\n\t"
        "faddp %%st, %%st(1)\n\t"       /* st0 = 2^f */
        "fscale\n\t"                    /* st0 = 2^f * 2^n */
        "fxch %%st(1)\n\t"
        "fstp %%st(0)\n\t"
        "fstpl %[r]\n\t"
        : [r] "=m"(r)
        : [a] "m"(a)
        : MATH_X87_CLOBBERS
    );
    math_cw_set(cw);
    return r;
}

/* exp(x) - 1，只在 |x*log2(e)| <= 1 的小参数分支使用：直接 f2xm1，
 * 不经过 exp(x)-1 的相减，避免小 x 时的有效位丢失。 */
static __attribute__((noinline)) double x87_expm1(double x)
{
    uint16_t cw = math_cw_enter();
    double r;

    __asm__ __volatile__(
        "fldl %[x]\n\t"
        "fldl2e\n\t"
        "fmulp %%st, %%st(1)\n\t"       /* y = x*log2(e)，|y| <= 1 */
        "f2xm1\n\t"                     /* 2^y - 1 = e^x - 1 */
        "fstpl %[r]\n\t"
        : [r] "=m"(r)
        : [x] "m"(x)
        : MATH_X87_CLOBBERS
    );
    math_cw_set(cw);
    return r;
}

/* 自然对数：ln(x) = ln2 * log2(x)。
 * x 在 1 附近（0.75 < x < 1.25）时用 fyl2xp1 算 ln(1+t)，t = x - 1 是精确的
 * （Sterbenz），fyl2xp1 专为 |t| < 1-sqrt(2)/2 ≈ 0.2929 设计，避免 log2(x) 的
 * 相对误差；其余范围直接用 fyl2x。调用前 log() 已排除 x<=0、Inf、NaN。 */
static __attribute__((noinline)) double x87_log(double x)
{
    uint16_t cw = math_cw_enter();
    double r;

    if (x > 0.75 && x < 1.25) {
        double t = x - 1.0;

        __asm__ __volatile__(
            "fldln2\n\t"                /* st0 = ln2 */
            "fldl %[t]\n\t"             /* st0 = t, st1 = ln2 */
            "fyl2xp1\n\t"               /* st0 = ln2 * log2(1+t) */
            "fstpl %[r]\n\t"
            : [r] "=m"(r)
            : [t] "m"(t)
            : MATH_X87_CLOBBERS
        );
    } else {
        __asm__ __volatile__(
            "fldln2\n\t"
            "fldl %[x]\n\t"
            "fyl2x\n\t"                 /* st0 = ln2 * log2(x) */
            "fstpl %[r]\n\t"
            : [r] "=m"(r)
            : [x] "m"(x)
            : MATH_X87_CLOBBERS
        );
    }
    math_cw_set(cw);
    return r;
}

/* 常用对数：log10(x) = log10(2) * log2(x)；1 附近同样走 fyl2xp1。 */
static __attribute__((noinline)) double x87_log10(double x)
{
    uint16_t cw = math_cw_enter();
    double r;

    if (x > 0.75 && x < 1.25) {
        double t = x - 1.0;

        __asm__ __volatile__(
            "fldlg2\n\t"                /* st0 = log10(2) */
            "fldl %[t]\n\t"
            "fyl2xp1\n\t"               /* log10(2) * log2(1+t) = log10(x) */
            "fstpl %[r]\n\t"
            : [r] "=m"(r)
            : [t] "m"(t)
            : MATH_X87_CLOBBERS
        );
    } else {
        __asm__ __volatile__(
            "fldlg2\n\t"
            "fldl %[x]\n\t"
            "fyl2x\n\t"                 /* log10(2) * log2(x) = log10(x) */
            "fstpl %[r]\n\t"
            : [r] "=m"(r)
            : [x] "m"(x)
            : MATH_X87_CLOBBERS
        );
    }
    math_cw_set(cw);
    return r;
}

/* 正底数幂：pow(x, y) = 2^(y * log2(x))。
 * 先 fyl2x 在 80 位扩展精度里直接算 t = y*log2(x)（避免把 log 和乘积分别
 * 舍入到 double 再 exp 的两次精度损失），再按 x87_exp 的方法算 2^t：
 * frndint 取 n、f2xm1 算 2^f、fscale 乘 2^n。t 很大时 fscale 直接给 0/Inf。
 * 调用前 pow() 已保证 x>0 且有限，y 有限非零。 */
static __attribute__((noinline)) double x87_pow_positive(double x, double y)
{
    uint16_t cw = math_cw_enter();
    double r;

    __asm__ __volatile__(
        "fldl %[y]\n\t"                 /* st0 = y */
        "fldl %[x]\n\t"                 /* st0 = x, st1 = y */
        "fyl2x\n\t"                     /* st0 = t = y * log2(x) */
        "fld %%st(0)\n\t"
        "frndint\n\t"                   /* st0 = n = round(t) */
        "fxch %%st(1)\n\t"              /* st0 = t, st1 = n */
        "fsub %%st(1), %%st(0)\n\t"     /* st0 = f = t - n */
        "f2xm1\n\t"                     /* st0 = 2^f - 1 */
        "fld1\n\t"
        "faddp %%st, %%st(1)\n\t"       /* st0 = 2^f */
        "fscale\n\t"                    /* st0 = 2^f * 2^n */
        "fxch %%st(1)\n\t"
        "fstp %%st(0)\n\t"
        "fstpl %[r]\n\t"
        : [r] "=m"(r)
        : [x] "m"(x), [y] "m"(y)
        : MATH_X87_CLOBBERS
    );
    math_cw_set(cw);
    return r;
}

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
static __attribute__((noinline)) double x87_reduce_2pi(double x)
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

static __attribute__((noinline)) double x87_sin(double x)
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

static __attribute__((noinline)) double x87_cos(double x)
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
static __attribute__((noinline)) double x87_tan(double x)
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
static __attribute__((noinline)) double x87_atan2(double y, double x)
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

/* ======================================================================
 * 公开的 double 函数
 * ====================================================================== */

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

/* exp 核心：NaN -> NaN；x > 709.79 -> +Inf；x < -745.2 -> +0；
 * 其余走 x87_exp。阈值外不会调用到 fscale 的越界指数。 */
static double math_exp_core(double x)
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
