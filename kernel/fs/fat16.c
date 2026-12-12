/* fat16.c — FAT16 读写实现
 *
 * 磁盘布局（单位：扇区）：
 *   [保留区][FAT1][FAT2]...[根目录区][数据区]
 * 数据区按簇划分，簇号从 2 开始（0 和 1 是保留值）。
 *
 * 写入路径的约定：
 *   - 任何一次修改都同时写回所有 FAT 副本；
 *   - FAT 表一律"读扇区 -> 改 2 字节 -> 写回"，不缓存整表；
 *   - 目录项按"连续的若干空槽"整段占用（LFN 序列 + 短名项必须相邻）；
 *   - 不做崩溃一致性保证：写到一半掉电可能留下孤儿簇。
 */
#include "fat16.h"
#include "ata.h"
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

/* LFN 条目里 13 个 UTF-16 码元的位置 */
static const uint8_t lfn_offsets[13] = {
    1, 3, 5, 7, 9,          /* name1：5 个 */
    14, 16, 18, 20, 22, 24, /* name2：6 个 */
    28, 30                  /* name3：2 个 */
};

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

static fs_info_t info;

static uint32_t fat_start_sector;
static uint32_t root_start_sector;
static uint32_t root_sectors;
static uint32_t data_start_sector;

/* 目录 / FAT / 写扇区各用一份缓冲，避免迭代过程中互相覆盖 */
static uint8_t dir_buffer[SECTOR_SIZE];
static uint8_t fat_buffer[SECTOR_SIZE];
static uint8_t write_buffer[SECTOR_SIZE];

/* ------------------------------------------------------------------ 基础 */

static void copy_text(char *dst, const char *src)
{
    memcpy(dst, src, strlen(src) + 1);
}

static int read_sector(uint32_t lba, uint8_t *buffer)
{
    return ata_read(lba, 1, buffer);
}

static int write_sector(uint32_t lba, const uint8_t *buffer)
{
    return ata_write(lba, 1, buffer);
}

static uint32_t cluster_to_sector(uint32_t cluster)
{
    return data_start_sector + (cluster - 2) * info.sectors_per_cluster;
}

static uint32_t dirent_cluster(const fat16_dirent_t *entry)
{
    return (uint32_t)entry->cluster_low | ((uint32_t)entry->cluster_high << 16);
}

/* ------------------------------------------------------------ FAT 表操作 */

static void fat_entry_location(uint32_t cluster, uint32_t *lba, uint32_t *offset)
{
    uint32_t byte_offset = cluster * 2;
    *lba = fat_start_sector + byte_offset / SECTOR_SIZE;
    *offset = byte_offset % SECTOR_SIZE;
}

static int fat_get(uint32_t cluster, uint16_t *value)
{
    uint32_t lba, offset;

    fat_entry_location(cluster, &lba, &offset);
    if (read_sector(lba, fat_buffer) != 0) {
        return FS_ERR_IO;
    }
    *value = (uint16_t)(fat_buffer[offset] | (fat_buffer[offset + 1] << 8));
    return FS_OK;
}

/* 写入一项 FAT，并同步所有副本 */
static int fat_set(uint32_t cluster, uint16_t value)
{
    uint32_t lba, offset;

    fat_entry_location(cluster, &lba, &offset);
    if (read_sector(lba, fat_buffer) != 0) {
        return FS_ERR_IO;
    }
    fat_buffer[offset] = (uint8_t)(value & 0xFF);
    fat_buffer[offset + 1] = (uint8_t)(value >> 8);

    for (uint8_t copy = 0; copy < info.num_fats; copy++) {
        if (write_sector(lba + (uint32_t)copy * info.fat_sectors, fat_buffer) != 0) {
            return FS_ERR_IO;
        }
    }
    return FS_OK;
}

/* 取簇链下一簇；链尾或链损坏返回 -1 */
static int fat_next_cluster(uint32_t cluster)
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

