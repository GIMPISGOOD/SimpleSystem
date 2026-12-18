/* stat.c — stat/fstat 的用户侧包装（阶段 28a） */
#include "sys/stat.h"
#include <syscall.h>

int stat(const char *path, struct stat *buffer)
{
    return sys_stat(path, buffer);
}

int fstat(int fd, struct stat *buffer)
{
    return sys_fstat(fd, buffer);
}
