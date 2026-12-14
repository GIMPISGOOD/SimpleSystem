/* errors.c — errno 与 strerror（纯函数，主机侧有单元测试）
 *
 * 表里的说法按"最常见的那层含义"写（见 errors.h 关于数值冲突的说明）。
 */
#include "errors.h"
#include "userlib.h"

/* 内核返回的是负数，POSIX 的 errno 是正数。为了两边都能查，strerror 归一化符号。 */
int errno;

const char *strerror(int code)
{
    if (code < 0) {
        code = -code;
    }

    switch (code) {
    case 0:   return "success";

    /* 文件系统 -101..-111 */
    case 101: return "no such file or directory";
    case 102: return "is a directory";
    case 103: return "no space left on device";
    case 104: return "input/output error";
    case 105: return "invalid file name";
    case 106: return "filesystem not mounted";
    case 107: return "permission denied (read-only)";
    case 108: return "already exists";
    case 109: return "directory not empty";
    case 110: return "not a directory";
    case 111: return "directory is read-only";

    /* 系统调用 -201..-203 */
    case 201: return "invalid system call";
    case 202: return "bad buffer address";
    case 203: return "no free file handle";

    /* 进程与程序加载 -301..-304、-401 */
    case 301: return "process table full";
    case 302: return "out of memory";
    case 303: return "failed to load program";
    case 304: return "no free file handle";
    case 401: return "not a runnable program";

    /* libc 层 -501..-503 */
    case 501: return "invalid argument";
    case 502: return "result out of range";
    case 503: return "argument out of domain";

    default:  return "unknown error";
    }
}
