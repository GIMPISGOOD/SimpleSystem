/* math_x87.c — x87 算术原语：开方、取整、fprem、fscale、exp/log/pow
 *
 * 每个 helper 进入时保存控制字并切到默认 0x037F，退出恢复。设计与精度说明
 * 见 math_internal.h；三角函数原语在 math_x87_trig.c。
 */
#include "math_internal.h"

/* 平方根：fsqrt。调用前已由 sqrt() 排除负非零输入。 */
__attribute__((noinline)) double x87_sqrt(double x)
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
__attribute__((noinline)) double x87_rndint(double x, uint16_t rc)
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
__attribute__((noinline)) double x87_fprem(double x, double y)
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
__attribute__((noinline)) double x87_ldexp(double x, int exponent)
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
__attribute__((noinline)) double x87_exp(double x)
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
__attribute__((noinline)) double x87_exp_minus_ln2(double a)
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
__attribute__((noinline)) double x87_expm1(double x)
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
__attribute__((noinline)) double x87_log(double x)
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
__attribute__((noinline)) double x87_log10(double x)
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
__attribute__((noinline)) double x87_pow_positive(double x, double y)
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
