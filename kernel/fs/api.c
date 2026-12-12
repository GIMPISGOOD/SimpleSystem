/* api.c — 对外接口与路径解析
 *
 * fat16.h 里的六个函数都在这里（mount/table/dir 只提供零件）。
 * 路径规则：'/' 分隔，忽略大小写，一律从根目录算起——本系统没有当前目录
 * 的概念，`cd` 属于 shell 层（见 docs/ROADMAP.md 阶段 5）。
 */
#include "fs_internal.h"

static uint8_t read_buffer[SECTOR_SIZE];
static uint8_t write_buffer[SECTOR_SIZE];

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
        fs_copy_text(leaf, dir_part);
        dir_part[0] = '\0';
        return FS_OK;
    }

    *last = '\0';
    fs_copy_text(leaf, last + 1);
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

/* ------------------------------------------------------------ 读取接口 */

int fs_list(const char *path, fs_entry_t *entries, int max_entries)
{
    if (!fs_volume_mounted() || entries == NULL || max_entries <= 0) {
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
        fs_copy_text(entries[count].name, entry.name);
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

    if (!fs_volume_mounted() || out == NULL) {
        return FS_ERR_NOT_MOUNTED;
    }
    status = path_resolve(path, &entry);
    if (status != FS_OK) {
        return status;
    }
    fs_copy_text(out->name, entry.name);
    out->size = entry.size;
    out->attr = entry.attr;
    return FS_OK;
}

int fs_read(const char *path, void *buffer, uint32_t max_bytes)
{
    dir_entry_t entry;
    int status;

    if (!fs_volume_mounted() || buffer == NULL) {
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
        uint32_t lba = fs_cluster_to_sector(cluster);

        for (uint32_t sector = 0; sector < g_fat.sectors_per_cluster && copied < remaining; sector++) {
            if (fs_read_sector(lba + sector, read_buffer) != 0) {
                return FS_ERR_IO;
            }
            uint32_t chunk = remaining - copied;
            if (chunk > SECTOR_SIZE) {
                chunk = SECTOR_SIZE;
            }
            memcpy(out + copied, read_buffer, chunk);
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

int fs_delete(const char *path)
{
    char dir_part[FS_PATH_MAX];
    char leaf[FS_NAME_MAX];
    uint32_t dir_cluster = 0;
    dir_entry_t entry;
    int status;

    if (!fs_volume_mounted()) {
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

    if (!fs_volume_mounted()) {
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
    uint32_t cluster_bytes = fs_cluster_bytes();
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
        for (uint32_t sector = 0; sector < g_fat.sectors_per_cluster; sector++) {
            memset(write_buffer, 0, SECTOR_SIZE);
            if (written < size) {
                uint32_t chunk = size - written;
                if (chunk > SECTOR_SIZE) {
                    chunk = SECTOR_SIZE;
                }
                memcpy(write_buffer, source + written, chunk);
                written += chunk;
            }
            if (fs_write_sector(fs_cluster_to_sector(cluster) + sector, write_buffer) != 0) {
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
