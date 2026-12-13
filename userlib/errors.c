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
    case 0:  return "success";
    case 1:  return "no such file or directory";
    case 2:  return "is a directory (or bad buffer address)";
    case 3:  return "no space left (or no free file handle)";
    case 4:  return "input/output error";
    case 5:  return "invalid name";
    case 6:  return "not mounted";
    case 7:  return "permission denied (read-only)";
    case 8:  return "already exists";
    case 9:  return "directory not empty";
    case 10: return "not a directory";
    case 20: return "not a runnable program";
    default: return "unknown error";
    }
}
