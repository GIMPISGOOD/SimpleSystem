/* fat16.h — FAT16 只读文件系统
 *
 * 设计取舍（有意为之，见 README 的"范围"一节）：
 *   - 只读，不实现写入/删除/新建；
 *   - 只支持 8.3 短文件名，不解析长文件名(LFN)；
 *   - 全部路径以 "/" 分隔，绝对或相对根目录皆可，例如 "/DOCS/NOTES.TXT"。
 */
#ifndef KERNEL_FAT16_H
#define KERNEL_FAT16_H

#include "types.h"

#define FS_NAME_MAX      13   /* 8.3 名 + '.' + 结尾 '\0' */
#define FS_PATH_MAX      128
#define FS_ATTR_DIR      0x10
#define FS_ATTR_VOLUME   0x08

typedef struct {
    char     name[FS_NAME_MAX];
    uint32_t size;
    uint8_t  attr;
} fs_entry_t;

typedef struct {
    int      mounted;
    uint16_t bytes_per_sector;
    uint8_t  sectors_per_cluster;
    uint32_t total_sectors;
    uint32_t cluster_count;
    uint32_t cluster_bytes;
    char     volume_label[12];
} fs_info_t;

/* 挂载（解析 BPB）。成功返回 0 */
int fs_init(void);

const fs_info_t *fs_get_info(void);

/* 列出目录内容，返回条目数；出错返回负数。
 * 隐藏 . 与 .. 以及卷标项。 */
int fs_list(const char *path, fs_entry_t *entries, int max_entries);

/* 读取整个文件到 buf，返回实际读到的字节数；出错返回负数 */
int fs_read(const char *path, void *buf, uint32_t max_bytes);

/* 查找单个条目，成功返回 0 */
int fs_stat(const char *path, fs_entry_t *out);

#endif /* KERNEL_FAT16_H */