/* 分配一个空闲簇并标记为链尾；失败返回 -1 */
static int fat_alloc_cluster(void)
{
    uint32_t per_sector = SECTOR_SIZE / 2;

    for (uint32_t sector = 0; sector < info.fat_sectors; sector++) {
        uint32_t lba = fat_start_sector + sector;
        if (read_sector(lba, fat_buffer) != 0) {
            return -1;
        }
        for (uint32_t i = 0; i < per_sector; i++) {
            uint32_t cluster = sector * per_sector + i;
            if (cluster < 2) {
                continue;
            }
            if (cluster >= info.cluster_count + 2u) {
                return -1;
            }
            uint16_t value = (uint16_t)(fat_buffer[i * 2] | (fat_buffer[i * 2 + 1] << 8));
            if (value != FAT16_FREE) {
                continue;
            }
            fat_buffer[i * 2] = 0xFF;
            fat_buffer[i * 2 + 1] = 0xFF;
            for (uint8_t copy = 0; copy < info.num_fats; copy++) {
                if (write_sector(lba + (uint32_t)copy * info.fat_sectors, fat_buffer) != 0) {
                    return -1;
                }
            }
            return (int)cluster;
        }
    }
    return -1;
}

/* 释放整条簇链 */
static int fat_free_chain(uint32_t cluster)
{
    uint32_t guard = 0;

    while (cluster >= 2 && guard++ <= info.cluster_count) {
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

/* -------------------------------------------------------------- 名字工具 */

static uint8_t short_name_checksum(const uint8_t *name11)
{
    uint8_t sum = 0;

    for (int i = 0; i < 11; i++) {
        sum = (uint8_t)(((sum & 1) << 7) + (sum >> 1) + name11[i]);
    }
    return sum;
}

/* 把 8.3 的 11 字节原始名转成 "NAME.EXT" */
static void short_name_to_text(const fat16_dirent_t *entry, char *out)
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

static int is_dot_entry(const dir_entry_t *entry)
{
    if (entry->short_name[0] != '.') {
        return 0;
    }
    if (entry->short_name[1] == '\0') {
        return 1;
    }
    return entry->short_name[1] == '.' && entry->short_name[2] == '\0';
}

static int char_is_short_name_ok(char c)
{
    if (c >= 'A' && c <= 'Z') return 1;
    if (c >= '0' && c <= '9') return 1;
    if (c == '$' || c == '%' || c == '\'' || c == '-' || c == '_'
        || c == '@' || c == '~' || c == '`' || c == '!' || c == '#'
        || c == '(' || c == ')' || c == '{' || c == '}' || c == '^'
        || c == '&') {
        return 1;
    }
    return 0;
}

static char to_upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - ('a' - 'A')) : c;
}

/* 把长名拆成 8.3 的基名/扩展名候选（全部转大写、非法字符换成 '_'） */
static void split_83(const char *name, char base[9], char ext[4])
{
    int base_len = 0;
    int ext_len = 0;
    int dot = -1;

    for (int i = 0; name[i] != '\0'; i++) {
        if (name[i] == '.') {
            dot = i;
        }
    }
    for (int i = 0; name[i] != '\0'; i++) {
        char c = to_upper(name[i]);
        if (i == dot) {
            continue;
        }
        if (dot >= 0 && i > dot) {
            if (ext_len < 3) {
                ext[ext_len++] = char_is_short_name_ok(c) ? c : '_';
            }
        } else if (base_len < 8) {
            base[base_len++] = char_is_short_name_ok(c) ? c : '_';
        }
    }
    base[base_len] = '\0';
    ext[ext_len] = '\0';
    if (base_len == 0) {
        base[base_len++] = '_';
        base[base_len] = '\0';
    }
}

/* 该名字本身是否就是一个合法的、无需 LFN 的 8.3 短名 */
static int is_plain_83(const char *name)
{
    int base_len = 0;
    int ext_len = 0;
    int seen_dot = 0;

    for (int i = 0; name[i] != '\0'; i++) {
        char c = name[i];
        if (c == '.') {
            if (seen_dot) return 0;
            seen_dot = 1;
            continue;
        }
        if (!char_is_short_name_ok(c)) {   /* 小写、空格等都需要 LFN */
            return 0;
        }
        if (seen_dot) {
            if (++ext_len > 3) return 0;
        } else {
            if (++base_len > 8) return 0;
        }
    }
    return base_len > 0;
}

static void pack_83(const char *base, const char *ext, uint8_t out[11])
{
    memset(out, ' ', 11);
    for (int i = 0; base[i] != '\0' && i < 8; i++) {
        out[i] = (uint8_t)base[i];
    }
    for (int i = 0; ext[i] != '\0' && i < 3; i++) {
        out[8 + i] = (uint8_t)ext[i];
    }
}

/* ------------------------------------------------------------ 目录遍历 */

