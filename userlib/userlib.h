/* userlib.h — 用户程序的"最小 libc"
 *
 * 覆盖：字符串、ctype、stdlib（atoi/strtol/qsort/bsearch）、带缓冲的 FILE 流、
 * printf/snprintf、malloc/free/strdup、exit/abort、getchar/gets。所有带 I/O 的
 * 部分都建立在内核的 `int 0x80` 之上（见 kernel/include/syscall.h）。
 *
 * 分层：string.c / ctype.c / stdlib.c / format.c / errors.c / alloc.c 是**纯函数**
 * （不碰系统调用），所以能在主机上跑单元测试（tools/unit_test.c 会把它们链接
 * 进去）；printf.c、file.c、malloc.c、process.c 建立在 int 0x80 之上，只能在
 * QEMU 里验。
 *
 * 与 C 标准库的差异（有意为之）：
 *   - 没有 fseek/rewind（内核没有 SEEK），只有 ftell；FILE 来自 4 槽静态池；
 *   - 没有 stdin 这个 FILE*：键盘用 getchar()/gets()；stdout/stderr 是控制台流；
 *   - printf 支持 %d %i %u %x %X %c %s %p %% ，以及 `l` 长度、宽度、`0`/`-` 填充；
 *   - 没有 errno 变量：系统调用直接返回负数错误码，用 strerror() 转文案。
 */
#ifndef USERLIB_H
#define USERLIB_H

#include "types.h"
#include "errors.h"
#include "limits.h"
#include "stddef.h"

/* 没有 <stdarg.h>：直接用编译器的内建类型。这样程序里也能写自己的可变参数函数。 */
typedef __builtin_va_list va_list;
#define va_start(ap, last) __builtin_va_start(ap, last)
#define va_arg(ap, type)   __builtin_va_arg(ap, type)
#define va_end(ap)         __builtin_va_end(ap)

/* ---- string.c（纯函数，主机侧有单元测试）---- */
void  *memset(void *dst, int value, size_t count);
void  *memcpy(void *dst, const void *src, size_t count);
int    memcmp(const void *a, const void *b, size_t count);
size_t strlen(const char *text);
size_t strnlen(const char *text, size_t limit);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t count);
int    strcasecmp(const char *a, const char *b);
int    strncasecmp(const char *a, const char *b, size_t count);
char  *strcpy(char *dst, const char *src);
char  *strncpy(char *dst, const char *src, size_t count);
char  *strcat(char *dst, const char *src);
char  *strncat(char *dst, const char *src, size_t count);
char  *strchr(const char *text, int ch);
char  *strrchr(const char *text, int ch);
char  *strstr(const char *text, const char *needle);
char  *strtok(char *text, const char *delimiters);

/* ---- ctype.c（纯函数）---- */
int isdigit(int ch);
int isxdigit(int ch);
int isspace(int ch);
int isalpha(int ch);
int isalnum(int ch);
int isupper(int ch);
int islower(int ch);
int isprint(int ch);
int ispunct(int ch);
int toupper(int ch);
int tolower(int ch);

/* ---- stdlib.c（纯函数）---- */
int   abs(int value);
long  labs(long value);
int   atoi(const char *text);
long  atol(const char *text);
long  strtol(const char *text, char **end, int base);
unsigned long strtoul(const char *text, char **end, int base);
void  qsort(void *base, size_t count, size_t size,
            int (*compare)(const void *, const void *));
void *bsearch(const void *key, const void *base, size_t count, size_t size,
              int (*compare)(const void *, const void *));

/* ---- file.c：带缓冲的文件流 ----
 *
 * 没有 fseek（内核没有 SEEK），只有 ftell；FILE 来自 4 槽静态池；
 * stdin 还没有（键盘还不是 fd）；stdout/stderr 是控制台流（行缓冲）。 */
#ifndef EOF
#define EOF (-1)
#endif

typedef struct file FILE;

extern FILE *stdout;
extern FILE *stderr;

FILE  *fopen(const char *path, const char *mode);   /* mode: "r" 或 "w" */
int    fclose(FILE *file);
int    fflush(FILE *file);
int    fgetc(FILE *file);
int    fputc(int ch, FILE *file);
char  *fgets(char *buffer, int capacity, FILE *file);
int    fputs(const char *text, FILE *file);
size_t fread(void *destination, size_t size, size_t count, FILE *file);
size_t fwrite(const void *source, size_t size, size_t count, FILE *file);
long   ftell(FILE *file);

/* ---- stdin：逐字符读键盘（内核会回显）---- */
int    getchar(void);
int    gets(char *buffer, int capacity);
int    feof(FILE *file);
int    ferror(FILE *file);

/* ---- printf.c / format.c ---- */
int printf(const char *format, ...);
int puts(const char *text);
void putchar(int ch);

/* ---- process.c：中途退出 ----
 * 正常路径由 crt0 用 main 的返回值收尾；这两个是给错误分支用的。 */
void exit(int status);            /* 不返回：调 SYS_EXIT */
void abort(void);                 /* 打一行 "abort" 再以 134 退出 */

/* 格式化到缓冲区：按 C 标准截断，返回值是"本应写多少"（不含 '\0'）。
 * 核心在 format.c，是纯函数，主机侧有单元测试。 */
int vsnprintf(char *buffer, size_t capacity, const char *format, va_list args);
int snprintf(char *buffer, size_t capacity, const char *format, ...);
int sprintf(char *buffer, const char *format, ...);

/* ---- malloc.c（建在 SYS_BRK 上；分配器内核 alloc.c 是纯函数，主机侧有单测）---- */
void *malloc(size_t size);
void  free(void *pointer);
char *strdup(const char *text);

#endif /* USERLIB_H */
