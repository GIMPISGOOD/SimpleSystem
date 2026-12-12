/* fat16.c — FAT16 只读实现
 *
 * 磁盘布局（全部以扇区为单位）：
 *   [保留区][FAT1][FAT2]...[根目录区][数据区]
 * 数据区按簇划分，簇号从 2 开始（0 和 1 是保留值）。
 */
#include "fat16.h"
#include "ata.h"
#include "string.h"

#define SECTOR_SIZE          512u
#define DIR_ENTRY_SIZE       32u
#define DIR_ENTRIES_PER_SEC  (SECTOR_SIZE / DIR_ENTRY_SIZE)
#define FAT16_MIN_CLUSTERS   4085u    /* 低于此值应为 FAT12 */
#define FAT16_MAX_CLUSTERS   65524u   /* 高于此值应为 FAT32 */
#define FAT16_END_OF_CHAIN   0xFFF8u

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

typedef struct {
    int      is_root;
    uint32_t cluster;
    uint32_t sector_index;
    uint32_t sector_limit;
    uint32_t lba;
    uint32_t entry_index;
} dir_iter_t;

static fs_info_t info;

static uint32_t fat_start_sector;
static uint32_t root_start_sector;
static uint32_t root_sectors;
static uint32_t data_start_sector;

/* 目录与 FAT 各用一份缓冲，避免迭代目录的过程中被 FAT 读取覆盖 */
static uint8_t dir_buffer[SECTOR_SIZE] = { 0 };
static uint8_t fat_buffer[SECTOR_SIZE] = { 0 };

static int read_sector(uint32_t lba, uint8_t *buffer)
{
    return ata_read(lba, 1, buffer);
}

static uint32_t cluster_to_sector(uint32_t cluster)
{
    return data_start_sector + (cluster - 2) * info.sectors_per_cluster;
}

static uint32_t dirent_cluster(const fat16_dirent_t *entry)
{
    return (uint32_t)entry->cluster_low | ((uint32_t)entry->cluster_high << 16);
}

/* 取簇链中的下一个簇；到达链尾或链损坏返回 -1 */
static int fat_next_cluster(uint32_t cluster)
{
    uint32_t fat_offset = cluster * 2;
    uint32_t sector     = fat_start_sector + fat_offset / SECTOR_SIZE;
    uint32_t offset     = fat_offset % SECTOR_SIZE;

    if (read_sector(sector, fat_buffer) != 0) {
        return -1;
    }
    uint16_t value = (uint16_t)(fat_buffer[offset] | (fat_buffer[offset + 1] << 8));
    if (value >= FAT16_END_OF_CHAIN || value == 0) {
        return -1;
    }
    return (int)value;
}

static void dirent_name(const fat16_dirent_t *entry, char *out)
{
    int length = 0;

    for (int i = 0; i < 8 && entry->name[i] != ' '; i++) {
        out[length++] = (char)entry->name[i];
    }
    if (entry->ext[0] != ' ') {
        out[length++] = '.';
        for (int i = 0; i < 3 && entry->ext[i] != ' '; i++) {
            out[length++] = (char)entry->ext[i];
        }
    }
    out[length] = '\0';
}

static void dir_iter_begin(dir_iter_t *iter, uint32_t first_cluster)
{
    iter->entry_index  = DIR_ENTRIES_PER_SEC;   /* 触发首次读扇区 */
    iter->sector_index = 0;

    if (first_cluster < 2) {
        iter->is_root      = 1;
        iter->cluster      = 0;
        iter->sector_limit = root_sectors;
        iter->lba          = root_start_sector;
    } else {
        iter->is_root      = 0;
        iter->cluster      = first_cluster;
        iter->sector_limit = info.sectors_per_cluster;
        iter->lba          = cluster_to_sector(first_cluster);
    }
}

static int dir_iter_load(dir_iter_t *iter)
{
    if (iter->sector_index >= iter->sector_limit) {
        if (iter->is_root) {
            return -1;
        }
        int next = fat_next_cluster(iter->cluster);
        if (next < 0) {
            return -1;
        }
        iter->cluster      = (uint32_t)next;
        iter->lba          = cluster_to_sector(iter->cluster);
        iter->sector_index = 0;
    }

    if (read_sector(iter->lba + iter->sector_index, dir_buffer) != 0) {
        return -1;
    }
    iter->sector_index++;
    iter->entry_index = 0;
    return 0;
}

