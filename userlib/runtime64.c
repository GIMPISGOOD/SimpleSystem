/* runtime64.c — 编译器需要的 64 位运行时辅助函数（阶段 26，替代 libgcc）
 *
 * 32 位 i386 没有 64 位除法/取模指令，GCC 会把这些运算编译成对
 * __udivdi3/__umoddi3/__divdi3/__moddi3 的调用；整数与 double/float 的转换在
 * GCC 15 i386 上会内联成 x87 指令，但仍然把这些函数显式提供给编译器，避免
 * 换编译选项后缺符号。程序链接用 -nostdlib，不链 libgcc，所以符号由这里提供。
 *
 * 关键约束：这个文件在 i386 上编译时不能用 64 位除法/取模（会递归调用自己），
 * 所以除法核心只用 32 位整数对（hi, lo）做逐位长除法；公共入口里的 64 位
 * 移位/比较在 i386 上由 GCC 内联成寄存器操作（构建后用 nm -u 确认不引新符号）。
 */
#include "types.h"

/* ---- 32 位对（hi, lo）的辅助运算 ---- */

static void split_u64(uint64_t value, uint32_t *hi, uint32_t *lo)
{
    *hi = (uint32_t)(value >> 32);
    *lo = (uint32_t)value;
}

static uint64_t join_u64(uint32_t hi, uint32_t lo)
{
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}

static int u64_ge(uint32_t a_hi, uint32_t a_lo, uint32_t b_hi, uint32_t b_lo)
{
    return (a_hi > b_hi) || (a_hi == b_hi && a_lo >= b_lo);
}

static void u64_sub(uint32_t *a_hi, uint32_t *a_lo, uint32_t b_hi, uint32_t b_lo)
{
    uint32_t old_lo = *a_lo;

    *a_lo = old_lo - b_lo;
    *a_hi = *a_hi - b_hi - (old_lo < b_lo ? 1u : 0u);
}

static void u64_neg(uint32_t *hi, uint32_t *lo)
{
    uint32_t old_lo = *lo;

    *lo = 0u - old_lo;
    *hi = 0u - *hi - (old_lo != 0u ? 1u : 0u);
}

/* 无符号 64 位除法核心：逐位长除法，全部是 32 位运算。
 * 除数为 0 属于未定义行为（C 的 x/0、x%0 都是 UB）；这里不做特殊处理。 */
static void udivmod_parts(uint32_t n_hi, uint32_t n_lo,
                          uint32_t d_hi, uint32_t d_lo,
                          uint32_t *q_hi, uint32_t *q_lo,
                          uint32_t *r_hi, uint32_t *r_lo)
{
    uint32_t qh = 0, ql = 0, rh = 0, rl = 0;
    int bit;

    for (bit = 63; bit >= 0; bit--) {
        uint32_t next;

        if (bit >= 32) {
            next = (n_hi >> (bit - 32)) & 1u;
        } else {
            next = (n_lo >> bit) & 1u;
        }
        rh = (rh << 1) | (rl >> 31);
        rl = (rl << 1) | next;
        if (u64_ge(rh, rl, d_hi, d_lo)) {
            u64_sub(&rh, &rl, d_hi, d_lo);
            if (bit >= 32) {
                qh |= 1u << (bit - 32);
            } else {
                ql |= 1u << bit;
            }
        }
    }
    *q_hi = qh;
    *q_lo = ql;
    *r_hi = rh;
    *r_lo = rl;
}

/* ---- 无符号入口 ---- */

uint64_t __udivmoddi4(uint64_t num, uint64_t den, uint64_t *rem)
{
    uint32_t n_hi, n_lo, d_hi, d_lo;
    uint32_t q_hi, q_lo, r_hi, r_lo;

    split_u64(num, &n_hi, &n_lo);
    split_u64(den, &d_hi, &d_lo);
    udivmod_parts(n_hi, n_lo, d_hi, d_lo, &q_hi, &q_lo, &r_hi, &r_lo);
    if (rem != 0) {
        *rem = join_u64(r_hi, r_lo);
    }
    return join_u64(q_hi, q_lo);
}

uint64_t __udivdi3(uint64_t num, uint64_t den)
{
    return __udivmoddi4(num, den, 0);
}

uint64_t __umoddi3(uint64_t num, uint64_t den)
{
    uint64_t rem;

    (void)__udivmoddi4(num, den, &rem);
    return rem;
}

/* ---- 有符号入口（商向零截断，余数符号跟被除数，与 C 一致） ---- */

int64_t __divdi3(int64_t num, int64_t den)
{
    uint32_t n_hi, n_lo, d_hi, d_lo;
    uint32_t q_hi, q_lo, r_hi, r_lo;
    int num_negative, den_negative;

    split_u64((uint64_t)num, &n_hi, &n_lo);
    split_u64((uint64_t)den, &d_hi, &d_lo);
    num_negative = (n_hi & 0x80000000u) != 0;
    den_negative = (d_hi & 0x80000000u) != 0;
    if (num_negative) {
        u64_neg(&n_hi, &n_lo);
    }
    if (den_negative) {
        u64_neg(&d_hi, &d_lo);
    }
    udivmod_parts(n_hi, n_lo, d_hi, d_lo, &q_hi, &q_lo, &r_hi, &r_lo);
    if (num_negative != den_negative) {
        u64_neg(&q_hi, &q_lo);
    }
    return (int64_t)join_u64(q_hi, q_lo);
}

int64_t __moddi3(int64_t num, int64_t den)
{
    uint32_t n_hi, n_lo, d_hi, d_lo;
    uint32_t q_hi, q_lo, r_hi, r_lo;
    int num_negative, den_negative;

    split_u64((uint64_t)num, &n_hi, &n_lo);
    split_u64((uint64_t)den, &d_hi, &d_lo);
    num_negative = (n_hi & 0x80000000u) != 0;
    den_negative = (d_hi & 0x80000000u) != 0;
    if (num_negative) {
        u64_neg(&n_hi, &n_lo);
    }
    if (den_negative) {
        u64_neg(&d_hi, &d_lo);
    }
    udivmod_parts(n_hi, n_lo, d_hi, d_lo, &q_hi, &q_lo, &r_hi, &r_lo);
    if (num_negative) {
        u64_neg(&r_hi, &r_lo);
    }
    return (int64_t)join_u64(r_hi, r_lo);
}

/* ---- 整数 <-> 浮点转换（libgcc 的符号名；GCC 15 i386 会内联 x87，）
 *
 * 这里直接写 C 转换：在 -m32 -O2（x87）和主机 x86_64 上编译器都会内联成
 * 硬件指令，不会产生对自身的未定义引用（构建后 nm -u 无输出可验证）。
 * 超出目标范围/NaN 的转换是未定义行为，与 C 标准一致。 */

double __floatdidf(int64_t value)
{
    return (double)value;
}

double __floatundidf(uint64_t value)
{
    return (double)value;
}

float __floatdisf(int64_t value)
{
    return (float)value;
}

float __floatundisf(uint64_t value)
{
    return (float)value;
}

int64_t __fixdfdi(double value)
{
    return (int64_t)value;
}

uint64_t __fixunsdfdi(double value)
{
    return (uint64_t)value;
}

int64_t __fixsfdi(float value)
{
    return (int64_t)value;
}

uint64_t __fixunssfdi(float value)
{
    return (uint64_t)value;
}
