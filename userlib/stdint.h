/* stdint.h — 定宽整数与边界（阶段 26）
 *
 * 基础类型（int8_t..uint64_t、uintptr_t、size_t）来自内核的 types.h，这里补
 * 标准里额外的 typedef 和宏。本平台 int/long/指针都是 32 位，long long 是 64 位。
 */
#ifndef USERLIB_STDINT_H
#define USERLIB_STDINT_H

#include "types.h"

typedef signed int        intptr_t;
typedef int8_t            int_least8_t;
typedef int16_t           int_least16_t;
typedef int32_t           int_least32_t;
typedef int64_t           int_least64_t;
typedef uint8_t           uint_least8_t;
typedef uint16_t          uint_least16_t;
typedef uint32_t          uint_least32_t;
typedef uint64_t          uint_least64_t;
typedef int8_t            int_fast8_t;
typedef int16_t           int_fast16_t;
typedef int32_t           int_fast32_t;
typedef int64_t           int_fast64_t;
typedef uint8_t           uint_fast8_t;
typedef uint16_t          uint_fast16_t;
typedef uint32_t          uint_fast32_t;
typedef uint64_t          uint_fast64_t;
typedef int32_t           intmax_t;
typedef uint32_t          uintmax_t;

#define INT8_MIN    (-128)
#define INT8_MAX    127
#define UINT8_MAX   255
#define INT16_MIN   (-32768)
#define INT16_MAX   32767
#define UINT16_MAX  65535
#define INT32_MIN   (-2147483647 - 1)
#define INT32_MAX   2147483647
#define UINT32_MAX  4294967295u
#define INT64_MIN   (-9223372036854775807LL - 1)
#define INT64_MAX   9223372036854775807LL
#define UINT64_MAX  18446744073709551615ULL

#define INTPTR_MIN  INT32_MIN
#define INTPTR_MAX  INT32_MAX
#define UINTPTR_MAX UINT32_MAX
#define PTRDIFF_MIN INT32_MIN
#define PTRDIFF_MAX INT32_MAX
#define SIZE_MAX    UINT32_MAX
#define INTMAX_MIN  INT32_MIN
#define INTMAX_MAX  INT32_MAX
#define UINTMAX_MAX UINT32_MAX

#define INT8_C(value)   value
#define INT16_C(value)  value
#define INT32_C(value)  value
#define INT64_C(value)  value##LL
#define UINT8_C(value)  value
#define UINT16_C(value) value
#define UINT32_C(value) value##u
#define UINT64_C(value) value##ULL
#define INTMAX_C(value)  INT32_C(value)
#define UINTMAX_C(value) UINT32_C(value)

#endif /* USERLIB_STDINT_H */
