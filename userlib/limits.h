/* limits.h — 数值边界（没有 <limits.h>，这是用户侧的替代）
 *
 * 只列这个平台真正用得到的：32 位 int/long、8 位 char。
 */
#ifndef USERLIB_LIMITS_H
#define USERLIB_LIMITS_H

#define CHAR_BIT   8
#define SCHAR_MIN  (-128)
#define SCHAR_MAX  127
#define UCHAR_MAX  255

#define SHRT_MIN   (-32768)
#define SHRT_MAX   32767
#define USHRT_MAX  65535

#define INT_MIN    (-2147483647 - 1)
#define INT_MAX    2147483647
#define UINT_MAX   4294967295u

#define LONG_MIN   INT_MIN
#define LONG_MAX   INT_MAX
#define ULONG_MAX  UINT_MAX

#define LLONG_MIN  (-9223372036854775807LL - 1)
#define LLONG_MAX  9223372036854775807LL
#define ULLONG_MAX 18446744073709551615ULL

/* 本项目的路径/名字上限（与内核 FS_PATH_MAX / FS_NAME_MAX 一致） */
#define PATH_MAX   512
#define NAME_MAX   256

#endif /* USERLIB_LIMITS_H */
