/* errno.h — 标准 errno 名字到内核错误码的映射
 *
 * 这个 libc 的错误码是**负数**（内核直接返回负数，`int 0x80` 的返回值就是
 * 错误码），`errno` 保存的也是负数。所以这里的 E* 宏都映射到负值：
 * 判断失败原因写 `if (errno == ENOENT)` 即可，`strerror(errno)` 正负号都认。
 *
 * 全部来自 errors.h 的 ULIB_ERR_*（那才是唯一数据源），不另起一套数字。
 */
#ifndef USERLIB_ERRNO_H
#define USERLIB_ERRNO_H

#include "errors.h"

#define EINVAL       ULIB_ERR_INVAL
#define ERANGE       ULIB_ERR_RANGE
#define EDOM         ULIB_ERR_DOMAIN
#define ENOENT       ULIB_ERR_NOT_FOUND
#define EISDIR       ULIB_ERR_IS_DIR
#define ENOSPC       ULIB_ERR_NO_SPACE
#define EIO          ULIB_ERR_IO
#define ENAMETOOLONG ULIB_ERR_BAD_NAME
#define ENOTMOUNT    ULIB_ERR_NOT_MOUNTED
#define EACCES       ULIB_ERR_ACCESS
#define EEXIST       ULIB_ERR_EXISTS
#define ENOTEMPTY    ULIB_ERR_NOT_EMPTY
#define ENOTDIR      ULIB_ERR_NOT_DIR
#define EROFS        ULIB_ERR_READONLY_DIR
#define ENOSYS       ULIB_ERR_INVALID
#define EFAULT       ULIB_ERR_FAULT
#define EMFILE       ULIB_ERR_NO_FD
#define ENOMEM       ULIB_ERR_NO_MEMORY
#define EBADF        ULIB_ERR_PROC_NO_FD
#define ENOTSUP      ULIB_ERR_INVAL

#endif /* USERLIB_ERRNO_H */
