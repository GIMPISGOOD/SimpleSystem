/* errors.h — 内核负错误码的用户侧镜像 + 与标准 errno 的转换
 *
 * 内核的错误码全是负数（见 kernel/include/fat16.h、syscall.h、proc.h），
 * 系统调用直接把那个负数返回给用户程序。这里做三件事：
 *
 *   1. 用 ULIB_ERR_* 的名字把它们复制一份，程序里需要时可以直接比较系统调用
 *      返回值；它们是内核 ABI，保持负数不变。
 *   2. 提供"负内核码 → 正标准 errno"的统一转换。用户侧包装层（sys_*）在调用
 *      失败时调用 errno_set_kernel() 写入 errno；正规 errno 是 errno.h 里的正数。
 *   3. strerror(code) 把正 errno 或负内核码翻成一句话（负号只是兼容入口）。
 *
 * 内核的错误码按模块分段，互不重叠（阶段 16 重排过）：
 *   文件系统 -101..-111、系统调用 -201..-203、进程 -301..-304、程序加载 -401。
 * 所以转换表可以无歧义地翻译——以前 -1 同时是 NOT_FOUND / SYS_ERR_INVALID /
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

/* 最近一次失败留下的标准正 errno（成功时不动它）。 */
extern int errno;

/* 负的内核码 → 标准正 errno；不认识（或不是负数）返回 0。 */
int ulib_errno_from_kernel(int code);

/* 标准正 errno → 负的内核码；没有对应内核码返回 0。
 * 注意 ENOEXEC 同时对应 ULIB_ERR_LOAD 与 ULIB_ERR_FORMAT，这里取 FORMAT。 */
int ulib_kernel_from_errno(int code);

/* 系统调用包装层用：code < 0 时把转换后的正 errno 写进 errno，
 * 没有对应内核码的负值按 EIO 兜底；code >= 0 时什么都不做。 */
void errno_set_kernel(int code);

/* 把错误码翻成一句话：正数按 errno，负数按内核码；不认识的返回 "unknown error"。 */
const char *strerror(int code);

#endif /* USERLIB_ERRORS_H */
