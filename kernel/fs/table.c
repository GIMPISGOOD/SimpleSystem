/* table.c — FAT 表操作：读表项、写表项、分配/释放簇、遍历簇链
 *
 * 一律"读一个扇区 -> 改 2 字节 -> 写回"，不缓存整表：表可能有几百 KiB，
 * 而这个系统的所有缓冲都是静态分配的。
 * 任何一次修改都同时写回所有 FAT 副本，避免两个副本各说各话。
 */
#include "fs_internal.h"

static uint8_t fat_buffer[SECTOR_SIZE];

static void fat_entry_location(uint32_t cluster, uint32_t *lba, uint32_t *offset)
{
    uint32_t byte_offset = cluster * 2;
    *lba = g_fat.fat_start + byte_offset / SECTOR_SIZE;
    *offset = byte_offset % SECTOR_SIZE;
}

int fat_get(uint32_t cluster, uint16_t *value)
{
    uint32_t lba, offset;

    fat_entry_location(cluster, &lba, &offset);
    if (fs_read_sector(lba, fat_buffer) != 0) {
        return FS_ERR_IO;
    }
    *value = (uint16_t)(fat_buffer[offset] | (fat_buffer[offset + 1] << 8));
    return FS_OK;
}

int fat_set(uint32_t cluster, uint16_t value)
{
    uint32_t lba, offset;

    fat_entry_location(cluster, &lba, &offset);
    if (fs_read_sector(lba, fat_buffer) != 0) {
        return FS_ERR_IO;
    }
    fat_buffer[offset] = (uint8_t)(value & 0xFF);
    fat_buffer[offset + 1] = (uint8_t)(value >> 8);

    for (uint8_t copy = 0; copy < g_fat.num_fats; copy++) {
        if (fs_write_sector(lba + (uint32_t)copy * g_fat.fat_sectors, fat_buffer) != 0) {
            return FS_ERR_IO;
        }
    }
    return FS_OK;
}

int fat_next_cluster(uint32_t cluster)
{
    uint16_t value;

    if (fat_get(cluster, &value) != FS_OK) {
        return -1;
    }
    if (value < 2 || value >= FAT16_END_OF_CHAIN) {
        return -1;
    }
    return (int)value;
}

int fat_alloc_cluster(void)
{
    uint32_t per_sector = SECTOR_SIZE / 2;

    for (uint32_t sector = 0; sector < g_fat.fat_sectors; sector++) {
        uint32_t lba = g_fat.fat_start + sector;
        if (fs_read_sector(lba, fat_buffer) != 0) {
            return -1;
        }
        for (uint32_t i = 0; i < per_sector; i++) {
            uint32_t cluster = sector * per_sector + i;
            if (cluster < 2) {
                continue;
            }
            if (cluster >= g_fat.cluster_count + 2u) {
                return -1;
            }
            uint16_t value = (uint16_t)(fat_buffer[i * 2] | (fat_buffer[i * 2 + 1] << 8));
            if (value != FAT16_FREE) {
                continue;
            }
            fat_buffer[i * 2] = 0xFF;
            fat_buffer[i * 2 + 1] = 0xFF;
            for (uint8_t copy = 0; copy < g_fat.num_fats; copy++) {
                if (fs_write_sector(lba + (uint32_t)copy * g_fat.fat_sectors, fat_buffer) != 0) {
                    return -1;
                }
            }
            return (int)cluster;
        }
    }
    return -1;
}

int fat_free_chain(uint32_t cluster)
{
    uint32_t guard = 0;

    while (cluster >= 2 && guard++ <= g_fat.cluster_count) {
        uint16_t value;
        if (fat_get(cluster, &value) != FS_OK) {
            return FS_ERR_IO;
        }
        if (fat_set(cluster, FAT16_FREE) != FS_OK) {
            return FS_ERR_IO;
        }
        if (value < 2 || value >= FAT16_END_OF_CHAIN) {
            break;
        }
        cluster = value;
    }
    return FS_OK;
}