/* 返回下一个有效条目；目录结束返回 NULL */
static const fat16_dirent_t *dir_iter_next(dir_iter_t *iter)
{
    for (;;) {
        if (iter->entry_index >= DIR_ENTRIES_PER_SEC) {
            if (dir_iter_load(iter) != 0) {
                return NULL;
            }
        }

        const fat16_dirent_t *entry =
            (const fat16_dirent_t *)(dir_buffer + iter->entry_index * DIR_ENTRY_SIZE);
        iter->entry_index++;

        if (entry->name[0] == 0x00) {
            return NULL;                  /* 目录项结束标记 */
        }
        if (entry->name[0] == 0xE5) {
            continue;                     /* 已删除 */
        }
        if (entry->attr == 0x0F) {
            continue;                     /* 长文件名项，暂不支持 */
        }
        return entry;
    }
}

static int dirent_is_dot(const fat16_dirent_t *entry)
{
    return entry->name[0] == '.' && (entry->name[1] == ' ' || entry->name[1] == '.');
}

/* 在指定目录里按名字查找（忽略大小写） */
static int dir_find(uint32_t first_cluster, const char *name, fat16_dirent_t *out)
{
    dir_iter_t iter;
    dir_iter_begin(&iter, first_cluster);

    const fat16_dirent_t *entry;
    while ((entry = dir_iter_next(&iter)) != NULL) {
        char entry_name[FS_NAME_MAX];
        dirent_name(entry, entry_name);
        if (strcasecmp(entry_name, name) == 0) {
            *out = *entry;
            return 0;
        }
    }
    return -1;
}

/* 解析 "/A/B/C" 形式的路径，结果写入 out。成功返回 0 */
static int path_resolve(const char *path, fat16_dirent_t *out)
{
    char buffer[FS_PATH_MAX];
    size_t length = strlen(path);

    if (length == 0 || length >= FS_PATH_MAX) {
        return -1;
    }
    memcpy(buffer, path, length + 1);

    char *cursor = buffer;
    while (*cursor == '/') {
        cursor++;
    }
    if (*cursor == '\0') {
        return -1;                        /* 根目录本身不是文件/目录条目 */
    }

    uint32_t current = 0;                 /* 0 表示根目录 */
    for (;;) {
        char *slash = strchr(cursor, '/');
        if (slash != NULL) {
            *slash = '\0';
        }
        if (*cursor == '\0') {
            if (slash == NULL) {
                return -1;
            }
            cursor = slash + 1;
            continue;
        }

        fat16_dirent_t found;
        if (dir_find(current, cursor, &found) != 0) {
            return -1;
        }

        if (slash == NULL) {
            *out = found;
            return 0;
        }
        if ((found.attr & FS_ATTR_DIR) == 0) {
            return -1;                    /* 中间分量不是目录 */
        }
        current = dirent_cluster(&found);
        cursor  = slash + 1;
    }
}

