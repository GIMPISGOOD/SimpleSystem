/* api_io.c — 文件内容的写入路径
 *
 * fs_write / fs_write_at / fs_create 的实现：整文件重写（write_file）、
 * 增量覆盖或追加（write_at）、新建或清空文件（create_file）。目录项的构造与
 * 落盘在 api_dir.c（create_entry/update_entry），目录条目的增删改也在那里。
 */
#include "api_internal.h"

static uint8_t write_buffer[SECTOR_SIZE];

/* ------------------------------------------------------------ 整文件写 */

static int write_file(const char *path, const void *data, uint32_t size)
{
    char dir_part[FS_PATH_MAX];
    char leaf[FS_NAME_MAX];
    uint32_t dir_cluster = 0;
    dir_entry_t existing;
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
    if (dir_is_readonly(dir_part)) {
        return FS_ERR_READONLY_DIR;
    }
    if (strlen(leaf) >= FS_NAME_MAX) {
        return FS_ERR_BAD_NAME;
    }

    /* 已存在就先删掉，沿用同一批槽位，避免目录里留下碎片 */
    if (dir_find(dir_cluster, leaf, &existing) == FS_OK) {
        if (existing.attr & FS_ATTR_DIR) {
            return FS_ERR_IS_DIR;
        }
        if (existing.attr & FS_ATTR_READONLY) {
            return FS_ERR_ACCESS;
        }
        status = dir_delete_entry(dir_cluster, &existing);
        if (status != FS_OK) {
            return status;
        }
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
        } else if (fat_set(previous, (uint32_t)fresh) != FS_OK) {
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

    /* 数据写完了才去挂目录项：目录项是提交点，失败就把簇还回去 */
    status = create_entry(dir_cluster, leaf, ATTR_ARCHIVE, first, size);
    if (status != FS_OK) {
        if (first >= 2) {
            fat_free_chain(first);
        }
        return status;
    }
    return FS_OK;
}

/* ------------------------------------------------------------ 增量写 */

/* 取 offset 所在簇；簇链不够长就一路分配补到那里（FAT 的链只能从尾巴上接）。 */
static int cluster_for_offset(uint32_t dir_cluster, dir_entry_t *entry,
                              uint32_t offset, uint32_t *out)
{
    uint32_t target = offset / fs_cluster_bytes();
    uint32_t current = entry->cluster;

    if (current < 2) {
        int fresh = fat_alloc_cluster();
        if (fresh < 0) {
            return FS_ERR_NO_SPACE;
        }
        entry->cluster = (uint32_t)fresh;
        if (update_entry(dir_cluster, entry, entry->size) != FS_OK) {
            entry->cluster = 0;
            fat_free_chain((uint32_t)fresh);
            return FS_ERR_IO;
        }
        current = entry->cluster;
    }

    for (uint32_t index = 0; index < target; index++) {
        int next = fat_next_cluster(current);
        if (next < 0) {
            int fresh = fat_alloc_cluster();
            if (fresh < 0) {
                return FS_ERR_NO_SPACE;
            }
            if (fat_set(current, (uint32_t)fresh) != FS_OK) {
                fat_free_chain((uint32_t)fresh);
                return FS_ERR_IO;
            }
            current = (uint32_t)fresh;
        } else {
            current = (uint32_t)next;
        }
    }

    *out = current;
    return FS_OK;
}

/* 在一个簇内部写一段（扇区粒度读-改-写，跨扇区自动拆分） */
static int write_in_cluster(uint32_t cluster, uint32_t within,
                            const uint8_t *data, uint32_t count)
{
    uint32_t first_sector = fs_cluster_to_sector(cluster);
    uint32_t done = 0;

    while (done < count) {
        uint32_t position = within + done;
        uint32_t sector_index = position / SECTOR_SIZE;
        uint32_t in_sector = position % SECTOR_SIZE;
        uint32_t chunk = SECTOR_SIZE - in_sector;
        uint8_t buffer[SECTOR_SIZE];

        if (chunk > count - done) {
            chunk = count - done;
        }
        if (fs_read_sector(first_sector + sector_index, buffer) != FS_OK) {
            return FS_ERR_IO;
        }
        memcpy(buffer + in_sector, data + done, chunk);
        if (fs_write_sector(first_sector + sector_index, buffer) != FS_OK) {
            return FS_ERR_IO;
        }
        done += chunk;
    }
    return FS_OK;
}

static int write_at(const char *path, uint32_t offset, const void *data, uint32_t length)
{
    char dir_part[FS_PATH_MAX];
    char leaf[FS_NAME_MAX];
    uint32_t dir_cluster = 0;
    dir_entry_t entry;
    int status;

    if (!fs_volume_mounted()) {
        return FS_ERR_NOT_MOUNTED;
    }
    if (data == NULL && length > 0) {
        return FS_ERR_BAD_NAME;
    }
    if (offset > 0xFFFFFFFFu - length) {
        return FS_ERR_BAD_NAME;                  /* 4 GiB 上限 */
    }

    status = path_split(path, dir_part, leaf);
    if (status != FS_OK) {
        return status;
    }
    status = resolve_directory(dir_part, &dir_cluster);
    if (status != FS_OK) {
        return status;
    }
    if (dir_is_readonly(dir_part)) {
        return FS_ERR_READONLY_DIR;
    }

    status = dir_find(dir_cluster, leaf, &entry);
    if (status == FS_ERR_NOT_FOUND) {
        if (offset != 0) {
            return FS_ERR_NOT_FOUND;             /* 不允许凭空往中间写 */
        }
        status = create_entry(dir_cluster, leaf, ATTR_ARCHIVE, 0, 0);
        if (status != FS_OK) {
            return status;
        }
        status = dir_find(dir_cluster, leaf, &entry);
        if (status != FS_OK) {
            return status;
        }
    } else if (status != FS_OK) {
        return status;
    }

    if (entry.attr & FS_ATTR_DIR) {
        return FS_ERR_IS_DIR;
    }
    if (entry.attr & FS_ATTR_READONLY) {
        return FS_ERR_ACCESS;
    }
    if (offset > entry.size) {
        return FS_ERR_BAD_NAME;                  /* 只支持覆盖与追加 */
    }

    uint32_t position = offset;
    uint32_t remaining = length;
    const uint8_t *source = (const uint8_t *)data;
    uint32_t new_size = entry.size;

    while (remaining > 0) {
        uint32_t cluster;
        uint32_t within;
        uint32_t chunk;

        status = cluster_for_offset(dir_cluster, &entry, position, &cluster);
        if (status != FS_OK) {
            return status;
        }
        within = position % fs_cluster_bytes();
        chunk = fs_cluster_bytes() - within;
        if (chunk > remaining) {
            chunk = remaining;
        }
        status = write_in_cluster(cluster, within, source, chunk);
        if (status != FS_OK) {
            return status;
        }
        position += chunk;
        source += chunk;
        remaining -= chunk;
        if (position > new_size) {
            new_size = position;
        }
    }

    if (new_size != entry.size) {
        return update_entry(dir_cluster, &entry, new_size);
    }
    return FS_OK;
}

/* ------------------------------------------------------------ 新建/清空 */

static int create_file(const char *path)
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
    if (dir_is_readonly(dir_part)) {
        return FS_ERR_READONLY_DIR;
    }

    status = dir_find(dir_cluster, leaf, &entry);
    if (status == FS_ERR_NOT_FOUND) {
        return create_entry(dir_cluster, leaf, ATTR_ARCHIVE, 0, 0);
    }
    if (status != FS_OK) {
        return status;
    }
    if (entry.attr & FS_ATTR_DIR) {
        return FS_ERR_IS_DIR;
    }
    if (entry.attr & FS_ATTR_READONLY) {
        return FS_ERR_ACCESS;
    }

    if (entry.cluster >= 2) {
        status = fat_free_chain(entry.cluster);
        if (status != FS_OK) {
            return status;
        }
    }
    entry.cluster = 0;
    return update_entry(dir_cluster, &entry, 0);
}

/* ------------------------------------------------------------ 对外接口 */

int fs_write(const char *path, const void *data, uint32_t size)
{
    return fs_finish(write_file(path, data, size));
}

int fs_create(const char *path)
{
    return fs_finish(create_file(path));
}

int fs_write_at(const char *path, uint32_t offset, const void *data, uint32_t length)
{
    return fs_finish(write_at(path, offset, data, length));
}
