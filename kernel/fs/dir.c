/* dir.c — 目录结构：遍历、槽位读写、查找、扩簇、删除
 *
 * 目录在 FAT 里就是"一串 32 字节的记录"，特殊之处只有两个：
 *   1. 根目录的形态由变体决定：FAT16 是一块固定大小的区域（不是簇链），
 *      FAT32 是一条从 BPB_RootClus 开始的普通簇链；
 *   2. 长名是紧挨在短名条目之前的若干条伪条目，见 name.c。
 *
 * 本文件只关心"第 N 条记录在哪个扇区的哪个偏移"，不关心记录里的名字怎么编码。
 * 目录句柄用 0 表示"根目录"——变体差异全部收在 dir_iter_begin / dir_slot_location /
 * dir_extend 这三个函数里，上层的路径解析因此完全不知道盘是哪种 FAT。
 */
#include "fs_internal.h"

/* 目录遍历与槽位读改写各用一份缓冲，避免迭代途中被写操作覆盖 */
static uint8_t dir_buffer[SECTOR_SIZE];
static uint8_t write_buffer[SECTOR_SIZE];

/* ------------------------------------------------------------ 目录链 */

/* 目录链的末簇与簇数。FAT16 的根目录没有簇链，调用方必须先排除。 */
static int dir_chain_end(uint32_t first_cluster, uint32_t *last, uint32_t *count)
{
    uint32_t cluster = first_cluster;
    uint32_t seen = 1;

    *last = first_cluster;
    for (;;) {
        int next = fat_next_cluster(cluster);
        if (next < 0) {
            break;
        }
        cluster = (uint32_t)next;
        *last = cluster;
        if (++seen > g_fat.cluster_count) {
            return FS_ERR_IO;                /* 链里成环了 */
        }
    }
    *count = seen;
    return FS_OK;
}

/* ------------------------------------------------------------ 目录遍历 */

static int dir_iter_load(dir_iter_t *iter)
{
    if (iter->sector_index >= iter->sector_limit) {
        if (iter->is_root) {
            return FS_ERR_IO;                /* FAT16 的固定根目录读完了 */
        }
        int next = fat_next_cluster(iter->cluster);
        if (next < 0) {
            return FS_ERR_IO;                /* 簇链到头 = 目录结束 */
        }
        iter->cluster = (uint32_t)next;
        iter->lba = fs_cluster_to_sector(iter->cluster);
        iter->sector_index = 0;
    }

    if (fs_read_sector(iter->lba + iter->sector_index, dir_buffer) != 0) {
        return FS_ERR_IO;
    }
    iter->sector_index++;
    iter->entry_index = 0;
    return FS_OK;
}

void dir_iter_begin(dir_iter_t *iter, uint32_t first_cluster)
{
    iter->entry_index = DIR_ENTRIES_PER_SEC;   /* 触发首次读扇区 */
    iter->sector_index = 0;
    iter->logical_index = 0;
    iter->lfn_count = 0;
    iter->lfn_checksum = 0;
    memset(iter->lfn_chars, 0, sizeof(iter->lfn_chars));

    if (first_cluster < 2 && !g_fat.is_fat32) {
        iter->is_root = 1;                     /* FAT16：固定大小的根目录区 */
        iter->cluster = 0;
        iter->sector_limit = g_fat.root_sectors;
        iter->lba = g_fat.root_start;
    } else {
        uint32_t start = (first_cluster >= 2) ? first_cluster : g_fat.root_cluster;
        iter->is_root = 0;
        iter->cluster = start;
        iter->sector_limit = g_fat.sectors_per_cluster;
        iter->lba = fs_cluster_to_sector(start);
    }
}

/* 返回原始 32 字节条目；目录读完返回 NULL */
const uint8_t *dir_iter_raw(dir_iter_t *iter, uint32_t *logical_index)
{
    if (iter->entry_index >= DIR_ENTRIES_PER_SEC) {
        if (dir_iter_load(iter) != FS_OK) {
            return NULL;
        }
    }
    const uint8_t *raw = dir_buffer + iter->entry_index * DIR_ENTRY_SIZE;
    *logical_index = iter->logical_index;
    iter->logical_index++;
    iter->entry_index++;
    return raw;
}

/* 取下一个有效条目；目录结束返回 0 */
int dir_iter_next(dir_iter_t *iter, dir_entry_t *out)
{
    for (;;) {
        uint32_t index;
        const uint8_t *raw = dir_iter_raw(iter, &index);
        if (raw == NULL) {
            return 0;
        }
        if (raw[0] == 0x00) {
            return 0;                            /* 目录项结束标记 */
        }
        if (raw[0] == 0xE5) {
            iter->lfn_count = 0;                 /* 已删除：打断 LFN 序列 */
            continue;
        }
        const fat_dirent_t *entry = (const fat_dirent_t *)raw;
        if (entry->attr == ATTR_LFN) {
            name_collect_lfn(iter, raw, index);
            continue;
        }
        name_build_entry(iter, raw, index, out);
        return 1;
    }
}

