/* stddef.h — 只是把内核的 types.h 转出来（没有真正的 <stddef.h>）
 *
 * 存在的意义是让程序可以写 #include "stddef.h" 拿到 size_t/NULL/offsetof，
 * 而不是必须知道本项目用 types.h 这个名字。
 */
#ifndef USERLIB_STDDEF_H
#define USERLIB_STDDEF_H

#include "types.h"

#ifndef NULL
#define NULL ((void *)0)
#endif

typedef int ptrdiff_t;

#define offsetof(type, member) __builtin_offsetof(type, member)

#endif /* USERLIB_STDDEF_H */
