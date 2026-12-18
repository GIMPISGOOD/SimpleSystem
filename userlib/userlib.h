/* userlib.h — 用户程序的"最小 libc"
 *
 * 覆盖：字符串/内存、ctype、stdlib（atoi/strtol/rand/qsort/bsearch、calloc/realloc）、
 * 带缓冲的 FILE 流（含 stdin/stdout/stderr、fopen 六种模式、fseek/ungetc/setvbuf/
 * tmpfile/remove/rename）、printf/fprintf/snprintf/perror、malloc/free、exit/atexit/
 * abort、time/signal/math 的一部分。所有带 I/O 的部分都建立在内核的 `int 0x80`
 * 之上（见 kernel/include/syscall.h）。
 *
 * 分层：string.c / ctype.c / stdlib.c / format.c / errors.c / alloc.c / time*.c
 * 不碰系统调用，所以能在主机上跑单元测试（tools/unit_test.c 会把它们链接进去；
 * 其中 stdlib.c 的 strtol/strtoul 会写 errors.c 的全局 errno，所以单测链接时
 * 不能漏掉 errors.c）；printf.c、file*.c、malloc.c、process.c、timesys.c、
 * math*.c、signal.c 建立在 int 0x80 或 x87 之上，只能在 QEMU 里验。
 *
 * 阶段 26：新增标准头文件入口（<stdio.h>/<stdlib.h>/<string.h>/<ctype.h>/
 * <time.h>/<math.h>/<signal.h>/<stdint.h>/<stdbool.h>/<stdarg.h>/<setjmp.h>/
 * <assert.h>）。每个标准头都转到本文件，所以 `#include <stdio.h>` 与
 * `#include "userlib.h"` 看到的是同一套声明；旧程序不必改源码。
 *
 * 与 C 标准库的差异（有意为之）：
 *   - 内核错误码仍是负数（ULIB_ERR_*），但 `errno` 改为标准正数：系统调用
 *     包装层失败时把负内核码转成正 errno（见 errors.h / errno.h）；
 *   - FILE 来自一个 4 槽的静态池（stdin/stdout/stderr 是三个额外静态对象）；
 *   - printf 支持 %d %i %u %x %X %c %s %p %%，`l` 长度、宽度、`0`/`-` 填充；
 *     没有精度、浮点、%n；
 *   - 数学函数走 x87，定义域错误时返回 0（math*.c 不写 errno）；
 *   - 信号只有用户态的同步 raise()，没有异步信号投递；没有线程、fork/exec、socket。
 */
#ifndef USERLIB_H
#define USERLIB_H

#include "types.h"
#include "errors.h"
#include "errno.h"
#include "limits.h"
#include "stddef.h"
#include "stdarg.h"
#include "stdint.h"
#include "stdbool.h"
#include "setjmp.h"

/* ---- string.c（纯函数，主机侧有单元测试）---- */
void  *memset(void *dst, int value, size_t count);
void  *memcpy(void *dst, const void *src, size_t count);
void  *memmove(void *dst, const void *src, size_t count);
int    memcmp(const void *a, const void *b, size_t count);
void  *memchr(const void *memory, int ch, size_t count);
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
char  *strpbrk(const char *text, const char *accept);
size_t strspn(const char *text, const char *accept);
size_t strcspn(const char *text, const char *reject);
char  *strtok(char *text, const char *delimiters);
char  *strtok_r(char *text, const char *delimiters, char **save);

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
int iscntrl(int ch);
int isgraph(int ch);
int isblank(int ch);
int isascii(int ch);
int toascii(int ch);
int toupper(int ch);
int tolower(int ch);

/* ---- stdlib.c（不碰系统调用；strtol/strtoul 写 errors.c 的 errno）---- */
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
void  srand(unsigned int seed);
int   rand(void);
#define RAND_MAX 0x7FFF

/* ---- file*.c：带缓冲的文件流（file.c 池/打开，file_io/read/write/pos 分工）----
 *
 * FILE 来自 4 槽静态池（stdin/stdout/stderr 是另外三个静态对象）；
 * fopen 支持 "r"/"w"/"a"/"r+"/"w+"/"a+"（可带 'b'）；
 * fseek 走内核 SYS_SEEK，ungetc 只退一个字节；tmpfile 建在根目录
 * （TMPnnnn.TMP），没有 unlink-on-close——关闭后文件仍在，要用 remove() 删。 */
#ifndef EOF
#define EOF (-1)
#endif
#ifndef SEEK_SET
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif
#define _IOFBF 0
#define _IOLBF 1
#define _IONBF 2
#define BUFSIZ 512
#define FOPEN_MAX 4

typedef struct file FILE;
typedef long fpos_t;

extern FILE *stdin;
extern FILE *stdout;
extern FILE *stderr;

FILE  *fopen(const char *path, const char *mode);
int    fclose(FILE *file);
int    fflush(FILE *file);
int    fgetc(FILE *file);
int    fputc(int ch, FILE *file);
int    getc(FILE *file);
int    putc(int ch, FILE *file);
char  *fgets(char *buffer, int capacity, FILE *file);
int    fputs(const char *text, FILE *file);
size_t fread(void *destination, size_t size, size_t count, FILE *file);
size_t fwrite(const void *source, size_t size, size_t count, FILE *file);
long   ftell(FILE *file);
int    fseek(FILE *file, long offset, int whence);
void   rewind(FILE *file);
int    fgetpos(FILE *file, fpos_t *position);
int    fsetpos(FILE *file, const fpos_t *position);
int    ungetc(int ch, FILE *file);
int    feof(FILE *file);
int    ferror(FILE *file);
void   clearerr(FILE *file);
int    remove(const char *path);
int    rename(const char *old_path, const char *new_path);
FILE  *tmpfile(void);
int    setvbuf(FILE *file, char *buffer, int mode, size_t size);