int is_dot_entry(const dir_entry_t *entry)
{
    if (entry->short_name[0] != '.') {
        return 0;
    }
    if (entry->short_name[1] == '\0') {
        return 1;
    }
    return entry->short_name[1] == '.' && entry->short_name[2] == '\0';
}

/* 在目录里按名字查找（长名与短名都试） */
int dir_find(uint32_t first_cluster, const char *name, dir_entry_t *out)
{
    dir_iter_t iter;
    dir_entry_t entry;

    dir_iter_begin(&iter, first_cluster);
    while (dir_iter_next(&iter, &entry)) {
        if (entry.attr & FS_ATTR_VOLUME) {
            continue;
        }
        if (is_dot_entry(&entry)) {
            continue;
        }
        if (strcasecmp(entry.name, name) == 0 || strcasecmp(entry.short_name, name) == 0) {
            *out = entry;
            return FS_OK;
        }
    }
    return FS_ERR_NOT_FOUND;
}

/* ------------------------------------------------------------ 目录写入 */

/* 逻辑序号 -> 扇区号 + 扇区内字节偏移 */
static int dir_slot_location(uint32_t first_cluster, uint32_t index,
                             uint32_t *lba_out, uint32_t *offset_out)
{
    uint32_t sector_index = index / DIR_ENTRIES_PER_SEC;
    uint32_t entry_index  = index % DIR_ENTRIES_PER_SEC;

    if (first_cluster < 2) {
        if (!g_fat.is_fat32) {
            if (sector_index >= g_fat.root_sectors) {
                return FS_ERR_NO_SPACE;      /* FAT16 的根目录是固定区域，满了就满了 */
            }
            *lba_out = g_fat.root_start + sector_index;
            *offset_out = entry_index * DIR_ENTRY_SIZE;
            return FS_OK;
        }
        first_cluster = g_fat.root_cluster;  /* FAT32 的根目录也是簇链 */
    }

    uint32_t cluster = first_cluster;
    uint32_t remaining = sector_index;
    while (remaining >= g_fat.sectors_per_cluster) {
        int next = fat_next_cluster(cluster);
        if (next < 0) {
            return FS_ERR_NO_SPACE;          /* 越过目录链末端 */
        }
        cluster = (uint32_t)next;
        remaining -= g_fat.sectors_per_cluster;
    }
    *lba_out = fs_cluster_to_sector(cluster) + remaining;
    *offset_out = entry_index * DIR_ENTRY_SIZE;
    return FS_OK;
}

int dir_write_slot(uint32_t first_cluster, uint32_t index, const uint8_t *entry)
{
    uint32_t lba, offset;

    if (dir_slot_location(first_cluster, index, &lba, &offset) != FS_OK) {
        return FS_ERR_IO;
    }
    if (fs_read_sector(lba, dir_buffer) != 0) {
        return FS_ERR_IO;
    }
    memcpy(dir_buffer + offset, entry, DIR_ENTRY_SIZE);
    if (fs_write_sector(lba, dir_buffer) != 0) {
        return FS_ERR_IO;
    }
    return FS_OK;
}

static int dir_mark_deleted(uint32_t first_cluster, uint32_t index)
{
    uint32_t lba, offset;

    if (dir_slot_location(first_cluster, index, &lba, &offset) != FS_OK) {
        return FS_ERR_IO;
    }
    if (fs_read_sector(lba, dir_buffer) != 0) {
        return FS_ERR_IO;
    }
    dir_buffer[offset] = 0xE5;
    if (fs_write_sector(lba, dir_buffer) != 0) {
        return FS_ERR_IO;
    }
    return FS_OK;
}

/* 在目录里预约一段连续 needed 个空槽，不够就扩簇。
 *
 * 关键在于"扩在哪里"：目录里第一个 0x00 就是结束标记，遍历到它就停——所以
 * 新条目必须紧接在最后一个有效条目之后，不能绕过中间那段 0x00 去用更靠后的
 * 槽位。做法是：先找一段空槽，如果这段一直延伸到目录末尾（或者目录整个满了），
 * 就顺着末尾扩簇，仍从这段空槽的起点开始写。
 *
 * 反例（曾经就是这么错的）：簇里只剩 12 个空槽、要放 21 条目录项时，直接扩两
 * 个簇从新簇开头写，前面 12 个槽位留着 0x00 没动——目录项就"藏在"结束标记
 * 后面，ls 和查找全都看不见它。
 *
 * 返回值：FS_OK 时 *start_index 是那段连续空槽的首个逻辑序号。 */
