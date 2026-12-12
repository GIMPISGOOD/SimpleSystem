/* fs_internal.h — FAT 层的内部契约
 *
 * kernel/fs/ 下四个实现文件之间共享的东西都在这里；对外契约仍然只有
 * fat16.h（shell 和 loader 只认它）。分层的目的是让"卷几何"与"目录项编码"
 * 各自待在一个文件里，而不是让 1127 行挤在一个 .c 中。
 *
 *    mount.c  BPB 解析、几何与变体判定（阶段 3 在这里加 FAT32 / 分区表）
 *    table.c  FAT 表读写、簇分配与释放、链遍历
 *    dir.c    目录遍历与写入、8.3 派生、LFN 编解码
 *    api.c    路径解析 + 对外接口（list/stat/read/write/delete）
 */
#ifndef KERNEL_FS_INTERNAL_H
#define KERNEL_FS_INTERNAL_H

#include "ata.h"
#include "fat16.h"
#include "string.h"

#define SECTOR_SIZE          512u
#define DIR_ENTRY_SIZE       32u
#define DIR_ENTRIES_PER_SEC  (SECTOR_SIZE / DIR_ENTRY_SIZE)   /* 16 */
#define FAT16_MIN_CLUSTERS   4085u
#define FAT16_MAX_CLUSTERS   65524u
#define FAT16_END_OF_CHAIN   0xFFF8u
#define FAT16_FREE           0x0000u

#define ATTR_LFN             0x0F
#define ATTR_ARCHIVE         0x20

/* 63 个字符的长名需要 ceil(63/13) = 5 个 LFN 条目 */
#define LFN_MAX_ENTRIES      ((FS_NAME_MAX + 12) / 13)

/* 没有 RTC，统一用固定时间戳 2026-01-01 00:00:00 */
#define FAT_FIXED_DATE       0x5C21u

/* 卷几何。所有 LBA 都是"相对卷起点"的，真正的磁盘地址要加 volume_start；
 * 现在恒为 0（superfloppy），阶段 3 加 MBR 分区表后这里会变成非零。 */
typedef struct {
    uint32_t volume_start;
    uint32_t fat_start;
    uint32_t root_start;         /* FAT16 的固定根目录区；FAT32 为 0 */
    uint32_t root_sectors;       /* FAT32 为 0（根目录是一条普通簇链） */
    uint32_t data_start;
    uint32_t cluster_count;
    uint32_t fat_sectors;        /* 单份 FAT 占用的扇区数 */
    uint32_t root_cluster;       /* FAT32 根目录簇号；FAT16 未使用 */
    uint8_t  sectors_per_cluster;
    uint8_t  num_fats;
    uint8_t  is_fat32;
} fat_geometry_t;

/* 单卷设计：定义在 mount.c，其余文件只读 */
extern fat_geometry_t g_fat;

/* 扇区与簇定位：只在这里定义一次，避免四个文件各写一份乘法 */
static inline int fs_read_sector(uint32_t lba, uint8_t *buffer)
{
    return ata_read(g_fat.volume_start + lba, 1, buffer);
}

static inline int fs_write_sector(uint32_t lba, const uint8_t *buffer)
{
    return ata_write(g_fat.volume_start + lba, 1, buffer);
}

static inline uint32_t fs_cluster_to_sector(uint32_t cluster)
{
    return g_fat.data_start + (cluster - 2) * (uint32_t)g_fat.sectors_per_cluster;
}

static inline uint32_t fs_cluster_bytes(void)
{
    return (uint32_t)g_fat.sectors_per_cluster * SECTOR_SIZE;
}

typedef struct PACKED {
    uint8_t  jump[3];
    char     oem[8];
    uint16_t bytes_per_sector;
    uint8_t  sectors_per_cluster;
    uint16_t reserved_sectors;
    uint8_t  num_fats;
    uint16_t root_entries;
    uint16_t total_sectors16;
    uint8_t  media;
    uint16_t fat_size;
    uint16_t sectors_per_track;
    uint16_t num_heads;
    uint32_t hidden_sectors;
    uint32_t total_sectors32;
} fat16_bpb_t;

