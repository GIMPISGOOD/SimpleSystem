/* stdarg.h — 可变参数（阶段 26）
 *
 * 直接用 GCC 的内建；这个头之前是 userlib.h 里的几行宏，现在抽成标准入口，
 * userlib.h 也 include 它。程序里可以写自己的可变参数函数。
 */
#ifndef USERLIB_STDARG_H
#define USERLIB_STDARG_H

typedef __builtin_va_list va_list;
#define va_start(ap, last) __builtin_va_start(ap, last)
#define va_arg(ap, type)   __builtin_va_arg(ap, type)
#define va_end(ap)         __builtin_va_end(ap)
#define va_copy(dst, src)  __builtin_va_copy(dst, src)

#endif /* USERLIB_STDARG_H */
