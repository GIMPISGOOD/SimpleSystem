/* mount.c — 挂载：解析 MBR / BPB、算几何、判定变体
 *
 * 磁盘布局（单位：扇区）：
 *   [MBR][... 分区前的空隙 ...][保留区][FAT1][FAT2]...[根目录区][数据区]
 *
 * 卷从分区起点开始（volume_start），卷内的一切 LBA 都是相对它的。
 * 两种卷形态：
 *   - FAT16：superfloppy，卷从 LBA 0 开始，根目录是一块固定大小的区域；
 *   - FAT32：MBR 分区，根目录是一条普通簇链，第一簇记在 BPB_RootClus。
 *
 * 变体由**簇数**判定，而不是由分区类型码或 BPB 里的 "FAT32   " 字符串：
 * BPB 的字符串是格式化工具自己写的，不可信；簇数区间是 FAT 规范里唯一的硬判据
 * （[4085, 65524] = FAT16，>= 65525 = FAT32），Windows 与 7-Zip 也是这么判的。
 * 先算簇数、再读 FAT32 扩展字段是必须的：FAT16 卷上 0x24 之后是引导代码，
 * 当成 BPB 读会拿到随机的 fat_size32 / root_cluster。
 */
#include "fs_internal.h"

fat_geometry_t g_fat;

static fs_info_t info;
static uint8_t boot_buffer[SECTOR_SIZE];

/* 卷标是根目录里属性为 0x08 的那一项，不是 BPB 里的 OEM 字段。
 * 读不到就保持 "NO NAME"——卷标只是显示用的，不该让挂载失败。 */
static void read_volume_label(void)
{
    dir_iter_t iter;
    uint32_t index;
    const uint8_t *raw;

    memcpy(info.volume_label, "NO NAME    ", 11);
    info.volume_label[11] = '\0';

    dir_iter_begin(&iter, 0);
    while ((raw = dir_iter_raw(&iter, &index)) != NULL) {
        if (raw[0] == 0x00) {
            break;
        }
        const fat_dirent_t *entry = (const fat_dirent_t *)raw;
        if ((entry->attr & FS_ATTR_VOLUME) != 0) {
            for (int i = 0; i < 11; i++) {
                info.volume_label[i] = (char)raw[i];
            }
            for (int i = 10; i >= 0 && info.volume_label[i] == ' '; i--) {
                info.volume_label[i] = '\0';
            }
            break;
        }
    }
}

static int has_boot_signature(const uint8_t *sector)
{
    return sector[510] == 0x55 && sector[511] == 0xAA;
}

/* 分区类型码里哪些可能是 FAT。只用来找候选，最终仍以 BPB 的簇数为准。 */
static int partition_is_fat(uint8_t type)
{
    switch (type) {
    case MBR_TYPE_FAT12:
    case MBR_TYPE_FAT16_SMALL:
    case MBR_TYPE_FAT16:
    case MBR_TYPE_FAT32:
    case MBR_TYPE_FAT32_LBA:
    case MBR_TYPE_FAT16_LBA:
        return 1;
    default:
        return 0;
    }
}

/* 在扇区 0 的分区表里找第一个 FAT 分区，返回它的起始 LBA（0 = 没找到）。
 * 没找到就说明这是 superfloppy（FAT16 旧盘），卷起点按 0 处理。 */
static uint32_t find_fat_partition(const uint8_t *sector)
{
    const mbr_t *mbr = (const mbr_t *)sector;

    if (mbr->signature != MBR_SIGNATURE) {
        return 0;
    }
    for (int i = 0; i < MBR_PARTITION_COUNT; i++) {
        const mbr_partition_t *partition = &mbr->partitions[i];
        if (!partition_is_fat(partition->type)) {
            continue;
        }
        if (partition->lba_first == 0 || partition->sector_count == 0) {
            continue;
        }
        return partition->lba_first;
    }
    return 0;
}

