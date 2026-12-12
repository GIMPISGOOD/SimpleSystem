/* mount.c — 挂载：解析 BPB、算几何、判定变体
 *
 * 磁盘布局（单位：扇区）：
 *   [保留区][FAT1][FAT2]...[根目录区][数据区]
 * 数据区按簇划分，簇号从 2 开始（0 和 1 是保留值）。
 *
 * 本阶段只支持 FAT16，且卷从 LBA 0 开始（superfloppy）。g_fat 里的
 * volume_start / root_cluster / is_fat32 现在恒为 0，它们是给阶段 3
 * （FAT32 + MBR 分区表）预留的位置——把"卷从哪开始、根目录在哪"先抽成
 * 字段，加 FAT32 时就不用再动 table.c 和 dir.c 的算式。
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
        const fat16_dirent_t *entry = (const fat16_dirent_t *)raw;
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

    const fat16_bpb_t *bpb = (const fat16_bpb_t *)boot_buffer;
    if (bpb->bytes_per_sector != SECTOR_SIZE) {
        return FS_ERR_IO;
    }
    if (bpb->sectors_per_cluster == 0 || bpb->fat_size == 0 || bpb->num_fats == 0) {
        return FS_ERR_IO;
    }

    uint32_t total_sectors = (bpb->total_sectors16 != 0)
                                 ? bpb->total_sectors16
                                 : bpb->total_sectors32;

    g_fat.volume_start        = 0;              /* 阶段 3：MBR 分区表的起始 LBA */
    g_fat.sectors_per_cluster = bpb->sectors_per_cluster;
    g_fat.fat_sectors         = bpb->fat_size;
    g_fat.num_fats            = bpb->num_fats;
    g_fat.fat_start           = bpb->reserved_sectors;
    g_fat.root_start          = g_fat.fat_start + (uint32_t)bpb->num_fats * bpb->fat_size;
    g_fat.root_sectors        = ((uint32_t)bpb->root_entries * DIR_ENTRY_SIZE + SECTOR_SIZE - 1)
                                / SECTOR_SIZE;
    g_fat.data_start          = g_fat.root_start + g_fat.root_sectors;
    g_fat.root_cluster        = 0;              /* 阶段 3：FAT32 的 BPB_RootClus */
    g_fat.is_fat32            = 0;

    if (total_sectors <= g_fat.data_start) {
        return FS_ERR_IO;
    }
    g_fat.cluster_count = (total_sectors - g_fat.data_start) / g_fat.sectors_per_cluster;

    if (g_fat.cluster_count < FAT16_MIN_CLUSTERS || g_fat.cluster_count > FAT16_MAX_CLUSTERS) {
        return FS_ERR_IO;                        /* 不是 FAT16 */
    }

    /* fs_info_t 是给 shell 看的投影，几何的唯一来源是 g_fat */
    info.bytes_per_sector    = (uint16_t)SECTOR_SIZE;
    info.sectors_per_cluster = g_fat.sectors_per_cluster;
    info.fat_sectors         = (uint16_t)g_fat.fat_sectors;
    info.num_fats            = g_fat.num_fats;
    info.total_sectors       = total_sectors;
    info.cluster_count       = g_fat.cluster_count;
    info.cluster_bytes       = fs_cluster_bytes();
    info.mounted             = 1;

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
