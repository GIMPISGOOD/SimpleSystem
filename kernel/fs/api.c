/* api.c — 路径解析、只读入口与落盘辅助
 *
 * fat16.h 里的只读函数（list/stat/read/free_clusters）都在这里；三个写路径共用的
 * fs_finish（把 FAT 落盘）也在这里。写数据在 api_io.c，目录条的构造与增删改在
 * api_dir.c。
 *
 * 路径规则：'/' 分隔，忽略大小写，一律从根目录算起——本系统没有当前目录
 * 的概念，`cd` 属于 shell 层（见 docs/ROADMAP.md 阶段 5）。
 *
 * 路径层完全不区分 FAT16 与 FAT32：它只用"目录句柄"（0 = 根目录）说话，
 * 根目录到底是固定区域还是簇链由 dir.c 决定。
 */
#include "api_internal.h"

static uint8_t read_buffer[SECTOR_SIZE];

/* ------------------------------------------------------------ 路径解析 */

int path_resolve(const char *path, dir_entry_t *out)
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
int path_split(const char *path, char *dir_part, char *leaf)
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
        /* 叶子就是整条路径：这里必须先查长度，否则 256 个字符以上的名字
         * 会在 fs_copy_text 里写穿 leaf[]（FS_NAME_MAX 只有 256）。 */
        if (strlen(dir_part) >= FS_NAME_MAX) {
            return FS_ERR_BAD_NAME;
        }
        fs_copy_text(leaf, dir_part);
        dir_part[0] = '\0';
        return FS_OK;
    }

    *last = '\0';
    if (strlen(last + 1) >= FS_NAME_MAX) {
        return FS_ERR_BAD_NAME;
    }
    fs_copy_text(leaf, last + 1);
    if (leaf[0] == '\0') {
        return FS_ERR_BAD_NAME;
    }
    return FS_OK;
}

int resolve_directory(const char *dir_part, uint32_t *cluster_out)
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

int fs_list(const char *path, fs_entry_t *entries, int max_entries, int skip)
{
    if (!fs_volume_mounted() || entries == NULL || max_entries <= 0) {
        return FS_ERR_NOT_MOUNTED;
    }
    if (skip < 0) {
        skip = 0;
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
    int seen = 0;
    int count = 0;

    dir_iter_begin(&iter, start_cluster);
    while (dir_iter_next(&iter, &entry)) {
        if ((entry.attr & FS_ATTR_VOLUME) != 0 || is_dot_entry(&entry)) {
            continue;
        }
        if (seen++ < skip) {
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

int fs_read_at(const char *path, uint32_t offset, void *buffer, uint32_t max_bytes)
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
    if (offset >= entry.size || max_bytes == 0) {
        return 0;
    }

    uint32_t remaining = entry.size - offset;
    if (remaining > max_bytes) {
        remaining = max_bytes;
    }

    /* 定位到 offset：簇链只能从头走，所以先跳过整簇，再把剩下的偏移
     * 落成"第几个扇区 + 扇区内字节偏移"。 */
    uint32_t cluster_bytes = fs_cluster_bytes();
    uint32_t cluster = entry.cluster;
    uint32_t skip = offset / cluster_bytes;

    while (skip > 0) {
        int next = fat_next_cluster(cluster);
        if (next < 0) {
            return FS_ERR_IO;                 /* 文件比目录项声明的短 */
        }
        cluster = (uint32_t)next;
        skip--;
    }

    uint32_t within = offset % cluster_bytes;
    uint32_t sector = within / SECTOR_SIZE;
    uint32_t sector_offset = within % SECTOR_SIZE;
    uint8_t *out = (uint8_t *)buffer;
    uint32_t copied = 0;

    while (copied < remaining && cluster >= 2) {
        uint32_t lba = fs_cluster_to_sector(cluster);

        for (; sector < g_fat.sectors_per_cluster && copied < remaining; sector++) {
            if (fs_read_sector(lba + sector, read_buffer) != 0) {
                return FS_ERR_IO;
            }
            uint32_t chunk = remaining - copied;
            uint32_t available = SECTOR_SIZE - sector_offset;
            if (chunk > available) {
                chunk = available;
            }
            memcpy(out + copied, read_buffer + sector_offset, chunk);
            copied += chunk;
            sector_offset = 0;
        }
        if (copied >= remaining) {
            break;
        }
        int next = fat_next_cluster(cluster);
        if (next < 0) {
            break;
        }
        cluster = (uint32_t)next;
        sector = 0;
    }
    return (int)copied;
}

int fs_read(const char *path, void *buffer, uint32_t max_bytes)
{
    return fs_read_at(path, 0, buffer, max_bytes);
}

/* ------------------------------------------------------------ 落盘辅助 */

/* 会改 FAT 的四个接口都从这里出去：先把缓存的 FAT 页与 FSInfo 落盘，
 * 再把原错误码（如果有）交回去。少写这一句，磁盘上的 FAT 就会落后于
 * 目录项——那是一场"重启之后文件变得莫名其妙"的灾难。 */
int fs_finish(int status)
{
    int flushed = fat_sync();

    return (status != FS_OK) ? status : flushed;
}

/* ------------------------------------------------------------ 统计 */

/* 空闲簇数。FAT32 走 FSInfo 的缓存值（挂载时校验过，每次分配/释放都更新），
 * FAT16 没有 FSInfo，现扫一遍 FAT——16 MiB 的盘只有 16 KiB 表，代价可忽略。 */
int fs_free_clusters(uint32_t *out)
{
    if (!fs_volume_mounted()) {
        return FS_ERR_NOT_MOUNTED;
    }
    return fat_free_count(out);
}