int fs_init(void)
{
    memset(&info, 0, sizeof(info));
    memset(&g_fat, 0, sizeof(g_fat));

    if (!ata_device()->present) {
        return FS_ERR_IO;
    }
    if (fs_read_sector(0, boot_buffer) != 0) {
        return FS_ERR_IO;
    }

    /* 第一次读的是物理 LBA 0：先看它是不是分区表，是就按分区起点重读 BPB。 */
    uint32_t volume_start = find_fat_partition(boot_buffer);
    if (volume_start != 0) {
        g_fat.volume_start = volume_start;
        if (fs_read_sector(0, boot_buffer) != 0) {
            return FS_ERR_IO;
        }
    } else if (!has_boot_signature(boot_buffer)) {
        return FS_ERR_IO;                        /* 既不是分区表也不是 FAT 引导扇区 */
    }

    const fat_bpb_t *bpb = (const fat_bpb_t *)boot_buffer;

    if (bpb->bytes_per_sector != SECTOR_SIZE) {
        return FS_ERR_IO;
    }
    uint8_t spc = bpb->sectors_per_cluster;
    if (spc == 0 || (spc & (uint8_t)(spc - 1)) != 0) {
        return FS_ERR_IO;                        /* 必须是 2 的幂 */
    }
    if (bpb->reserved_sectors == 0 || bpb->num_fats == 0 || bpb->num_fats > FAT_MAX_COPIES) {
        return FS_ERR_IO;
    }

    uint32_t total_sectors = (bpb->total_sectors16 != 0)
                                 ? bpb->total_sectors16
                                 : bpb->total_sectors32;
    if (total_sectors == 0) {
        return FS_ERR_IO;
    }

    /* FAT16 用 16 位字段、FAT32 用 32 位字段；哪个非零就用哪个，
     * 真正的变体判定在下面按簇数做。 */
    uint32_t fat_size = (bpb->fat_size16 != 0) ? bpb->fat_size16 : bpb->fat_size32;
    if (fat_size == 0) {
        return FS_ERR_IO;
    }

    uint32_t root_sectors = ((uint32_t)bpb->root_entries * DIR_ENTRY_SIZE + SECTOR_SIZE - 1)
                            / SECTOR_SIZE;
    uint32_t fat_start  = bpb->reserved_sectors;
    uint32_t data_start = fat_start + (uint32_t)bpb->num_fats * fat_size + root_sectors;
    if (total_sectors <= data_start) {
        return FS_ERR_IO;
    }

    uint32_t clusters = (total_sectors - data_start) / spc;
    if (clusters < FAT16_MIN_CLUSTERS) {
        return FS_ERR_IO;                        /* 是 FAT12，本实现不支持 */
    }
    if (clusters > FAT32_MAX_CLUSTERS) {
        return FS_ERR_IO;                        /* 簇号塞不进 28 位表项 */
    }

    int is_fat32 = (clusters >= FAT32_MIN_CLUSTERS);

    /* 变体确定之后才能读 FAT32 的扩展字段，并检查两边是否自洽：
     * 簇数说 FAT32 却摆着 FAT16 的字段，或者反过来，都说明盘被写坏了。 */
    if (is_fat32) {
        if (bpb->fat_size16 != 0 || bpb->root_entries != 0) {
            return FS_ERR_IO;
        }
        if (bpb->root_cluster < 2 || bpb->root_cluster >= clusters + 2u) {
            return FS_ERR_IO;
        }
        if (bpb->fsinfo_sector >= bpb->reserved_sectors) {
            return FS_ERR_IO;
        }
        if (bpb->fs_version != 0) {
            return FS_ERR_IO;                    /* 0.0 是唯一有定义的版本 */
        }
        g_fat.fat_sectors   = bpb->fat_size32;
        g_fat.root_start    = 0;
        g_fat.root_sectors  = 0;
        g_fat.root_cluster  = bpb->root_cluster;
        g_fat.fsinfo_sector = bpb->fsinfo_sector;
        /* bit7 = 只维护第 0 份 FAT。这时第二份是陈旧的，写它反而更糟。 */
        g_fat.num_fats      = (bpb->ext_flags & 0x0080u) ? 1 : bpb->num_fats;
    } else {
        if (bpb->fat_size16 == 0 || bpb->root_entries == 0) {
            return FS_ERR_IO;                    /* 簇数说 FAT16，BPB 却像 FAT32 */
        }
        if (clusters > FAT16_MAX_CLUSTERS) {
            return FS_ERR_IO;
        }
        g_fat.fat_sectors   = bpb->fat_size16;
        g_fat.root_start    = fat_start + (uint32_t)bpb->num_fats * bpb->fat_size16;
        g_fat.root_sectors  = root_sectors;
        g_fat.root_cluster  = 0;
        g_fat.fsinfo_sector = 0;
        g_fat.num_fats      = bpb->num_fats;
    }

    g_fat.fat_start           = fat_start;
    g_fat.data_start          = data_start;
    g_fat.cluster_count       = clusters;
    g_fat.sectors_per_cluster = spc;
    g_fat.is_fat32            = (uint8_t)(is_fat32 ? 1 : 0);

    /* fs_info_t 是给 shell 看的投影，几何的唯一来源是 g_fat */
    info.bytes_per_sector    = (uint16_t)SECTOR_SIZE;
    info.sectors_per_cluster = g_fat.sectors_per_cluster;
    info.fat_sectors         = g_fat.fat_sectors;
    info.num_fats            = bpb->num_fats;
    info.total_sectors       = total_sectors;
    info.cluster_count       = g_fat.cluster_count;
    info.cluster_bytes       = fs_cluster_bytes();
    info.is_fat32            = g_fat.is_fat32;
    info.mounted             = 1;

    /* FSInfo 只是"空闲数 + 分配起点"的提示：读不出来就现扫 FAT，
     * 所以这里不把它的失败当成挂载失败。 */
    UNUSED(fat_init());

    read_volume_label();
    return FS_OK;
}

const fs_info_t *fs_get_info(void)
{
    return &info;
}

int fs_volume_mounted(void)
{
    return info.mounted;
}
