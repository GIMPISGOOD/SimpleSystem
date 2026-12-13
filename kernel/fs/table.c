/* table.c — FAT 表操作：读表项、写表项、分配/释放簇、遍历簇链、FSInfo
 *
 * 表项宽度是变体的第一个分叉：FAT16 是 2 字节（最多 65524 个簇），FAT32 是
 * 4 字节里的**低 28 位**，高 4 位是保留位。写入时只改低 28 位、把原来的高 4 位
 * OR 回去——这一条是整个 FAT32 支持里最容易写坏盘的地方：整字覆写会把别的
 * 工具留下的保留位抹掉。
 *
 * 缓存策略：手里只有一页 FAT 扇区的写回缓存（FAT32 的表有 500 KiB，整个装不进
 * 静态缓冲），外加一页 FSInfo。分配起点（alloc_hint）来自 FSInfo 的 next_free，
 * 连续写大文件时每次分配都落在同一个 FAT 扇区里，于是"读一页、改一项、写两份"
 * 这套动作对 128 个簇只发生一次，而不是 128 次。两处缓存都在 `fat_sync()` 里
 * 落盘，由 api.c 在每个对外接口的出口调用一次。
 *
 * 为什么能这么攒：这个系统本来就没有崩溃一致性（见 README 的"范围"），
 * 掉电最坏留下孤儿簇；把一页脏 FAT 攒到操作结束再写，不改变这条边界。
 */
#include "fs_internal.h"

static uint8_t fat_buffer[SECTOR_SIZE];
static uint32_t fat_buffer_sector;   /* 缓存的是第几个 FAT 扇区（相对 fat_start） */
static int      fat_buffer_valid;
static int      fat_buffer_dirty;

static uint8_t fsinfo_buffer[SECTOR_SIZE];
static int      fsinfo_present;      /* FAT32 且 FSInfo 扇区读到了 */
static int      fsinfo_dirty;
static int      free_known;          /* free_count 是否可信 */
static uint32_t free_count;          /* 空闲簇数（仅当 free_known） */
static uint32_t alloc_hint;          /* 下一次分配的扫描起点 */

/* ------------------------------------------------------------ 表项编解码 */

static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void write_le16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)(value & 0xFF);
    p[1] = (uint8_t)(value >> 8);
}

static void write_le32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value & 0xFF);
    p[1] = (uint8_t)((value >> 8) & 0xFF);
    p[2] = (uint8_t)((value >> 16) & 0xFF);
    p[3] = (uint8_t)((value >> 24) & 0xFF);
}

static uint32_t entries_per_sector(void)
{
    return SECTOR_SIZE / fat_entry_bytes();
}

/* 从缓存里的 FAT 扇区取第 index 项 */
static uint32_t entry_read(const uint8_t *sector, uint32_t index)
{
    if (g_fat.is_fat32) {
        return read_le32(sector + index * 4u) & 0x0FFFFFFFu;
    }
    return read_le16(sector + index * 2u);
}

/* 写回一个表项。FAT32 保留高 4 位：读-改-写能同时保住别人的保留字段
 * 和 FAT[0]/FAT[1] 里的介质描述符高位。 */
static void entry_write(uint8_t *sector, uint32_t index, uint32_t value)
{
    if (g_fat.is_fat32) {
        uint32_t old = read_le32(sector + index * 4u);
        write_le32(sector + index * 4u, (old & 0xF0000000u) | (value & 0x0FFFFFFFu));
    } else {
        write_le16(sector + index * 2u, (uint16_t)(value & 0xFFFFu));
    }
}

/* 表项所在的 FAT 扇区号（相对 fat_start）与扇区内字节偏移 */
static int fat_entry_location(uint32_t cluster, uint32_t *sector, uint32_t *offset)
{
    uint32_t byte_offset = cluster * fat_entry_bytes();

    *sector = byte_offset / SECTOR_SIZE;
    *offset = byte_offset % SECTOR_SIZE;
    return (*sector < g_fat.fat_sectors) ? FS_OK : FS_ERR_IO;
}

/* ------------------------------------------------------------ FAT 扇区缓存 */

/* 把缓存里的 FAT 扇区写回所有副本。失败时保留 dirty，下次再试。 */
static int fat_flush(void)
{
    if (!fat_buffer_dirty) {
        return FS_OK;
    }
    for (uint8_t copy = 0; copy < g_fat.num_fats; copy++) {
        uint32_t lba = g_fat.fat_start + fat_buffer_sector
                     + (uint32_t)copy * g_fat.fat_sectors;
        if (fs_write_sector(lba, fat_buffer) != 0) {
            return FS_ERR_IO;
        }
    }
    fat_buffer_dirty = 0;
    return FS_OK;
}