int dir_reserve_run(uint32_t first_cluster, uint32_t needed, uint32_t *start_index)
{
    dir_iter_t iter;
    uint32_t per_cluster = (uint32_t)g_fat.sectors_per_cluster * DIR_ENTRIES_PER_SEC;
    uint32_t run = 0;
    uint32_t run_start = 0;
    uint32_t total = 0;
    uint32_t index;

    dir_iter_begin(&iter, first_cluster);
    for (;;) {
        const uint8_t *raw = dir_iter_raw(&iter, &index);
        if (raw == NULL) {
            break;                            /* 簇链到头 */
        }
        total = index + 1;
        if (raw[0] == 0x00 || raw[0] == 0xE5) {
            if (run == 0) {
                run_start = index;
            }
            if (++run >= needed) {
                *start_index = run_start;
                return FS_OK;
            }
        } else {
            run = 0;
        }
    }

    if (run == 0) {
        run_start = total;                    /* 目录整个是满的：从链末尾开始扩 */
    }
    while (run < needed) {
        uint32_t new_index;

        if (dir_extend(first_cluster, &new_index) != FS_OK) {
            return FS_ERR_NO_SPACE;           /* FAT16 的固定根目录扩不了 */
        }
        if (new_index != total) {
            return FS_ERR_IO;                 /* 扩簇位置与预期不符，结构异常 */
        }
        total += per_cluster;
        run += per_cluster;
    }
    *start_index = run_start;
    return FS_OK;
}

/* 目录扩一个簇；返回新簇第一个槽的逻辑序号 */
int dir_extend(uint32_t first_cluster, uint32_t *new_index)
{
    uint32_t last;
    uint32_t count = 0;

    if (first_cluster < 2) {
        if (!g_fat.is_fat32) {
            return FS_ERR_NO_SPACE;          /* FAT16 根目录大小固定，无法扩展 */
        }
        first_cluster = g_fat.root_cluster;
    }
    if (dir_chain_end(first_cluster, &last, &count) != FS_OK) {
        return FS_ERR_IO;
    }

    int fresh = fat_alloc_cluster();
    if (fresh < 0) {
        return FS_ERR_NO_SPACE;
    }
    if (fat_set(last, (uint32_t)fresh) != FS_OK) {
        fat_free_chain((uint32_t)fresh);
        return FS_ERR_IO;
    }

    /* 新簇必须是零：非零内容会被当成有效目录项 */
    memset(write_buffer, 0, SECTOR_SIZE);
    for (uint32_t sector = 0; sector < g_fat.sectors_per_cluster; sector++) {
        if (fs_write_sector(fs_cluster_to_sector((uint32_t)fresh) + sector, write_buffer) != 0) {
            return FS_ERR_IO;
        }
    }

    *new_index = count * g_fat.sectors_per_cluster * DIR_ENTRIES_PER_SEC;
    return FS_OK;
}

/* 把条目（连同它的 LFN 序列）标记为已删除，**但不碰数据簇**。
 *
 * 改名用这个：簇链的所有权已经转给新条目了，释放它等于把文件数据删掉。
 * dir_delete_entry 在这个基础上再释放簇链。 */
int dir_unlink_entry(uint32_t dir_cluster, const dir_entry_t *entry)
{
    int status;

    for (int i = 0; i < entry->lfn_count; i++) {
        status = dir_mark_deleted(dir_cluster, entry->lfn_indices[i]);
        if (status != FS_OK) {
            return status;
        }
    }
    return dir_mark_deleted(dir_cluster, entry->short_index);
}

/* 把条目（连同它的 LFN 序列）标记为已删除，并释放数据簇 */
int dir_delete_entry(uint32_t dir_cluster, const dir_entry_t *entry)
{
    int status = dir_unlink_entry(dir_cluster, entry);

    if (status != FS_OK) {
        return status;
    }
    if (entry->cluster >= 2) {
        return fat_free_chain(entry->cluster);
    }
    return FS_OK;
}

/* 把一整簇写零。新建目录时用：空目录的内容必须是"全零 = 没有条目"，
 * 否则会把上一个文件残留的目录项当成有效记录。 */
int dir_clear_cluster(uint32_t cluster)
{
    memset(write_buffer, 0, SECTOR_SIZE);
    for (uint32_t sector = 0; sector < g_fat.sectors_per_cluster; sector++) {
        if (fs_write_sector(fs_cluster_to_sector(cluster) + sector, write_buffer) != 0) {
            return FS_ERR_IO;
        }
    }
    return FS_OK;
}

/* 目录里除了 "." 和 ".." 还有别的东西吗 */
int dir_is_empty(uint32_t cluster)
{
    dir_iter_t iter;
    dir_entry_t entry;

    dir_iter_begin(&iter, cluster);
    while (dir_iter_next(&iter, &entry)) {
        if (is_dot_entry(&entry) || (entry.attr & FS_ATTR_VOLUME) != 0) {
            continue;
        }
        return 0;
    }
    return 1;
}