typedef struct PACKED {
    uint8_t  name[8];
    uint8_t  ext[3];
    uint8_t  attr;
    uint8_t  nt_reserved;
    uint8_t  create_tenths;
    uint16_t create_time;
    uint16_t create_date;
    uint16_t access_date;
    uint16_t cluster_high;
    uint16_t write_time;
    uint16_t write_date;
    uint16_t cluster_low;
    uint32_t size;
} fat16_dirent_t;

/* 解析后的一个目录项（已合并长名与短名） */
typedef struct {
    uint8_t  short11[11];                    /* 原始 8.3 名，查重用 */
    char     short_name[13];
    char     name[FS_NAME_MAX];
    uint8_t  attr;
    uint32_t cluster;
    uint32_t size;
    uint32_t short_index;                    /* 短名条目的逻辑序号 */
    uint32_t lfn_indices[LFN_MAX_ENTRIES];   /* 关联的 LFN 条目序号 */
    int      lfn_count;
} dir_entry_t;

typedef struct {
    int      is_root;
    uint32_t cluster;
    uint32_t sector_index;
    uint32_t sector_limit;
    uint32_t lba;
    uint32_t entry_index;
    uint32_t logical_index;
    char     lfn_chars[LFN_MAX_ENTRIES * 13];
    uint8_t  lfn_checksum;
    int      lfn_count;
    uint32_t lfn_indices[LFN_MAX_ENTRIES];
} dir_iter_t;

static inline uint32_t fs_dirent_cluster(const fat16_dirent_t *entry)
{
    return (uint32_t)entry->cluster_low | ((uint32_t)entry->cluster_high << 16);
}

static inline void fs_copy_text(char *dst, const char *src)
{
    memcpy(dst, src, strlen(src) + 1);
}

/* ---- mount.c ---- */
int fs_volume_mounted(void);

/* ---- table.c ---- */
int fat_get(uint32_t cluster, uint16_t *value);
int fat_set(uint32_t cluster, uint16_t value);
int fat_next_cluster(uint32_t cluster);          /* 链尾或损坏返回 -1 */
int fat_alloc_cluster(void);                     /* 失败返回 -1 */
int fat_free_chain(uint32_t cluster);

/* ---- dir.c：目录结构与槽位 ---- */
void dir_iter_begin(dir_iter_t *iter, uint32_t first_cluster);
const uint8_t *dir_iter_raw(dir_iter_t *iter, uint32_t *logical_index);
int  dir_iter_next(dir_iter_t *iter, dir_entry_t *out);
int  dir_find(uint32_t first_cluster, const char *name, dir_entry_t *out);
int  dir_write_slot(uint32_t first_cluster, uint32_t index, const uint8_t *entry);
int  dir_find_free_run(uint32_t first_cluster, uint32_t needed, uint32_t *start_index);
int  dir_extend(uint32_t first_cluster, uint32_t *new_index);
int  dir_delete_entry(uint32_t dir_cluster, const dir_entry_t *entry);
int  dir_clear_cluster(uint32_t cluster);
int  dir_is_empty(uint32_t cluster);
int  is_dot_entry(const dir_entry_t *entry);

/* ---- name.c：8.3 派生与 LFN 编解码 ---- */
uint8_t name_checksum(const uint8_t name11[11]);
void name_short_to_text(const fat16_dirent_t *entry, char out[13]);
void name_collect_lfn(dir_iter_t *iter, const uint8_t *raw, uint32_t index);
void name_build_entry(dir_iter_t *iter, const uint8_t *raw, uint32_t index, dir_entry_t *out);
int  is_plain_83(const char *name);
int  make_short_name(uint32_t dir_cluster, const char *name, uint8_t out[11]);
int  build_lfn_entries(const char *name, const uint8_t short11[11], uint8_t *out);

#endif /* KERNEL_FS_INTERNAL_H */
