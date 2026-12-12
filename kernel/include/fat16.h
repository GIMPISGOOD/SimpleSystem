/* fat16.h — FAT16 读写文件系统
 *
 * 支持：
 *   - 读写文件（不建目录、不改名）；
 *   - 长文件名（VFAT LFN）的读取与生成，短名别名自动派生；
 *   - 8.3 短名始终可访问（长名与短名都能匹配路径）。
 *
 * 不支持（有意为之，见 README）：目录创建、改名、截断、崩溃一致性。
 */
#ifndef KERNEL_FAT16_H
#define KERNEL_FAT16_H

#include "types.h"

#define FS_NAME_MAX      64     /* 长文件名缓冲（最多 63 个字符 + '\0'） */
#define FS_PATH_MAX      128
#define FS_ATTR_DIR      0x10
#define FS_ATTR_VOLUME   0x08

/* 错误码：统一用负数，便于 shell 直接翻译成提示 */
#define FS_OK              0
#define FS_ERR_NOT_FOUND  (-1)
#define FS_ERR_IS_DIR     (-2)
#define FS_ERR_NO_SPACE   (-3)
#define FS_ERR_IO         (-4)
#define FS_ERR_BAD_NAME   (-5)
#define FS_ERR_NOT_MOUNTED (-6)

typedef struct {
    char     name[FS_NAME_MAX];   /* 优先长名，没有 LFN 时就是 8.3 短名 */
    uint32_t size;
    uint8_t  attr;
} fs_entry_t;

typedef struct {
    int      mounted;
    uint16_t bytes_per_sector;
    uint8_t  sectors_per_cluster;
    uint16_t fat_sectors;
    uint8_t  num_fats;
    uint32_t total_sectors;
    uint32_t cluster_count;
    uint32_t cluster_bytes;
    char     volume_label[12];
} fs_info_t;

/* 挂载（解析 BPB）。成功返回 FS_OK */
int fs_init(void);

const fs_info_t *fs_get_info(void);

/* 列出目录内容，返回条目数（0..max_entries）；出错返回负的错误码 */
int fs_list(const char *path, fs_entry_t *entries, int max_entries);

/* 读取整个文件到 buf，返回实际读到的字节数；出错返回负的错误码 */
int fs_read(const char *path, void *buf, uint32_t max_bytes);

/* 查找单个条目，成功返回 FS_OK */
int fs_stat(const char *path, fs_entry_t *out);

/* 创建或覆盖文件。成功返回 FS_OK */
int fs_write(const char *path, const void *data, uint32_t size);

/* 删除文件。成功返回 FS_OK */
int fs_delete(const char *path);

#endif /* KERNEL_FAT16_H */
