/* userlib.h — 用户程序的"最小 libc"
 *
 * 这里只有三样东西：字符串函数、printf、malloc。它们全部建立在内核的
 * `int 0x80` 之上（见 kernel/include/syscall.h），没有别的魔法。
 *
 * 约定与 C 标准库一致的部分：名字与签名。不一致的部分：
 *   - malloc 是 bump 分配器，free() 是空操作（堆只增不减）；
 *   - printf 只支持 %d %u %x %c %s %p %% 以及 0 填充的宽度（%04x）；
 *   - 没有 stdio 文件流：要读文件直接用 sys_open/sys_read/sys_close。
 */
#ifndef USERLIB_H
#define USERLIB_H

#include "types.h"

/* ---- string.c ---- */
void  *memset(void *dst, int value, size_t count);
void  *memcpy(void *dst, const void *src, size_t count);
int    memcmp(const void *a, const void *b, size_t count);
size_t strlen(const char *text);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t count);
char  *strcpy(char *dst, const char *src);

/* ---- printf.c ---- */
int printf(const char *format, ...);
int puts(const char *text);
void putchar(int ch);

/* ---- malloc.c ---- */
void *malloc(size_t size);
void  free(void *pointer);

#endif /* USERLIB_H */