static int dir_iter_load(dir_iter_t *iter)
{
    if (iter->sector_index >= iter->sector_limit) {
        if (iter->is_root) {
            return FS_ERR_IO;
        }
        int next = fat_next_cluster(iter->cluster);
        if (next < 0) {
            return FS_ERR_IO;
        }
        iter->cluster = (uint32_t)next;
        iter->lba = cluster_to_sector(iter->cluster);
        iter->sector_index = 0;
    }

    if (read_sector(iter->lba + iter->sector_index, dir_buffer) != 0) {
        return FS_ERR_IO;
    }
    iter->sector_index++;
    iter->entry_index = 0;
    return FS_OK;
}

static void dir_iter_begin(dir_iter_t *iter, uint32_t first_cluster)
{
    iter->entry_index = DIR_ENTRIES_PER_SEC;   /* 触发首次读扇区 */
    iter->sector_index = 0;
    iter->logical_index = 0;
    iter->lfn_count = 0;
    iter->lfn_checksum = 0;
    memset(iter->lfn_chars, 0, sizeof(iter->lfn_chars));

    if (first_cluster < 2) {
        iter->is_root = 1;
        iter->cluster = 0;
        iter->sector_limit = root_sectors;
        iter->lba = root_start_sector;
    } else {
        iter->is_root = 0;
        iter->cluster = first_cluster;
        iter->sector_limit = info.sectors_per_cluster;
        iter->lba = cluster_to_sector(first_cluster);
    }
}

/* 返回原始 32 字节条目；目录读完返回 NULL */
static const uint8_t *dir_iter_raw(dir_iter_t *iter, uint32_t *logical_index)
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

static void lfn_collect(dir_iter_t *iter, const uint8_t *raw, uint32_t index)
{
    uint8_t ordinal = raw[0];

    if (ordinal & 0x40) {                       /* 序列的最高段：重新开始 */
        iter->lfn_count = 0;
        memset(iter->lfn_chars, 0, sizeof(iter->lfn_chars));
    }

    uint8_t number = ordinal & 0x3F;
    if (number == 0 || number > LFN_MAX_ENTRIES) {
        iter->lfn_count = 0;
        return;
    }

    for (int i = 0; i < 13; i++) {
        uint16_t ch = (uint16_t)(raw[lfn_offsets[i]] | (raw[lfn_offsets[i] + 1] << 8));
        uint32_t position = (uint32_t)(number - 1) * 13 + (uint32_t)i;
        if (position < sizeof(iter->lfn_chars)) {
            /* VGA 只画 ASCII；非 ASCII 码元统一显示为 '?' */
            iter->lfn_chars[position] = (ch < 0x80) ? (char)ch : '?';
        }
    }
    iter->lfn_checksum = raw[13];
    if (iter->lfn_count < LFN_MAX_ENTRIES) {
        iter->lfn_indices[iter->lfn_count++] = index;
    }
}

/* 把一个普通条目转成 dir_entry_t，并合并紧邻的 LFN 名字 */
static void dir_entry_build(dir_iter_t *iter, const uint8_t *raw, uint32_t index, dir_entry_t *out)
{
    const fat16_dirent_t *entry = (const fat16_dirent_t *)raw;

    memset(out, 0, sizeof(*out));
    memcpy(out->short11, raw, 11);
    short_name_to_text(entry, out->short_name);
    out->attr = entry->attr;
    out->cluster = dirent_cluster(entry);
    out->size = entry->size;
    out->short_index = index;

    if (iter->lfn_count > 0 && iter->lfn_checksum == short_name_checksum(raw)) {
        int length = 0;
        for (uint32_t i = 0; i < sizeof(iter->lfn_chars) && length < FS_NAME_MAX - 1; i++) {
            char c = iter->lfn_chars[i];
            if (c == '\0') {
                break;
            }
            out->name[length++] = c;
        }
        out->name[length] = '\0';
        out->lfn_count = iter->lfn_count;
        for (int i = 0; i < iter->lfn_count; i++) {
            out->lfn_indices[i] = iter->lfn_indices[i];
        }
    }
    if (out->name[0] == '\0') {
        copy_text(out->name, out->short_name);  /* 没有有效 LFN，退回短名 */
    }
    iter->lfn_count = 0;
}

/* 取下一个有效条目；目录结束返回 0 */
static int dir_iter_next(dir_iter_t *iter, dir_entry_t *out)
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
        const fat16_dirent_t *entry = (const fat16_dirent_t *)raw;
        if (entry->attr == ATTR_LFN) {
            lfn_collect(iter, raw, index);
            continue;
        }
        dir_entry_build(iter, raw, index, out);
        return 1;
    }
}

/* ------------------------------------------------------------ 目录写入 */

