/* sys/stat.h — 文件元数据（阶段 28）
 *
 * 布局与内核 sys_stat_t（kernel/include/syscall.h）逐字段一致：6 个 uint32_t。
 * 阶段 28a 先提供 stat/fstat；chmod/chown 在权限阶段接入。
 */
#ifndef USERLIB_SYS_STAT_H
#define USERLIB_SYS_STAT_H

#include "../userlib.h"

struct stat {
    uint32_t st_size;
    uint32_t st_mode;
    uint32_t st_uid;
    uint32_t st_gid;
    uint32_t st_mtime;
    uint32_t st_pad;
};

#define S_IFMT   0170000u
#define S_IFDIR  0040000u
#define S_IFREG  0100000u

#define S_ISDIR(mode) (((mode) & S_IFMT) == S_IFDIR)
#define S_ISREG(mode) (((mode) & S_IFMT) == S_IFREG)

#define S_IRWXU 00700u
#define S_IRUSR 00400u
#define S_IWUSR 00200u
#define S_IXUSR 00100u
#define S_IRWXG 00070u
#define S_IRGRP 00040u
#define S_IWGRP 00020u
#define S_IXGRP 00010u
#define S_IRWXO 00007u
#define S_IROTH 00004u
#define S_IWOTH 00002u
#define S_IXOTH 00001u

int stat(const char *path, struct stat *buffer);
int fstat(int fd, struct stat *buffer);

#endif /* USERLIB_SYS_STAT_H */
