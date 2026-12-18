/* errors.c — errno、内核码/标准 errno 转换与 strerror（纯函数，主机侧有单测）
 *
 * 标准 errno 是正数；内核错误码（ULIB_ERR_*）是内核 ABI，保持负数。所有跨界
 * 转换都走 ulib_errno_from_kernel()/ulib_kernel_from_errno()，不要在别处另写表。
 */
#include "errors.h"
#include "errno.h"
#include "userlib.h"

int errno;

/* 负内核码 → 标准正 errno；不认识返回 0。 */
int ulib_errno_from_kernel(int code)
{
    switch (code) {
    case ULIB_ERR_NOT_FOUND:   return ENOENT;
    case ULIB_ERR_IS_DIR:      return EISDIR;
    case ULIB_ERR_NO_SPACE:    return ENOSPC;
    case ULIB_ERR_IO:          return EIO;
    case ULIB_ERR_BAD_NAME:    return ENAMETOOLONG;
    case ULIB_ERR_NOT_MOUNTED: return ENODEV;
    case ULIB_ERR_ACCESS:      return EACCES;
    case ULIB_ERR_EXISTS:      return EEXIST;
    case ULIB_ERR_NOT_EMPTY:   return ENOTEMPTY;
    case ULIB_ERR_NOT_DIR:     return ENOTDIR;
    case ULIB_ERR_READONLY_DIR: return EROFS;

    case ULIB_ERR_INVALID:     return ENOSYS;
    case ULIB_ERR_FAULT:       return EFAULT;
    case ULIB_ERR_NO_FD:       return EMFILE;

    case ULIB_ERR_NO_SLOT:     return EAGAIN;
    case ULIB_ERR_NO_MEMORY:   return ENOMEM;
    case ULIB_ERR_LOAD:        return ENOEXEC;
    case ULIB_ERR_PROC_NO_FD:  return EBADF;
    case ULIB_ERR_FORMAT:      return ENOEXEC;

    case ULIB_ERR_INVAL:       return EINVAL;
    case ULIB_ERR_RANGE:       return ERANGE;
    case ULIB_ERR_DOMAIN:      return EDOM;
    default:                   return 0;
    }
}

/* 标准正 errno → 负内核码；没有对应内核码返回 0。 */
int ulib_kernel_from_errno(int code)
{
    switch (code) {
    case ENOENT:       return ULIB_ERR_NOT_FOUND;
    case EISDIR:       return ULIB_ERR_IS_DIR;
    case ENOSPC:       return ULIB_ERR_NO_SPACE;
    case EIO:          return ULIB_ERR_IO;
    case ENAMETOOLONG: return ULIB_ERR_BAD_NAME;
    case ENODEV:       return ULIB_ERR_NOT_MOUNTED;
    case EACCES:       return ULIB_ERR_ACCESS;
    case EEXIST:       return ULIB_ERR_EXISTS;
    case ENOTEMPTY:    return ULIB_ERR_NOT_EMPTY;
    case ENOTDIR:      return ULIB_ERR_NOT_DIR;
    case EROFS:        return ULIB_ERR_READONLY_DIR;

    case ENOSYS:       return ULIB_ERR_INVALID;
    case EFAULT:       return ULIB_ERR_FAULT;
    case EMFILE:       return ULIB_ERR_NO_FD;

    case EAGAIN:       return ULIB_ERR_NO_SLOT;
    case ENOMEM:       return ULIB_ERR_NO_MEMORY;
    case EBADF:        return ULIB_ERR_PROC_NO_FD;
    case ENOEXEC:      return ULIB_ERR_FORMAT;

    case EINVAL:       return ULIB_ERR_INVAL;
    case ERANGE:       return ULIB_ERR_RANGE;
    case EDOM:         return ULIB_ERR_DOMAIN;
    default:           return 0;
    }
}

void errno_set_kernel(int code)
{
    int value;

    if (code >= 0) {
        return;
    }
    value = ulib_errno_from_kernel(code);
    errno = (value != 0) ? value : EIO;
}

/* 正 errno 的文案；旧内核码的文案通过上面的转换共用同一句。 */
static const char *errno_text(int code)
{
    switch (code) {
    case 0:              return "success";
    case EPERM:          return "operation not permitted";
    case ENOENT:         return "no such file or directory";
    case ESRCH:          return "no such process";
    case EINTR:          return "interrupted system call";
    case EIO:            return "input/output error";
    case ENXIO:          return "no such device or address";
    case E2BIG:          return "argument list too long";
    case ENOEXEC:        return "not a runnable program";
    case EBADF:          return "bad file descriptor";
    case ECHILD:         return "no child processes";
    case EAGAIN:         return "resource temporarily unavailable";
    case ENOMEM:         return "out of memory";
    case EACCES:         return "permission denied (read-only)";
    case EFAULT:         return "bad buffer address";
    case EBUSY:          return "device or resource busy";
    case EEXIST:         return "already exists";
    case EXDEV:          return "invalid cross-device link";
    case ENODEV:         return "filesystem not mounted";
    case ENOTDIR:        return "not a directory";
    case EISDIR:         return "is a directory";
    case EINVAL:         return "invalid argument";
    case ENFILE:         return "too many open files in system";
    case EMFILE:         return "no free file handle";
    case ENOTTY:         return "not a terminal";
    case EFBIG:          return "file too large";
    case ENOSPC:         return "no space left on device";
    case ESPIPE:         return "illegal seek";
    case EROFS:          return "directory is read-only";
    case EPIPE:          return "broken pipe";
    case EDOM:           return "argument out of domain";
    case ERANGE:         return "result out of range";
    case EDEADLK:        return "resource deadlock avoided";
    case ENAMETOOLONG:   return "invalid file name";
    case ENOSYS:         return "invalid system call";
    case ENOTEMPTY:      return "directory not empty";
    case ELOOP:          return "too many symbolic links";
    case EPROTO:         return "protocol error";
    case EBADMSG:        return "bad message";
    case EOVERFLOW:      return "value too large for defined data type";
    case EILSEQ:         return "illegal byte sequence";
    case ENOTSOCK:       return "socket operation on non-socket";
    case EMSGSIZE:       return "message too long";
    case EOPNOTSUPP:     return "operation not supported";
    case EAFNOSUPPORT:   return "address family not supported";
    case EADDRINUSE:     return "address already in use";
    case EADDRNOTAVAIL:  return "cannot assign requested address";
    case ENETDOWN:       return "network is down";
    case ENETUNREACH:    return "network is unreachable";
    case ECONNABORTED:   return "software caused connection abort";
    case ECONNRESET:     return "connection reset by peer";
    case ENOBUFS:        return "no buffer space available";
    case EISCONN:        return "transport endpoint is already connected";
    case ENOTCONN:       return "transport endpoint is not connected";
    case ETIMEDOUT:      return "connection timed out";
    case ECONNREFUSED:   return "connection refused";
    case EALREADY:       return "operation already in progress";
    case EINPROGRESS:    return "operation now in progress";
    case ECANCELED:      return "operation canceled";
    default:             return "unknown error";
    }
}

const char *strerror(int code)
{
    if (code < 0) {
        int converted = ulib_errno_from_kernel(code);
        if (converted == 0) {
            return "unknown error";
        }
        code = converted;
    }
    return errno_text(code);
}
