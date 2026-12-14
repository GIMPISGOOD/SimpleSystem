/* errors.h — 内核错误码在用户侧的镜像 + strerror
 *
 * 内核的错误码全是负数（见 kernel/include/fat16.h、syscall.h、proc.h），
 * 系统调用直接把那个负数返回给用户程序。这里做两件事：
 *
 *   1. 用 ULIB_ERR_* 的名字把它们复制一份，程序里可以 if (result == ULIB_ERR_NOT_FOUND)；
 *   2. strerror(code) 把码翻成一句话，负号可有可无（errno 里存的就是负数）。
 *
 * 内核的错误码按模块分段，互不重叠（阶段 16 重排过）：
 *   文件系统 -101..-111、系统调用 -201..-203、进程 -301..-304、程序加载 -401。
 * 所以 strerror 可以无歧义地翻译——以前 -1 同时是 NOT_FOUND / SYS_ERR_INVALID /
 * PROC_ERR_SLOT，同一个数字三种含义。
 *
 * 名字加 ULIB_ 前缀是为了能在主机侧单测里和内核头文件对拍
 * （tools/unit_test.c: check(ULIB_ERR_NOT_FOUND == FS_ERR_NOT_FOUND)）——
 * 内核改了数值忘了同步，构建就会失败。
 */
#ifndef USERLIB_ERRORS_H
#define USERLIB_ERRORS_H

/* ---- 文件系统层（kernel/include/fat16.h）：-101..-111 ---- */
#define ULIB_ERR_NOT_FOUND   (-101)
#define ULIB_ERR_IS_DIR      (-102)
#define ULIB_ERR_NO_SPACE    (-103)
#define ULIB_ERR_IO          (-104)
#define ULIB_ERR_BAD_NAME    (-105)
#define ULIB_ERR_NOT_MOUNTED (-106)
#define ULIB_ERR_ACCESS      (-107)
#define ULIB_ERR_EXISTS      (-108)
#define ULIB_ERR_NOT_EMPTY   (-109)
#define ULIB_ERR_NOT_DIR     (-110)
#define ULIB_ERR_READONLY_DIR (-111)

/* ---- 系统调用层（kernel/include/syscall.h）：-201..-203 ---- */
#define ULIB_ERR_INVALID     (-201)
#define ULIB_ERR_FAULT       (-202)
#define ULIB_ERR_NO_FD       (-203)

/* ---- 进程 / 程序加载（proc.h、loader.h）：-301..-304、-401 ---- */
#define ULIB_ERR_NO_SLOT     (-301)
#define ULIB_ERR_NO_MEMORY   (-302)
#define ULIB_ERR_LOAD        (-303)
#define ULIB_ERR_PROC_NO_FD  (-304)
#define ULIB_ERR_FORMAT      (-401)

/* ---- libc 自己产生的错误（userlib）：-501..-503 ---- */
#define ULIB_ERR_INVAL       (-501)     /* EINVAL：参数不合法 */
#define ULIB_ERR_RANGE       (-502)     /* ERANGE：结果超出范围 */
#define ULIB_ERR_DOMAIN      (-503)     /* EDOM：数学定义域错误 */

/* 最近一次失败的系统调用留下的码（负数；成功时不动它）。 */
extern int errno;

/* 把错误码翻成一句话；不认识的码返回 "unknown error"。负号可有可无。 */
const char *strerror(int code);

#endif /* USERLIB_ERRORS_H */