/* ---- 键盘逐字符读（没有 stdin 的旧接口，保留）---- */
int    getchar(void);
int    gets(char *buffer, int capacity);

/* ---- printf.c / format.c ---- */
int printf(const char *format, ...);
int fprintf(FILE *file, const char *format, ...);
int vfprintf(FILE *file, const char *format, va_list args);
int puts(const char *text);
void putchar(int ch);
void perror(const char *text);

/* ---- process.c：退出与进程级杂物 ----
 * main 返回后由 crt0 调 exit()，会逆序执行 atexit 处理器并冲刷 stdio。 */
void exit(int status);            /* 不返回：atexit + fflush + SYS_EXIT */
void abort(void) __attribute__((noreturn));   /* 打一行 "abort" 再以 134 退出（不走 atexit） */
int  atexit(void (*handler)(void));
char *getenv(const char *name);   /* 没有环境变量：总是 NULL */
int  system(const char *command); /* 没有子 shell：非空命令返回 -1/ENOSYS */

/* 格式化到缓冲区：按 C 标准截断，返回值是"本应写多少"（不含 '\0'）。
 * 核心在 format.c，是纯函数，主机侧有单元测试。 */
int vsnprintf(char *buffer, size_t capacity, const char *format, va_list args);
int snprintf(char *buffer, size_t capacity, const char *format, ...);
int sprintf(char *buffer, const char *format, ...);

/* ---- malloc.c（建在 SYS_BRK 上；分配器 alloc.c 是纯函数，主机侧有单测）----
 * 阶段 27 起 >=128 KiB 的大块走匿名 mmap（失败时 errno=ENOMEM），小块仍走 brk 堆；
 * 堆上限由内核的 PROC_HEAP_LIMIT 决定，不再在用户侧写死 HEAP_LIMIT。 */
void *malloc(size_t size);
void *calloc(size_t count, size_t size);
void *realloc(void *pointer, size_t size);
void  free(void *pointer);
char *strdup(const char *text);

/* ---- mmap.c / sys/mman.h：匿名映射（常量宏在 sys/mman.h）---- */
void *mmap(void *address, size_t length, int prot, int flags);
int   munmap(void *address, size_t length);
int   mprotect(void *address, size_t length, int prot);

/* ---- time*.c / time.h：RTC 秒数与 PIT 节拍，日历换算按 UTC ---- */
typedef long time_t;
typedef long clock_t;
#define CLOCKS_PER_SEC 100

struct tm {
    int tm_sec;
    int tm_min;
    int tm_hour;
    int tm_mday;
    int tm_mon;      /* 0..11 */
    int tm_year;     /* 年份 - 1900 */
    int tm_wday;     /* 0 = 周日 */
    int tm_yday;     /* 0..365 */
    int tm_isdst;    /* 恒为 0：没有夏令时 */
};

time_t     time(time_t *result);
clock_t    clock(void);
double     difftime(time_t later, time_t earlier);
struct tm *gmtime(const time_t *value);
struct tm *localtime(const time_t *value);   /* 没有时区：等价 gmtime */
time_t     mktime(struct tm *value);
char      *asctime(const struct tm *value);
char      *ctime(const time_t *value);
size_t     strftime(char *buffer, size_t capacity, const char *format,
                    const struct tm *value);

/* ---- math*.c：x87 双精度，基本覆盖率（详见各函数注释） ---- */
#define HUGE_VAL (__builtin_huge_val())
#define INFINITY (__builtin_inff())
#define NAN      (__builtin_nanf(""))
#define M_PI     3.14159265358979323846
#define M_E      2.7182818284590452354

double fabs(double value);
double sqrt(double value);
double floor(double value);
double ceil(double value);
double trunc(double value);
double round(double value);
double fmod(double x, double y);
double modf(double value, double *integer);
double frexp(double value, int *exponent);
double ldexp(double value, int exponent);
double sin(double value);
double cos(double value);
double tan(double value);
double asin(double value);
double acos(double value);
double atan(double value);
double atan2(double y, double x);
double sinh(double value);
double cosh(double value);
double tanh(double value);
double exp(double value);
double log(double value);
double log10(double value);
double pow(double x, double y);
double hypot(double x, double y);
double fmin(double a, double b);
double fmax(double a, double b);

/* 单精度版本直接转 double 计算（x87 只有双精度/扩展精度） */
float fabsf(float value);
float sqrtf(float value);
float floorf(float value);
float ceilf(float value);
float fmodf(float x, float y);
float sinf(float value);
float cosf(float value);
float tanf(float value);
float expf(float value);
float logf(float value);
float powf(float x, float y);

/* ---- signal.h：只有同步 raise()，没有异步投递 ---- */
typedef int sig_atomic_t;
#define SIG_DFL ((void (*)(int))0)
#define SIG_IGN ((void (*)(int))1)
#define SIG_ERR ((void (*)(int))-1)
#define SIGINT  2
#define SIGILL  4
#define SIGABRT 6
#define SIGFPE  8
#define SIGSEGV 11
#define SIGTERM 15
void (*signal(int number, void (*handler)(int)))(int);
int raise(int number);

#endif /* USERLIB_H */
