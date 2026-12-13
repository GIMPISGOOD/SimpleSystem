/* fs_internal.h — FAT 层的内部契约
 *
 * kernel/fs/ 下五个实现文件之间共享的东西都在这里；对外契约仍然只有
 * fat16.h（shell 和 loader 只认它）。
 *
 *    mount.c  MBR 分区表 / BPB 解析、几何与变体判定
 *    table.c  FAT 表读写（2/4 字节项）、簇分配与释放、链遍历、FSInfo
 *    dir.c    目录遍历与写入（根目录在 FAT16 是固定区、在 FAT32 是簇链）
 *    name.c   8.3 派生与 LFN 编解码（最长 255 字符 = 20 个 LFN 条目）
 *    api.c    路径解析 + 对外接口（list/stat/read/write/delete/mkdir/rmdir）
 *
 * 变体只有一处分叉：卷几何里的 is_fat32 决定表项宽度、根目录形态与 EOC 判定。
 * 目录项格式、LFN 编码、路径解析在两种变体下完全相同——这是把"变体"抽成
 * 参数而不是复制一份实现的理由。
 */
#ifndef KERNEL_FS_INTERNAL_H
#define KERNEL_FS_INTERNAL_H

#include "ata.h"
#include "fat16.h"
#include "string.h"

#define SECTOR_SIZE          512u
#define DIR_ENTRY_SIZE       32u
#define DIR_ENTRIES_PER_SEC  (SECTOR_SIZE / DIR_ENTRY_SIZE)   /* 16 */

/* 变体边界：簇数落在哪个区间就按哪种 FAT 解析（与 Windows / 7-Zip 的判据一致）。
 * 低于 4085 是 FAT12，本项目不支持。 */
#define FAT16_MIN_CLUSTERS   4085u
#define FAT16_MAX_CLUSTERS   65524u
#define FAT32_MIN_CLUSTERS   65525u
#define FAT32_MAX_CLUSTERS   0x0FFFFFF5u   /* 再大就装不进 28 位的表项 */

#define FAT_FREE             0x00000000u

#define ATTR_LFN             0x0F
#define ATTR_ARCHIVE         0x20

/* 255 个字符的长名需要 ceil(255/13) = 20 个 LFN 条目 */
#define LFN_MAX_ENTRIES      ((FS_NAME_MAX + 12) / 13)

/* 没有 RTC，统一用固定时间戳 2026-01-01 00:00:00 */
#define FAT_FIXED_DATE       0x5C21u

/* MBR 分区表里可能是 FAT 的类型码 */
#define MBR_TYPE_FAT12       0x01
#define MBR_TYPE_FAT16_SMALL 0x04
#define MBR_TYPE_FAT16       0x06
#define MBR_TYPE_FAT32       0x0B
#define MBR_TYPE_FAT32_LBA   0x0C
#define MBR_TYPE_FAT16_LBA   0x0E

/* FSInfo 的四个签名（FAT32） */
#define FSINFO_LEAD_SIGNATURE   0x41615252u
#define FSINFO_STRUCT_SIGNATURE 0x61417272u
#define FSINFO_TRAIL_SIGNATURE  0xAA550000u
#define FSINFO_UNKNOWN          0xFFFFFFFFu

/* 卷几何。所有 LBA 都是"相对卷起点"的，真正的磁盘地址要加 volume_start：
 * FAT16 旧盘是 superfloppy（volume_start = 0），FAT32 盘在 MBR 分区里（非零）。 */
typedef struct {
    uint32_t volume_start;
    uint32_t fat_start;
    uint32_t root_start;         /* FAT16 的固定根目录区；FAT32 为 0 */
    uint32_t root_sectors;       /* FAT32 为 0（根目录是一条普通簇链） */
    uint32_t data_start;
    uint32_t cluster_count;
    uint32_t fat_sectors;        /* 单份 FAT 占用的扇区数 */
    uint32_t root_cluster;       /* FAT32 根目录簇号；FAT16 为 0 */
    uint16_t fsinfo_sector;      /* FAT32 的 FSInfo 扇区；FAT16 为 0 */
    uint8_t  sectors_per_cluster;
    uint8_t  num_fats;
    uint8_t  is_fat32;
} fat_geometry_t;

/* 单卷设计：定义在 mount.c，其余文件只读 */
extern fat_geometry_t g_fat;

/* 簇号上限（不含）：合法数据簇是 [2, fat_cluster_limit()) */
static inline uint32_t fat_cluster_limit(void)
{
    return g_fat.cluster_count + 2u;
}

static inline uint32_t fat_entry_bytes(void)
{
    return g_fat.is_fat32 ? 4u : 2u;
}

/* 链尾标记：写入时用 EOC，读取时 >= EOC_MIN 都算链尾 */
static inline uint32_t fat_eoc(void)
{
    return g_fat.is_fat32 ? 0x0FFFFFFFu : 0xFFFFu;
}

static inline uint32_t fat_eoc_min(void)
{
    return g_fat.is_fat32 ? 0x0FFFFFF8u : 0xFFF8u;
}

/* 扇区与簇定位：只在这里定义一次，避免五个文件各写一份乘法 */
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

