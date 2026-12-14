/* api_internal.h — api.c / api_io.c / api_dir.c 之间的内部契约
 *
 * 这三个文件合起来实现 fat16.h 的对外接口：api.c 做路径解析、提供只读入口，
 * api_io.c 改文件内容，api_dir.c 改目录条目。下面这些符号跨文件使用，但不属于
 * fs_internal.h 的"零件层"契约（mount/table/dir/name），所以单独放在这里。
 */
#ifndef KERNEL_FS_API_INTERNAL_H
#define KERNEL_FS_API_INTERNAL_H

#include "fs_internal.h"

/* ---- api.c：路径解析 ---- */
int path_resolve(const char *path, dir_entry_t *out);
int path_split(const char *path, char *dir_part, char *leaf);
int resolve_directory(const char *dir_part, uint32_t *cluster_out);

/* ---- api.c：写路径共用的落盘 ---- */
int fs_finish(int status);

/* ---- api_dir.c：目录项的构造与回写（api_io.c 也用） ---- */
void build_entry_bytes(uint8_t out[DIR_ENTRY_SIZE], const uint8_t short11[11],
                       uint8_t attr, uint32_t cluster, uint32_t size);
int create_entry(uint32_t dir_cluster, const char *leaf, uint8_t attr,
                 uint32_t cluster, uint32_t size);
int update_entry(uint32_t dir_cluster, const dir_entry_t *entry, uint32_t size);
/* 目录路径带只读位吗（根目录没有目录项，永远可写） */
int dir_is_readonly(const char *dir_part);

#endif /* KERNEL_FS_API_INTERNAL_H */