/* 逻辑序号 -> 扇区号 + 扇区内字节偏移 */
static int dir_slot_location(uint32_t first_cluster, uint32_t index, uint32_t *lba_out, uint32_t *offset_out)
{
    uint32_t sector_index = index / DIR_ENTRIES_PER_SEC;
    uint32_t entry_index = index % DIR_ENTRIES_PER_SEC;

    if (first_cluster < 2) {
        if (sector_index >= root_sectors) {
            return FS_ERR_IO;
        }
        *lba_out = root_start_sector + sector_index;
        *offset_out = entry_index * DIR_ENTRY_SIZE;
        return FS_OK;
    }

    uint32_t cluster = first_cluster;
    uint32_t remaining = sector_index;
    while (remaining >= info.sectors_per_cluster) {
        int next = fat_next_cluster(cluster);
        if (next < 0) {
            return FS_ERR_IO;
        }
        cluster = (uint32_t)next;
        remaining -= info.sectors_per_cluster;
    }
    *lba_out = cluster_to_sector(cluster) + remaining;
    *offset_out = entry_index * DIR_ENTRY_SIZE;
    return FS_OK;
}

static int dir_write_slot(uint32_t first_cluster, uint32_t index, const uint8_t *entry)
{
    uint32_t lba, offset;

    if (dir_slot_location(first_cluster, index, &lba, &offset) != FS_OK) {
        return FS_ERR_IO;
    }
    if (read_sector(lba, dir_buffer) != 0) {
        return FS_ERR_IO;
    }
    memcpy(dir_buffer + offset, entry, DIR_ENTRY_SIZE);
    if (write_sector(lba, dir_buffer) != 0) {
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
    if (read_sector(lba, dir_buffer) != 0) {
        return FS_ERR_IO;
    }
    dir_buffer[offset] = 0xE5;
    if (write_sector(lba, dir_buffer) != 0) {
        return FS_ERR_IO;
    }
    return FS_OK;
}

/* 在目录里找一段连续 needed 个空槽 */
static int dir_find_free_run(uint32_t first_cluster, uint32_t needed, uint32_t *start_index)
{
    dir_iter_t iter;
    uint32_t run = 0;
    uint32_t run_start = 0;
    uint32_t index;

    dir_iter_begin(&iter, first_cluster);
    for (;;) {
        const uint8_t *raw = dir_iter_raw(&iter, &index);
        if (raw == NULL) {
            return FS_ERR_NO_SPACE;
        }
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
}

/* 子目录扩一个簇；返回新簇第一个槽的逻辑序号 */
static int dir_extend(uint32_t first_cluster, uint32_t *new_index)
{
    if (first_cluster < 2) {
        return FS_ERR_NO_SPACE;                  /* 根目录大小固定，无法扩展 */
    }

    uint32_t cluster = first_cluster;
    uint32_t count = 1;
    for (;;) {
        int next = fat_next_cluster(cluster);
        if (next < 0) {
            break;
        }
        cluster = (uint32_t)next;
        if (++count > info.cluster_count) {
            return FS_ERR_IO;
        }
    }

    int fresh = fat_alloc_cluster();
    if (fresh < 0) {
        return FS_ERR_NO_SPACE;
    }
    if (fat_set(cluster, (uint16_t)fresh) != FS_OK) {
        return FS_ERR_IO;
    }

    memset(write_buffer, 0, SECTOR_SIZE);
    for (uint32_t sector = 0; sector < info.sectors_per_cluster; sector++) {
        if (write_sector(cluster_to_sector((uint32_t)fresh) + sector, write_buffer) != 0) {
            return FS_ERR_IO;
        }
    }

    *new_index = count * info.sectors_per_cluster * DIR_ENTRIES_PER_SEC;
    return FS_OK;
}

/* 在目录里按名字查找（长名与短名都试） */
static int dir_find(uint32_t first_cluster, const char *name, dir_entry_t *out)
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

static int short_name_taken(uint32_t dir_cluster, const uint8_t candidate[11])
{
    dir_iter_t iter;
    dir_entry_t entry;

    dir_iter_begin(&iter, dir_cluster);
    while (dir_iter_next(&iter, &entry)) {
        if (is_dot_entry(&entry) || (entry.attr & FS_ATTR_VOLUME)) {
            continue;
        }
        if (memcmp(entry.short11, candidate, 11) == 0) {
            return 1;
        }
    }
    return 0;
}

/* 为长名生成一个不冲突的 8.3 短名 */
static int make_short_name(uint32_t dir_cluster, const char *name, uint8_t out[11])
{
    char base[9];
    char ext[4];
    char candidate[9];

    if (is_plain_83(name)) {
        split_83(name, base, ext);
        pack_83(base, ext, out);
        if (!short_name_taken(dir_cluster, out)) {
            return FS_OK;
        }
    }

    if (strlen(name) == 0) {
        return FS_ERR_BAD_NAME;
    }
    split_83(name, base, ext);

    for (int number = 1; number <= 99; number++) {
        int digits = (number < 10) ? 1 : 2;
        int prefix = 8 - 1 - digits;
        int length = 0;

        for (int i = 0; i < prefix && base[i] != '\0'; i++) {
            candidate[length++] = base[i];
        }
        while (length < prefix) {
            candidate[length++] = '_';
        }
        candidate[length++] = '~';
        if (digits == 2) {
            candidate[length++] = (char)('0' + number / 10);
        }
        candidate[length++] = (char)('0' + number % 10);
        candidate[length] = '\0';

        pack_83(candidate, ext, out);
        if (!short_name_taken(dir_cluster, out)) {
            return FS_OK;
        }
    }
    return FS_ERR_NO_SPACE;
}

/* 生成 count 个 LFN 条目，紧密排列在短名条目之前 */
static int build_lfn_entries(const char *name, const uint8_t short11[11], uint8_t *out)
{
    int length = (int)strlen(name);
    int chunks = (length + 12) / 13;
    uint8_t checksum = short_name_checksum(short11);

    if (chunks <= 0 || chunks > LFN_MAX_ENTRIES) {
        return -1;
    }

    for (int ordinal = chunks; ordinal >= 1; ordinal--) {
        uint8_t *entry = out + (uint32_t)(chunks - ordinal) * DIR_ENTRY_SIZE;

        memset(entry, 0, DIR_ENTRY_SIZE);
        entry[0] = (uint8_t)(ordinal | ((ordinal == chunks) ? 0x40 : 0x00));
        entry[11] = ATTR_LFN;
        entry[12] = 0;
        entry[13] = checksum;

        for (int i = 0; i < 13; i++) {
            int position = (ordinal - 1) * 13 + i;
            uint16_t ch = (position < length) ? (uint16_t)(uint8_t)name[position] : 0;
            entry[lfn_offsets[i]] = (uint8_t)(ch & 0xFF);
            entry[lfn_offsets[i] + 1] = (uint8_t)(ch >> 8);
        }
    }
    return chunks;
}

/* ------------------------------------------------------------ 路径解析 */

static int path_resolve(const char *path, dir_entry_t *out)
{
    char buffer[FS_PATH_MAX];
    size_t length = strlen(path);

    if (length == 0 || length >= FS_PATH_MAX) {
        return FS_ERR_BAD_NAME;
    }
    memcpy(buffer, path, length + 1);

    char *cursor = buffer;
    while (*cursor == '/') {
        cursor++;
    }
    if (*cursor == '\0') {
        return FS_ERR_NOT_FOUND;                 /* 根目录本身不是条目 */
    }

    uint32_t current = 0;
    for (;;) {
        char *slash = strchr(cursor, '/');
        if (slash != NULL) {
            *slash = '\0';
        }
        if (*cursor == '\0') {
            if (slash == NULL) {
                return FS_ERR_BAD_NAME;
            }
            cursor = slash + 1;
            continue;
        }

        dir_entry_t found;
        int status = dir_find(current, cursor, &found);
        if (status != FS_OK) {
            return status;
        }
        if (slash == NULL) {
            *out = found;
            return FS_OK;
        }
        if ((found.attr & FS_ATTR_DIR) == 0) {
            return FS_ERR_NOT_FOUND;
        }
        current = found.cluster;
        cursor = slash + 1;
    }
}

/* 把 "A/B/C" 拆成父目录路径与最后一段 */
static int path_split(const char *path, char *dir_part, char *leaf)
{
    size_t length = strlen(path);

    if (length == 0 || length >= FS_PATH_MAX) {
        return FS_ERR_BAD_NAME;
    }
    memcpy(dir_part, path, length + 1);

    char *last = NULL;
    for (char *p = dir_part; *p != '\0'; p++) {
        if (*p == '/') {
            last = p;
        }
    }

    if (last == NULL) {
        if (dir_part[0] == '\0') {
            return FS_ERR_BAD_NAME;
        }
        copy_text(leaf, dir_part);
        dir_part[0] = '\0';
        return FS_OK;
    }

    *last = '\0';
    copy_text(leaf, last + 1);
    if (leaf[0] == '\0') {
        return FS_ERR_BAD_NAME;
    }
    return FS_OK;
}

static int resolve_directory(const char *dir_part, uint32_t *cluster_out)
{
    if (dir_part[0] == '\0' || strcmp(dir_part, "/") == 0) {
        *cluster_out = 0;
        return FS_OK;
    }
    dir_entry_t entry;
    int status = path_resolve(dir_part, &entry);
    if (status != FS_OK) {
        return status;
    }
    if ((entry.attr & FS_ATTR_DIR) == 0) {
        return FS_ERR_NOT_FOUND;
    }
    *cluster_out = entry.cluster;
    return FS_OK;
}

/* ---------------------------------------------------------------- 挂载 */

int fs_init(void)
{
    memset(&info, 0, sizeof(info));

    if (!ata_device()->present) {
        return FS_ERR_IO;
    }
    if (read_sector(0, dir_buffer) != 0) {
        return FS_ERR_IO;
    }

    const fat16_bpb_t *bpb = (const fat16_bpb_t *)dir_buffer;
    if (bpb->bytes_per_sector != SECTOR_SIZE) {
        return FS_ERR_IO;
    }
    if (bpb->sectors_per_cluster == 0 || bpb->fat_size == 0 || bpb->num_fats == 0) {
        return FS_ERR_IO;
    }

    info.bytes_per_sector    = bpb->bytes_per_sector;
    info.sectors_per_cluster = bpb->sectors_per_cluster;
    info.fat_sectors         = bpb->fat_size;
    info.num_fats            = bpb->num_fats;
    info.total_sectors = (bpb->total_sectors16 != 0)
                             ? bpb->total_sectors16
                             : bpb->total_sectors32;

    fat_start_sector  = bpb->reserved_sectors;
    root_start_sector = fat_start_sector + (uint32_t)bpb->num_fats * bpb->fat_size;
    root_sectors      = ((uint32_t)bpb->root_entries * DIR_ENTRY_SIZE + SECTOR_SIZE - 1) / SECTOR_SIZE;
    data_start_sector = root_start_sector + root_sectors;

    if (info.total_sectors <= data_start_sector) {
        return FS_ERR_IO;
    }
    info.cluster_count = (info.total_sectors - data_start_sector) / info.sectors_per_cluster;
    info.cluster_bytes = (uint32_t)info.sectors_per_cluster * SECTOR_SIZE;

    if (info.cluster_count < FAT16_MIN_CLUSTERS || info.cluster_count > FAT16_MAX_CLUSTERS) {
        return FS_ERR_IO;                        /* 不是 FAT16 */
    }

    info.mounted = 1;

    /* 卷标是根目录里属性为 0x08 的那一项，不是 BPB 里的 OEM 字段 */
    memcpy(info.volume_label, "NO NAME    ", 11);
    info.volume_label[11] = '\0';

    dir_iter_t iter;
    uint32_t index;
    const uint8_t *raw;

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
    return FS_OK;
}

const fs_info_t *fs_get_info(void)
{
    return &info;
}

/* ------------------------------------------------------------ 读取接口 */

int fs_list(const char *path, fs_entry_t *entries, int max_entries)
{
    if (!info.mounted || entries == NULL || max_entries <= 0) {
        return FS_ERR_NOT_MOUNTED;
    }

    uint32_t start_cluster = 0;
    if (path != NULL && path[0] != '\0' && strcmp(path, "/") != 0) {
        dir_entry_t directory;
        int status = path_resolve(path, &directory);
        if (status != FS_OK) {
            return status;
        }
        if ((directory.attr & FS_ATTR_DIR) == 0) {
            return FS_ERR_NOT_FOUND;
        }
        start_cluster = directory.cluster;
    }

    dir_iter_t iter;
    dir_entry_t entry;
    int count = 0;

    dir_iter_begin(&iter, start_cluster);
    while (dir_iter_next(&iter, &entry)) {
        if ((entry.attr & FS_ATTR_VOLUME) != 0 || is_dot_entry(&entry)) {
            continue;
        }
        if (count >= max_entries) {
            break;
        }
        copy_text(entries[count].name, entry.name);
        entries[count].size = entry.size;
        entries[count].attr = entry.attr;
        count++;
    }
    return count;
}

int fs_stat(const char *path, fs_entry_t *out)
{
    dir_entry_t entry;
    int status;

    if (!info.mounted || out == NULL) {
        return FS_ERR_NOT_MOUNTED;
    }
    status = path_resolve(path, &entry);
    if (status != FS_OK) {
        return status;
    }
    copy_text(out->name, entry.name);
    out->size = entry.size;
    out->attr = entry.attr;
    return FS_OK;
}

int fs_read(const char *path, void *buffer, uint32_t max_bytes)
{
    dir_entry_t entry;
    int status;

    if (!info.mounted || buffer == NULL) {
        return FS_ERR_NOT_MOUNTED;
    }
    status = path_resolve(path, &entry);
    if (status != FS_OK) {
        return status;
    }
    if (entry.attr & FS_ATTR_DIR) {
        return FS_ERR_IS_DIR;
    }

    uint32_t remaining = (entry.size < max_bytes) ? entry.size : max_bytes;
    uint32_t cluster   = entry.cluster;
    uint8_t *out       = (uint8_t *)buffer;
    uint32_t copied    = 0;

    while (copied < remaining && cluster >= 2) {
        uint32_t lba = cluster_to_sector(cluster);

        for (uint32_t sector = 0; sector < info.sectors_per_cluster && copied < remaining; sector++) {
            if (read_sector(lba + sector, dir_buffer) != 0) {
                return FS_ERR_IO;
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

/* ------------------------------------------------------------ 写入接口 */

static int dir_delete_entry(uint32_t dir_cluster, const dir_entry_t *entry)
{
    int status;

    for (int i = 0; i < entry->lfn_count; i++) {
        status = dir_mark_deleted(dir_cluster, entry->lfn_indices[i]);
        if (status != FS_OK) {
            return status;
        }
    }
    status = dir_mark_deleted(dir_cluster, entry->short_index);
    if (status != FS_OK) {
        return status;
    }
    if (entry->cluster >= 2) {
        return fat_free_chain(entry->cluster);
    }
    return FS_OK;
}

int fs_delete(const char *path)
{
    char dir_part[FS_PATH_MAX];
    char leaf[FS_NAME_MAX];
    uint32_t dir_cluster = 0;
    dir_entry_t entry;
    int status;

    if (!info.mounted) {
        return FS_ERR_NOT_MOUNTED;
    }
    status = path_split(path, dir_part, leaf);
    if (status != FS_OK) {
        return status;
    }
    status = resolve_directory(dir_part, &dir_cluster);
    if (status != FS_OK) {
        return status;
    }
    status = dir_find(dir_cluster, leaf, &entry);
    if (status != FS_OK) {
        return status;
    }
    if (entry.attr & FS_ATTR_DIR) {
        return FS_ERR_IS_DIR;
    }
    return dir_delete_entry(dir_cluster, &entry);
}

int fs_write(const char *path, const void *data, uint32_t size)
{
    char dir_part[FS_PATH_MAX];
    char leaf[FS_NAME_MAX];
    uint32_t dir_cluster = 0;
    dir_entry_t existing;
    uint8_t short11[11];
    uint8_t entries[(LFN_MAX_ENTRIES + 1) * DIR_ENTRY_SIZE];
    int status;

    if (!info.mounted) {
        return FS_ERR_NOT_MOUNTED;
    }
    if (size > 0 && data == NULL) {
        return FS_ERR_BAD_NAME;
    }

    status = path_split(path, dir_part, leaf);
    if (status != FS_OK) {
        return status;
    }
    status = resolve_directory(dir_part, &dir_cluster);
    if (status != FS_OK) {
        return status;
    }
    if (strlen(leaf) >= FS_NAME_MAX) {
        return FS_ERR_BAD_NAME;
    }

    /* 已存在就先删掉，沿用同一批槽位，避免目录里留下碎片 */
    if (dir_find(dir_cluster, leaf, &existing) == FS_OK) {
        if (existing.attr & FS_ATTR_DIR) {
            return FS_ERR_IS_DIR;
        }
        status = dir_delete_entry(dir_cluster, &existing);
        if (status != FS_OK) {
            return status;
        }
    }

    status = make_short_name(dir_cluster, leaf, short11);
    if (status != FS_OK) {
        return status;
    }

    /* 名字和它的 8.3 形式不一致（有小写、空格、超长）时才需要 LFN */
    int need_lfn = !is_plain_83(leaf);
    int chunks = 0;
    if (need_lfn) {
        chunks = ((int)strlen(leaf) + 12) / 13;
        if (chunks > LFN_MAX_ENTRIES) {
            return FS_ERR_BAD_NAME;
        }
        if (build_lfn_entries(leaf, short11, entries) != chunks) {
            return FS_ERR_BAD_NAME;
        }
    }

    uint32_t needed = (uint32_t)chunks + 1u;
    uint32_t start_index;

    status = dir_find_free_run(dir_cluster, needed, &start_index);
    if (status != FS_OK) {
        uint32_t new_index;
        status = dir_extend(dir_cluster, &new_index);
        if (status != FS_OK) {
            return FS_ERR_NO_SPACE;
        }
        start_index = new_index;
    }

    /* 分配簇并串成链 */
    uint32_t cluster_bytes = info.cluster_bytes;
    uint32_t wanted = (size == 0) ? 0 : (size + cluster_bytes - 1) / cluster_bytes;
    uint32_t first = 0;
    uint32_t previous = 0;

    for (uint32_t i = 0; i < wanted; i++) {
        int fresh = fat_alloc_cluster();
        if (fresh < 0) {
            if (first >= 2) {
                fat_free_chain(first);
            }
            return FS_ERR_NO_SPACE;
        }
        if (first == 0) {
            first = (uint32_t)fresh;
        } else if (fat_set(previous, (uint16_t)fresh) != FS_OK) {
            fat_free_chain(first);
            return FS_ERR_IO;
        }
        previous = (uint32_t)fresh;
    }

    /* 写数据：把每个簇的所有扇区都写一遍，未用部分填零，避免泄露旧内容 */
    const uint8_t *source = (const uint8_t *)data;
    uint32_t written = 0;
    uint32_t cluster = first;

    for (uint32_t i = 0; i < wanted; i++) {
        for (uint32_t sector = 0; sector < info.sectors_per_cluster; sector++) {
            memset(write_buffer, 0, SECTOR_SIZE);
            if (written < size) {
                uint32_t chunk = size - written;
                if (chunk > SECTOR_SIZE) {
                    chunk = SECTOR_SIZE;
                }
                memcpy(write_buffer, source + written, chunk);
                written += chunk;
            }
            if (write_sector(cluster_to_sector(cluster) + sector, write_buffer) != 0) {
                if (first >= 2) {
                    fat_free_chain(first);
                }
                return FS_ERR_IO;
            }
        }
        int next = fat_next_cluster(cluster);
        if (next > 0) {
            cluster = (uint32_t)next;
        }
    }

    /* 短名条目 */
    uint8_t *short_entry = entries + (uint32_t)chunks * DIR_ENTRY_SIZE;
    memset(short_entry, 0, DIR_ENTRY_SIZE);
    memcpy(short_entry, short11, 11);
    short_entry[11] = ATTR_ARCHIVE;
    short_entry[13] = 0;
    short_entry[14] = 0; short_entry[15] = 0;                 /* 创建时间 */
    short_entry[16] = (uint8_t)(FAT_FIXED_DATE & 0xFF);       /* 创建日期 */
    short_entry[17] = (uint8_t)(FAT_FIXED_DATE >> 8);
    short_entry[18] = (uint8_t)(FAT_FIXED_DATE & 0xFF);       /* 访问日期 */
    short_entry[19] = (uint8_t)(FAT_FIXED_DATE >> 8);
    short_entry[22] = 0; short_entry[23] = 0;                 /* 修改时间 */
    short_entry[24] = (uint8_t)(FAT_FIXED_DATE & 0xFF);       /* 修改日期 */
    short_entry[25] = (uint8_t)(FAT_FIXED_DATE >> 8);
    short_entry[20] = 0;                                      /* 簇号高 16 位 */
    short_entry[21] = 0;
    short_entry[26] = (uint8_t)(first & 0xFF);                /* 簇号低 16 位 */
    short_entry[27] = (uint8_t)((first >> 8) & 0xFF);
    short_entry[28] = (uint8_t)(size & 0xFF);
    short_entry[29] = (uint8_t)((size >> 8) & 0xFF);
    short_entry[30] = (uint8_t)((size >> 16) & 0xFF);
    short_entry[31] = (uint8_t)((size >> 24) & 0xFF);

    /* LFN 条目在前、短名条目最后写：短名条目就是这次创建的提交点 */
    for (uint32_t i = 0; i < needed; i++) {
        uint32_t slot = start_index + i;
        const uint8_t *payload = entries + i * DIR_ENTRY_SIZE;
        status = dir_write_slot(dir_cluster, slot, payload);
        if (status != FS_OK) {
            return status;
        }
    }
    return FS_OK;
}
