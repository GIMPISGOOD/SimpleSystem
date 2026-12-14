/* fat16.h — FAT 文件系统读写（FAT16 与 FAT32 双变体）
 *
 * 支持：
 *   - FAT16（superfloppy，卷从 LBA 0 开始）与 FAT32（MBR 分区表，卷从分区起点开始）；
 *   - 读写、删除文件；创建与删除空目录；
 *   - 长文件名（VFAT LFN）的读取与生成，最长 255 个字符，短名别名自动派生；
 *   - 8.3 短名始终可访问（长名与短名都能匹配路径）；
 *   - 只读属性（0x01）：带这个位的文件不能被覆盖或删除，随盘文档用它防误删。
 *
 * 变体不是两套实现：卷几何（fat_geometry_t）与表项宽度参数化，目录项、LFN、
 * 路径解析完全共用一套代码。见 kernel/fs/fs_internal.h。
 *
 * 不支持（有意为之，见 README）：改名、截断、FAT12、exFAT、崩溃一致性。
 */
#ifndef KERNEL_FAT16_H
#define KERNEL_FAT16_H

#include "types.h"

#define FS_NAME_MAX      256    /* 长文件名缓冲（最多 255 个字符 + '\0'） */
#define FS_PATH_MAX      512
#define FS_ATTR_READONLY 0x01   /* 标准 FAT 只读位：写入/删除一律拒绝 */
#define FS_ATTR_DIR      0x10
#define FS_ATTR_VOLUME   0x08

/* 错误码：统一用负数，便于 shell 直接翻译成提示 */
#define FS_OK              0
/* 错误码分段：文件系统 -101..-110、系统调用 -201..-203、
 * 进程 -301..-304、程序加载 -401。各段互不重叠，用户侧 strerror 才能
 * 无歧义地翻译（以前 -1 同时是 NOT_FOUND / SYS_ERR_INVALID / PROC_ERR_SLOT）。 */
#define FS_ERR_NOT_FOUND -101
#define FS_ERR_IS_DIR -102
#define FS_ERR_NO_SPACE -103
#define FS_ERR_IO -104
#define FS_ERR_BAD_NAME -105
#define FS_ERR_NOT_MOUNTED -106
#define FS_ERR_ACCESS -107   /* 只读文件：拒绝写入或删除 */
#define FS_ERR_EXISTS -108   /* 目标已存在（mkdir 用） */
#define FS_ERR_NOT_EMPTY -109   /* 目录里还有东西（rmdir 用） */
#define FS_ERR_NOT_DIR -110  /* 不是目录（rmdir 用） */
#define FS_ERR_READONLY_DIR -111  /* 父目录带只读位：拒绝在其中增删改 */

typedef struct {
    char     name[FS_NAME_MAX];   /* 优先长名，没有 LFN 时就是 8.3 短名 */
    uint32_t size;
    uint8_t  attr;
} fs_entry_t;

typedef struct {
    int      mounted;
    uint16_t bytes_per_sector;
    uint8_t  sectors_per_cluster;
    uint32_t fat_sectors;          /* 单份 FAT 的扇区数 */
    uint8_t  num_fats;
    uint32_t total_sectors;
    uint32_t cluster_count;
    uint32_t cluster_bytes;
    uint8_t  is_fat32;             /* 变体：0 = FAT16，1 = FAT32 */
    char     volume_label[12];
} fs_info_t;

/* 挂载（解析 MBR / BPB）。成功返回 FS_OK */
int fs_init(void);

const fs_info_t *fs_get_info(void);

/* 列出目录内容：跳过前 skip 个条目，最多填 max_entries 项，返回填了几项
 * （0..max_entries）；出错返回负的错误码。
 * skip 是给 shell 分页用的，fs_* 层本身没有"目录游标"这种东西。 */
int fs_list(const char *path, fs_entry_t *entries, int max_entries, int skip);

/* 读取整个文件到 buf，返回实际读到的字节数；出错返回负的错误码 */
int fs_read(const char *path, void *buf, uint32_t max_bytes);

/* 从 offset 起读文件，最多 max_bytes 字节，返回读到的字节数。
 * cat 分页靠它：整文件读进固定缓冲的老接口会静默截断大文件。 */
int fs_read_at(const char *path, uint32_t offset, void *buf, uint32_t max_bytes);

/* 查找单个条目，成功返回 FS_OK */
int fs_stat(const char *path, fs_entry_t *out);

/* 创建或覆盖文件。成功返回 FS_OK；目标是只读文件时返回 FS_ERR_ACCESS */
int fs_write(const char *path, const void *data, uint32_t size);

/* 删除文件。成功返回 FS_OK；只读文件返回 FS_ERR_ACCESS，目录返回 FS_ERR_IS_DIR */
int fs_delete(const char *path);

/* 新建目录（父目录必须已存在）。成功返回 FS_OK */
int fs_mkdir(const char *path);

/* 删除空目录：内部会拒绝非空目录、只读目录和普通文件 */
int fs_rmdir(const char *path);

/* 新建空文件；已存在则清空（释放簇链、大小归零）。只读文件返回 FS_ERR_ACCESS。 */
int fs_create(const char *path);

/* 在 offset 处写入 length 字节。offset 必须 <= 当前大小（即只支持"覆盖"和"追加"，
 * 不支持在中间挖洞——FAT 没有 sparse，中间的空洞得真的分配簇写零）。
 * 需要时会扩充簇链并把大小推到 offset+length。 */
int fs_write_at(const char *path, uint32_t offset, const void *data, uint32_t length);

/* 同卷改名（只改目录项，不搬数据）。目标已存在时覆盖它（目录/只读目标拒绝）。
 * 只支持文件：目录改名要同时改子目录里的 ".."，留给以后。 */
int fs_rename(const char *old_path, const char *new_path);

/* 空闲簇数。FAT32 取自 FSInfo（挂载时校验、写盘时同步维护），FAT16 现扫 FAT。
 * 成功返回 FS_OK 并写入 *out；未挂载或读盘失败返回负的错误码。 */
int fs_free_clusters(uint32_t *out);

#endif /* KERNEL_FAT16_H */