/* 取出第 sector 个 FAT 扇区放进缓存（换扇区前先把脏页落盘） */
static int fat_load(uint32_t sector)
{
    if (sector >= g_fat.fat_sectors) {
        return FS_ERR_IO;
    }
    if (fat_buffer_valid && fat_buffer_sector == sector) {
        return FS_OK;
    }
    if (fat_flush() != FS_OK) {
        return FS_ERR_IO;
    }
    if (fs_read_sector(g_fat.fat_start + sector, fat_buffer) != 0) {
        fat_buffer_valid = 0;
        return FS_ERR_IO;
    }
    fat_buffer_sector = sector;
    fat_buffer_valid = 1;
    return FS_OK;
}

/* ------------------------------------------------------------ FSInfo */

/* FSInfo 只是"空闲数 + 分配起点"的提示，攒到 fat_sync 再写。 */
static void fsinfo_touch(void)
{
    if (fsinfo_present) {
        fsinfo_dirty = 1;
    }
}

static int fsinfo_flush(void)
{
    fat_fsinfo_t *fsinfo;

    if (!fsinfo_present || !fsinfo_dirty) {
        return FS_OK;
    }
    fsinfo = (fat_fsinfo_t *)fsinfo_buffer;
    fsinfo->lead_signature   = FSINFO_LEAD_SIGNATURE;
    fsinfo->struct_signature = FSINFO_STRUCT_SIGNATURE;
    fsinfo->free_count = free_known ? free_count : FSINFO_UNKNOWN;
    fsinfo->next_free  = (alloc_hint >= 2 && alloc_hint < fat_cluster_limit())
                             ? alloc_hint
                             : FSINFO_UNKNOWN;
    fsinfo->trail_signature = FSINFO_TRAIL_SIGNATURE;

    if (fs_write_sector(g_fat.fsinfo_sector, fsinfo_buffer) != 0) {
        return FS_ERR_IO;
    }
    fsinfo_dirty = 0;
    return FS_OK;
}

/* 扫全表统计空闲簇。FSInfo 不可信时才走这条路（每 512 个簇读一个扇区）。 */
static int fat_scan_free(uint32_t *out)
{
    uint32_t per_sector = entries_per_sector();
    uint32_t limit = fat_cluster_limit();
    uint32_t count = 0;

    *out = 0;
    for (uint32_t sector = 0; sector < g_fat.fat_sectors; sector++) {
        uint32_t base = sector * per_sector;

        if (base >= limit) {
            break;
        }
        if (fat_load(sector) != FS_OK) {
            return FS_ERR_IO;
        }
        for (uint32_t index = 0; index < per_sector; index++) {
            uint32_t cluster = base + index;
            if (cluster < 2) {
                continue;
            }
            if (cluster >= limit) {
                break;
            }
            if (entry_read(fat_buffer, index) == FAT_FREE) {
                count++;
            }
        }
    }
    *out = count;
    return FS_OK;
}

/* ------------------------------------------------------------ 对外接口 */

int fat_init(void)
{
    fsinfo_present = 0;
    fsinfo_dirty = 0;
    free_known = 0;
    free_count = 0;
    alloc_hint = 2;
    fat_buffer_valid = 0;
    fat_buffer_dirty = 0;
    fat_buffer_sector = 0;

    if (!g_fat.is_fat32 || g_fat.fsinfo_sector == 0) {
        return FS_OK;                        /* FAT16 没有 FSInfo，空闲数按需现扫 */
    }
    if (fs_read_sector(g_fat.fsinfo_sector, fsinfo_buffer) != 0) {
        return FS_ERR_IO;
    }

    const fat_fsinfo_t *fsinfo = (const fat_fsinfo_t *)fsinfo_buffer;
    if (fsinfo->lead_signature != FSINFO_LEAD_SIGNATURE ||
        fsinfo->struct_signature != FSINFO_STRUCT_SIGNATURE ||
        fsinfo->trail_signature != FSINFO_TRAIL_SIGNATURE) {
        return FS_OK;                        /* 签名不对：不碰它，空闲数改用扫描 */
    }

    fsinfo_present = 1;
    if (fsinfo->free_count != FSINFO_UNKNOWN && fsinfo->free_count <= g_fat.cluster_count) {
        free_count = fsinfo->free_count;
        free_known = 1;
    }
    if (fsinfo->next_free >= 2 && fsinfo->next_free < fat_cluster_limit()) {
        alloc_hint = fsinfo->next_free;
    }
    return FS_OK;
}