int fs_init(void)
{
    memset(&info, 0, sizeof(info));

    if (!ata_device()->present) {
        return -1;
    }
    if (read_sector(0, dir_buffer) != 0) {
        return -1;
    }

    const fat16_bpb_t *bpb = (const fat16_bpb_t *)dir_buffer;
    if (bpb->bytes_per_sector != SECTOR_SIZE) {
        return -1;
    }
    if (bpb->sectors_per_cluster == 0 || bpb->fat_size == 0 || bpb->num_fats == 0) {
        return -1;
    }

    info.bytes_per_sector    = bpb->bytes_per_sector;
    info.sectors_per_cluster = bpb->sectors_per_cluster;
    info.total_sectors = (bpb->total_sectors16 != 0)
                             ? bpb->total_sectors16
                             : bpb->total_sectors32;

    fat_start_sector  = bpb->reserved_sectors;
    root_start_sector = fat_start_sector + (uint32_t)bpb->num_fats * bpb->fat_size;
    root_sectors      = ((uint32_t)bpb->root_entries * DIR_ENTRY_SIZE + SECTOR_SIZE - 1) / SECTOR_SIZE;
    data_start_sector = root_start_sector + root_sectors;

    if (info.total_sectors <= data_start_sector) {
        return -1;
    }
    info.cluster_count = (info.total_sectors - data_start_sector) / info.sectors_per_cluster;
    info.cluster_bytes = (uint32_t)info.sectors_per_cluster * SECTOR_SIZE;

    if (info.cluster_count < FAT16_MIN_CLUSTERS || info.cluster_count > FAT16_MAX_CLUSTERS) {
        return -1;                        /* 不是 FAT16 */
    }

    info.mounted = 1;

    /* 卷标是根目录里属性为 0x08 的那一项，不是 BPB 里的 OEM 字段 */
    memcpy(info.volume_label, "NO NAME    ", 11);
    info.volume_label[11] = '\0';

    dir_iter_t iter;
    dir_iter_begin(&iter, 0);
    const fat16_dirent_t *entry;
    while ((entry = dir_iter_next(&iter)) != NULL) {
        if ((entry->attr & FS_ATTR_VOLUME) != 0) {
            for (int i = 0; i < 11; i++) {
                info.volume_label[i] = (char)entry->name[i];
            }
            for (int i = 10; i >= 0 && info.volume_label[i] == ' '; i--) {
                info.volume_label[i] = '\0';
            }
            break;
        }
    }
    return 0;
}

const fs_info_t *fs_get_info(void)
{
    return &info;
}

int fs_list(const char *path, fs_entry_t *entries, int max_entries)
{
    if (!info.mounted || entries == NULL || max_entries <= 0) {
        return -1;
    }

    uint32_t start_cluster = 0;
    if (path != NULL && path[0] != '\0' && strcmp(path, "/") != 0) {
        fat16_dirent_t directory;
        if (path_resolve(path, &directory) != 0) {
            return -1;
        }
        if ((directory.attr & FS_ATTR_DIR) == 0) {
            return -1;
        }
        start_cluster = dirent_cluster(&directory);
    }

    dir_iter_t iter;
    dir_iter_begin(&iter, start_cluster);

    int count = 0;
    const fat16_dirent_t *entry;
    while ((entry = dir_iter_next(&iter)) != NULL) {
        if ((entry->attr & FS_ATTR_VOLUME) != 0 || dirent_is_dot(entry)) {
            continue;
        }
        if (count >= max_entries) {
            break;
        }
        dirent_name(entry, entries[count].name);
        entries[count].size = entry->size;
        entries[count].attr = entry->attr;
        count++;
    }
    return count;
}

int fs_stat(const char *path, fs_entry_t *out)
{
    fat16_dirent_t entry;

    if (!info.mounted || out == NULL) {
        return -1;
    }
    if (path_resolve(path, &entry) != 0) {
        return -1;
    }
    dirent_name(&entry, out->name);
    out->size = entry.size;
    out->attr = entry.attr;
    return 0;
}

int fs_read(const char *path, void *buffer, uint32_t max_bytes)
{
    fat16_dirent_t entry;

    if (!info.mounted || buffer == NULL) {
        return -1;
    }
    if (path_resolve(path, &entry) != 0 || (entry.attr & FS_ATTR_DIR) != 0) {
        return -1;
    }

    uint32_t remaining = (entry.size < max_bytes) ? entry.size : max_bytes;
    uint32_t cluster   = dirent_cluster(&entry);
    uint8_t *out       = (uint8_t *)buffer;
    uint32_t copied    = 0;

    while (copied < remaining && cluster >= 2) {
        uint32_t lba = cluster_to_sector(cluster);

        for (uint32_t sector = 0; sector < info.sectors_per_cluster && copied < remaining; sector++) {
            if (read_sector(lba + sector, dir_buffer) != 0) {
                return -1;
            }
            uint32_t chunk = remaining - copied;
            if (chunk > SECTOR_SIZE) {
                chunk = SECTOR_SIZE;
            }
            memcpy(out + copied, dir_buffer, chunk);
            copied += chunk;
        }

        if (copied < remaining) {
            int next = fat_next_cluster(cluster);
            if (next < 0) {
                break;
            }
            cluster = (uint32_t)next;
        }
    }
    return (int)copied;
}
