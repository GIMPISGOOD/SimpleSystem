/* string.h — 最小字符串/内存函数（无 libc）
 *
 * 内核是 freestanding 环境，不链接任何库，这些函数由 lib/string.c 自己实现。
 * memset/memcpy 的符号名不能改：GCC 生成的代码有时会直接调用它们。
 */
#ifndef KERNEL_STRING_H
#define KERNEL_STRING_H

#include "types.h"

void  *memset(void *dst, int value, size_t count);
void  *memcpy(void *dst, const void *src, size_t count);
int    memcmp(const void *a, const void *b, size_t count);

size_t strlen(const char *s);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t count);
int    strcasecmp(const char *a, const char *b);   /* 忽略大小写比较 */
char  *strchr(const char *s, int c);               /* 找不到返回 NULL */

#endif /* KERNEL_STRING_H */