/* BPB。前 36 字节 FAT16 与 FAT32 完全一致，0x24 之后才是 FAT32 的扩展字段；
 * FAT16 的引导代码也在这段区域，所以 FAT16 卷上的这些字段是垃圾值——
 * 读它们之前必须先由簇数确定变体（mount.c 就是这么做的）。 */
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
    uint16_t fat_size16;
    uint16_t sectors_per_track;
    uint16_t num_heads;
    uint32_t hidden_sectors;
    uint32_t total_sectors32;
    /* ---- 以下仅 FAT32 有效（偏移 0x24..0x33） ---- */
    uint32_t fat_size32;
    uint16_t ext_flags;          /* bit7 = 只维护第 0 份 FAT（镜像关闭） */
    uint16_t fs_version;
    uint32_t root_cluster;
    uint16_t fsinfo_sector;
    uint16_t backup_boot_sector;
} fat_bpb_t;

/* 目录项。FAT16 与 FAT32 的唯一差别是簇号高 16 位：FAT16 恒为 0。 */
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
} fat_dirent_t;

#define MBR_PARTITION_COUNT 4
#define MBR_SIGNATURE       0xAA55u
#define FAT_MAX_COPIES      4u      /* BPB 里的 FAT 份数为 1..4，多份要同步写 */

typedef struct PACKED {
    uint8_t  status;             /* 0x80 = 活动分区，0x00 = 普通 */
    uint8_t  chs_first[3];
    uint8_t  type;
    uint8_t  chs_last[3];
    uint32_t lba_first;
    uint32_t sector_count;
} mbr_partition_t;

typedef struct PACKED {
    uint8_t         boot_code[446];
    mbr_partition_t partitions[MBR_PARTITION_COUNT];
    uint16_t        signature;   /* 0xAA55 */
} mbr_t;

/* FAT32 的 FSInfo 扇区：空闲簇数与"下一次从哪里找空闲簇"的提示 */
typedef struct PACKED {
    uint32_t lead_signature;     /* 0x000: 0x41615252 */
    uint8_t  reserved1[480];
    uint32_t struct_signature;   /* 0x1E4: 0x61417272 */
    uint32_t free_count;         /* 0x1E8: 0xFFFFFFFF 表示未知 */
    uint32_t next_free;          /* 0x1EC: 0xFFFFFFFF 表示没有提示 */
    uint8_t  reserved2[12];
    uint32_t trail_signature;    /* 0x1FC: 0xAA550000 */
} fat_fsinfo_t;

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
    int      is_root;            /* FAT16 的固定根目录区（不跟簇链） */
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

static inline uint32_t fs_dirent_cluster(const fat_dirent_t *entry)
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
int fat_init(void);                              /* 读 FSInfo、设定分配起点 */
int fat_sync(void);                              /* 把缓存的 FAT 页与 FSInfo 落盘 */
int fat_get(uint32_t cluster, uint32_t *value);  /* 已按变体掩码，取低 28/16 位 */
int fat_set(uint32_t cluster, uint32_t value);   /* FAT32 会保留表项的高 4 位 */
int fat_next_cluster(uint32_t cluster);          /* 链尾或损坏返回 -1 */
int fat_alloc_cluster(void);                     /* 失败返回 -1 */
int fat_free_chain(uint32_t cluster);
int fat_free_count(uint32_t *out);               /* 空闲簇总数 */

/* ---- dir.c：目录结构与槽位 ---- */
void dir_iter_begin(dir_iter_t *iter, uint32_t first_cluster);
const uint8_t *dir_iter_raw(dir_iter_t *iter, uint32_t *logical_index);
int  dir_iter_next(dir_iter_t *iter, dir_entry_t *out);
int  dir_find(uint32_t first_cluster, const char *name, dir_entry_t *out);
int  dir_write_slot(uint32_t first_cluster, uint32_t index, const uint8_t *entry);
int  dir_reserve_run(uint32_t first_cluster, uint32_t needed, uint32_t *start_index);
int  dir_extend(uint32_t first_cluster, uint32_t *new_index);
int  dir_delete_entry(uint32_t dir_cluster, const dir_entry_t *entry);
/* 只摘掉目录项、不释放簇链（改名用） */
int  dir_unlink_entry(uint32_t dir_cluster, const dir_entry_t *entry);
int  dir_clear_cluster(uint32_t cluster);
int  dir_is_empty(uint32_t cluster);
int  is_dot_entry(const dir_entry_t *entry);

/* ---- name.c：8.3 派生与 LFN 编解码 ---- */
uint8_t name_checksum(const uint8_t name11[11]);
void name_short_to_text(const fat_dirent_t *entry, char out[13]);
void name_collect_lfn(dir_iter_t *iter, const uint8_t *raw, uint32_t index);
void name_build_entry(dir_iter_t *iter, const uint8_t *raw, uint32_t index, dir_entry_t *out);
int  is_plain_83(const char *name);
int  make_short_name(uint32_t dir_cluster, const char *name, uint8_t out[11]);
int  build_lfn_entries(const char *name, const uint8_t short11[11], uint8_t *out);

#endif /* KERNEL_FS_INTERNAL_H */