int fat_sync(void)
{
    int status = fat_flush();
    int fsinfo_status = fsinfo_flush();

    return (status != FS_OK) ? status : fsinfo_status;
}

int fat_get(uint32_t cluster, uint32_t *value)
{
    uint32_t sector, offset;

    if (fat_entry_location(cluster, &sector, &offset) != FS_OK) {
        return FS_ERR_IO;
    }
    if (fat_load(sector) != FS_OK) {
        return FS_ERR_IO;
    }
    *value = entry_read(fat_buffer, offset / fat_entry_bytes());
    return FS_OK;
}

int fat_set(uint32_t cluster, uint32_t value)
{
    uint32_t sector, offset;

    if (fat_entry_location(cluster, &sector, &offset) != FS_OK) {
        return FS_ERR_IO;
    }
    if (fat_load(sector) != FS_OK) {
        return FS_ERR_IO;
    }
    entry_write(fat_buffer, offset / fat_entry_bytes(), value);
    fat_buffer_dirty = 1;
    return FS_OK;
}

int fat_next_cluster(uint32_t cluster)
{
    uint32_t value;

    if (fat_get(cluster, &value) != FS_OK) {
        return -1;
    }
    if (value < 2 || value >= fat_eoc_min() || value >= fat_cluster_limit()) {
        return -1;
    }
    return (int)value;
}

/* 从 start 起找第一个空闲簇。找不到时 *found = 0 且返回 FS_OK（盘满不是 I/O 错）。 */
static int fat_find_free(uint32_t start, uint32_t *found)
{
    uint32_t per_sector = entries_per_sector();
    uint32_t limit = fat_cluster_limit();
    uint32_t cluster = (start < 2) ? 2 : start;

    *found = 0;
    while (cluster < limit) {
        uint32_t sector = cluster / per_sector;
        uint32_t base = sector * per_sector;

        if (fat_load(sector) != FS_OK) {
            return FS_ERR_IO;
        }
        for (uint32_t index = cluster - base; index < per_sector; index++) {
            if (base + index >= limit) {
                break;
            }
            if (entry_read(fat_buffer, index) == FAT_FREE) {
                *found = base + index;
                return FS_OK;
            }
        }
        cluster = base + per_sector;
    }
    return FS_OK;
}

int fat_alloc_cluster(void)
{
    uint32_t found = 0;

    if (g_fat.cluster_count == 0) {
        return -1;
    }
    if (alloc_hint < 2 || alloc_hint >= fat_cluster_limit()) {
        alloc_hint = 2;
    }

    if (fat_find_free(alloc_hint, &found) != FS_OK) {
        return -1;
    }
    if (found == 0 && alloc_hint > 2) {
        if (fat_find_free(2, &found) != FS_OK || found == 0) {
            return -1;                       /* 提示点之后没有，回绕也没有 = 盘满 */
        }
    }
    if (found == 0) {
        return -1;
    }

    if (fat_set(found, fat_eoc()) != FS_OK) {
        return -1;
    }

    alloc_hint = (found + 1 < fat_cluster_limit()) ? found + 1 : 2;
    if (free_known) {
        if (free_count > 0) {
            free_count--;
        } else {
            free_known = 0;                  /* 计数不可信了，下次现扫 */
        }
    }
    fsinfo_touch();
    return (int)found;
}

int fat_free_chain(uint32_t cluster)
{
    uint32_t guard = 0;

    while (cluster >= 2 && cluster < fat_cluster_limit() &&
           guard++ <= g_fat.cluster_count) {
        uint32_t value;

        if (fat_get(cluster, &value) != FS_OK) {
            return FS_ERR_IO;
        }
        if (fat_set(cluster, FAT_FREE) != FS_OK) {
            return FS_ERR_IO;
        }
        if (free_known && free_count < g_fat.cluster_count) {
            free_count++;
        }
        if (cluster < alloc_hint) {
            alloc_hint = cluster;            /* 刚空出来的簇会被下一个文件用上 */
        }
        if (value < 2 || value >= fat_eoc_min()) {
            break;
        }
        cluster = value;
    }
    fsinfo_touch();
    return FS_OK;
}

int fat_free_count(uint32_t *out)
{
    uint32_t count;

    if (out == NULL || g_fat.cluster_count == 0) {
        return FS_ERR_IO;
    }
    if (g_fat.is_fat32 && free_known) {
        *out = free_count;
        return FS_OK;
    }
    if (fat_scan_free(&count) != FS_OK) {
        return FS_ERR_IO;
    }
    if (g_fat.is_fat32) {
        free_count = count;
        free_known = 1;
    }
    *out = count;
    return FS_OK;
}
