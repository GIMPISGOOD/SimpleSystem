/* errors.h — 内核错误码在用户侧的镜像 + strerror
 *
 * 内核的错误码全是负数（见 kernel/include/fat16.h、syscall.h、proc.h），
 * 系统调用直接把那个负数返回给用户程序。这里做两件事：
 *
 *   1. 用 ULIB_ERR_* 的名字把它们复制一份，程序里可以 if (result == ULIB_ERR_NOT_FOUND)；
 *   2. strerror(code) 把码翻成一句话，负号可有可无（errno 里存的就是负数）。
 *
 * **数值冲突是内核现有的设计**：-1 同时是 FS_ERR_NOT_FOUND、SYS_ERR_INVALID 和
 * PROC_ERR_SLOT，-2 同时是 FS_ERR_IS_DIR 和 SYS_ERR_FAULT…… 所以 strerror 只能按
 * "最常见的那层含义"给一句话，打印前请结合上下文。真要把这些拆开，得先重排内核
 * 的错误码空间（每个模块一个百位段），那是另一件事。
 *
 * 名字加 ULIB_ 前缀是为了能在主机侧单测里和内核头文件对拍
 * （tools/unit_test.c: check(ULIB_ERR_NOT_FOUND == FS_ERR_NOT_FOUND)）——
 * 内核改了数值忘了同步，构建就会失败。
 */
#ifndef USERLIB_ERRORS_H
#define USERLIB_ERRORS_H

/* ---- 文件系统层（kernel/include/fat16.h）---- */
#define ULIB_ERR_NOT_FOUND   (-1)
#define ULIB_ERR_IS_DIR      (-2)
#define ULIB_ERR_NO_SPACE    (-3)
#define ULIB_ERR_IO          (-4)
#define ULIB_ERR_BAD_NAME    (-5)
#define ULIB_ERR_NOT_MOUNTED (-6)
#define ULIB_ERR_ACCESS      (-7)
#define ULIB_ERR_EXISTS      (-8)
#define ULIB_ERR_NOT_EMPTY   (-9)
#define ULIB_ERR_NOT_DIR     (-10)

/* ---- 系统调用层（kernel/include/syscall.h）---- */
#define ULIB_ERR_INVALID     (-1)
#define ULIB_ERR_FAULT       (-2)
#define ULIB_ERR_NO_FD       (-3)

/* ---- 进程/程序加载（proc.h、loader.h）---- */
#define ULIB_ERR_NO_SLOT     (-1)
#define ULIB_ERR_NO_MEMORY   (-2)
#define ULIB_ERR_LOAD        (-3)
#define ULIB_ERR_FORMAT      (-20)

/* 最近一次失败的系统调用留下的码（负数；成功时不动它）。 */
extern int errno;

/* 把错误码翻成一句话；不认识的码返回 "unknown error"。负号可有可无。 */
const char *strerror(int code);

#endif /* USERLIB_ERRORS_H */
