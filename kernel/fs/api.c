/* api.c — 对外接口与路径解析
 *
 * fat16.h 里的对外函数都在这里（mount/table/dir/name 只提供零件）。
 * 路径规则：'/' 分隔，忽略大小写，一律从根目录算起——本系统没有当前目录
 * 的概念，`cd` 属于 shell 层（见 docs/ROADMAP.md 阶段 5）。
 *
 * 路径层完全不区分 FAT16 与 FAT32：它只用"目录句柄"（0 = 根目录）说话，
 * 根目录到底是固定区域还是簇链由 dir.c 决定。
 */
#include "fs_internal.h"
#include "rtc.h"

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

/* ------------------------------------------------------------ 写入接口 */

/* 会改 FAT 的四个接口都从这里出去：先把缓存的 FAT 页与 FSInfo 落盘，
 * 再把原错误码（如果有）交回去。少写这一句，磁盘上的 FAT 就会落后于
 * 目录项——那是一场"重启之后文件变得莫名其妙"的灾难。 */
static int fs_finish(int status)
{
    int flushed = fat_sync();

    return (status != FS_OK) ? status : flushed;
}

/* 生成一个 32 字节目录项。时间戳固定（没有 RTC），attr 决定是文件还是目录。
 * 簇号按完整 32 位写：FAT16 用不到高 16 位，FAT32 的簇号却可能超过 65535。 */
/* FAT 的时间戳：日期 = ((年-1980)<<9)|(月<<5)|日，时间 = (时<<11)|(分<<5)|(秒/2)。
 * 以前写死成 FAT_FIXED_DATE；现在读 RTC，读不到就退回固定值（别让写盘失败）。 */
static uint16_t fat_date_now(void)
{
    rtc_time_t now;

    if (rtc_read(&now) != 0 || now.year < 1980) {
        return FAT_FIXED_DATE;
    }
    return (uint16_t)(((uint16_t)(now.year - 1980) << 9) |
                      ((uint16_t)(now.month & 0x0F) << 5) |
                      (uint16_t)(now.day & 0x1F));
}

static uint16_t fat_time_now(void)
{
    rtc_time_t now;

    if (rtc_read(&now) != 0) {
        return 0;
    }
    return (uint16_t)(((uint16_t)now.hour << 11) |
                      ((uint16_t)now.minute << 5) |
                      (uint16_t)(now.second / 2));
}

static void build_entry_bytes(uint8_t out[DIR_ENTRY_SIZE], const uint8_t short11[11],
                              uint8_t attr, uint32_t cluster, uint32_t size)
{
    memset(out, 0, DIR_ENTRY_SIZE);
    memcpy(out, short11, 11);
    out[11] = attr;
    out[13] = 0;
    uint16_t date = fat_date_now();
    uint16_t time = fat_time_now();

    out[14] = (uint8_t)(time & 0xFF);                         /* 创建时间 */
    out[15] = (uint8_t)(time >> 8);
    out[16] = (uint8_t)(date & 0xFF);                         /* 创建日期 */
    out[17] = (uint8_t)(date >> 8);
    out[18] = (uint8_t)(date & 0xFF);                         /* 访问日期 */
    out[19] = (uint8_t)(date >> 8);
    out[20] = (uint8_t)((cluster >> 16) & 0xFF);              /* 簇号高 16 位 */
    out[21] = (uint8_t)((cluster >> 24) & 0xFF);
    out[22] = (uint8_t)(time & 0xFF);                         /* 修改时间 */
    out[23] = (uint8_t)(time >> 8);
    out[24] = (uint8_t)(date & 0xFF);                         /* 修改日期 */
    out[25] = (uint8_t)(date >> 8);
    out[26] = (uint8_t)(cluster & 0xFF);                      /* 簇号低 16 位 */
    out[27] = (uint8_t)((cluster >> 8) & 0xFF);
    out[28] = (uint8_t)(size & 0xFF);
    out[29] = (uint8_t)((size >> 8) & 0xFF);
    out[30] = (uint8_t)((size >> 16) & 0xFF);
    out[31] = (uint8_t)((size >> 24) & 0xFF);
}

/* 在 dir_cluster 里挂一个新条目（必要时带 LFN 序列）。
 *
 * 顺序是有讲究的：LFN 条目先写，短名条目最后写——短名条目就是"提交点"。
 * 中途失败最多留下几条无人认领的 LFN 条目（会被后续创建当作空槽复用），
 * 不会出现"有名字但簇没分配"的半成品。
 *
 * cluster 的所有权归调用方：失败时由调用方负责释放。 */
static int create_entry(uint32_t dir_cluster, const char *leaf, uint8_t attr,
                        uint32_t cluster, uint32_t size)
{
    uint8_t short11[11];
    uint8_t entries[(LFN_MAX_ENTRIES + 1) * DIR_ENTRY_SIZE];
    int status = make_short_name(dir_cluster, leaf, short11);

    if (status != FS_OK) {
        return status;
    }

    /* 名字和它的 8.3 形式不一致（有小写、空格、超长）时才需要 LFN */
    int chunks = 0;
    if (!is_plain_83(leaf)) {
        chunks = ((int)strlen(leaf) + 12) / 13;
        if (chunks > LFN_MAX_ENTRIES) {
            return FS_ERR_BAD_NAME;
        }
        if (build_lfn_entries(leaf, short11, entries) != chunks) {
            return FS_ERR_BAD_NAME;
        }
    }

    build_entry_bytes(entries + (uint32_t)chunks * DIR_ENTRY_SIZE, short11, attr, cluster, size);

    /* 21 条目录项（255 字符的名字）比 512 字节簇里的 16 个槽还多，
     * 预约时会连着扩簇，具体位置由 dir_reserve_run 决定。 */
    uint32_t needed = (uint32_t)chunks + 1u;
    uint32_t start_index;
    status = dir_reserve_run(dir_cluster, needed, &start_index);
    if (status != FS_OK) {
        return status;
    }

    for (uint32_t i = 0; i < needed; i++) {
        status = dir_write_slot(dir_cluster, start_index + i, entries + i * DIR_ENTRY_SIZE);
        if (status != FS_OK) {
            return status;
        }
    }
    return FS_OK;
}

static int delete_entry_by_path(const char *path)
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
    if (entry.attr & FS_ATTR_READONLY) {
        return FS_ERR_ACCESS;
    }
    return dir_delete_entry(dir_cluster, &entry);
}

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

/* ------------------------------------------------------------ 目录接口 */

/* "." 和 ".." 的 11 字节原始名：点是名字本身的一部分，后面补空格 */
static void build_special_name(uint8_t out[11], const char *name)
{
    memset(out, ' ', 11);
    for (int i = 0; name[i] != '\0' && i < 11; i++) {
        out[i] = (uint8_t)name[i];
    }
}

static int make_directory(const char *path)
{
    char dir_part[FS_PATH_MAX];
    char leaf[FS_NAME_MAX];
    uint32_t parent = 0;
    dir_entry_t existing;
    uint8_t short11[11];
    uint8_t entry[DIR_ENTRY_SIZE];
    int status;

    if (!fs_volume_mounted()) {
        return FS_ERR_NOT_MOUNTED;
    }

    status = path_split(path, dir_part, leaf);
    if (status != FS_OK) {
        return status;
    }
    status = resolve_directory(dir_part, &parent);
    if (status != FS_OK) {
        return status;
    }
    if (strlen(leaf) >= FS_NAME_MAX) {
        return FS_ERR_BAD_NAME;
    }
    if (dir_find(parent, leaf, &existing) == FS_OK) {
        return FS_ERR_EXISTS;
    }

    int fresh = fat_alloc_cluster();
    if (fresh < 0) {
        return FS_ERR_NO_SPACE;
    }
    uint32_t cluster = (uint32_t)fresh;

    /* 新目录的内容必须是零；否则残留的旧目录项会被当成有效记录 */
    if (dir_clear_cluster(cluster) != FS_OK) {
        fat_free_chain(cluster);
        return FS_ERR_IO;
    }

    /* 先写好 "." 和 ".."（父为根目录时 ".." 记作 0，这是 FAT 的约定），
     * 再到父目录里挂条目——挂上就是提交点，前面失败一律不留痕迹。 */
    build_special_name(short11, ".");
    build_entry_bytes(entry, short11, FS_ATTR_DIR, cluster, 0);
    if (dir_write_slot(cluster, 0, entry) != FS_OK) {
        fat_free_chain(cluster);
        return FS_ERR_IO;
    }
    build_special_name(short11, "..");
    build_entry_bytes(entry, short11, FS_ATTR_DIR, parent, 0);
    if (dir_write_slot(cluster, 1, entry) != FS_OK) {
        fat_free_chain(cluster);
        return FS_ERR_IO;
    }

    status = create_entry(parent, leaf, FS_ATTR_DIR, cluster, 0);
    if (status != FS_OK) {
        fat_free_chain(cluster);
        return status;
    }
    return FS_OK;
}

static int remove_directory(const char *path)
{
    char dir_part[FS_PATH_MAX];
    char leaf[FS_NAME_MAX];
    uint32_t parent = 0;
    dir_entry_t entry;
    int status;

    if (!fs_volume_mounted()) {
        return FS_ERR_NOT_MOUNTED;
    }

    status = path_split(path, dir_part, leaf);
    if (status != FS_OK) {
        return status;
    }
    status = resolve_directory(dir_part, &parent);
    if (status != FS_OK) {
        return status;
    }
    status = dir_find(parent, leaf, &entry);
    if (status != FS_OK) {
        return status;
    }
    if ((entry.attr & FS_ATTR_DIR) == 0) {
        return FS_ERR_NOT_DIR;
    }
    if (entry.attr & FS_ATTR_READONLY) {
        return FS_ERR_ACCESS;
    }
    if (entry.cluster < 2) {
        return FS_ERR_IO;                        /* 目录项没有簇号，盘已损坏 */
    }
    if (!dir_is_empty(entry.cluster)) {
        return FS_ERR_NOT_EMPTY;
    }
    return dir_delete_entry(parent, &entry);
}

/* ------------------------------------------------------------ 增量写 */

/* 把条目的簇号/大小写回它的短名目录项。时间戳仍是固定值（没有 RTC）。 */
static int update_entry(uint32_t dir_cluster, const dir_entry_t *entry, uint32_t size)
{
    uint8_t bytes[DIR_ENTRY_SIZE];

    build_entry_bytes(bytes, entry->short11, entry->attr, entry->cluster, size);
    return dir_write_slot(dir_cluster, entry->short_index, bytes);
}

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

/* 四个会改盘的操作都套一层 fs_finish：内部实现按"先数据、后目录项"的顺序走，
 * 每一步都可能提前返回，把落盘统一放在外面，就不会漏掉任何一条出口。 */

/* 同卷改名：在目标目录里挂一个指向同一条簇链的新条目，再摘掉旧条目。
 *
 * 顺序是"先挂新的、再摘旧的"：反过来的话，挂新条目失败就会丢掉文件（数据还在，
 * 但没人引用）。这样最坏情况是两个条目指向同一条链——比丢文件好。
 *
 * 目录不支持：改名一个目录要同时改它里面的 ".."，那是一条单独的路径。 */
static int rename_entry(const char *old_path, const char *new_path)
{
    char  old_dir[FS_PATH_MAX];
    char  old_leaf[FS_NAME_MAX];
    char  new_dir[FS_PATH_MAX];
    char  new_leaf[FS_NAME_MAX];
    uint32_t old_cluster = 0;
    uint32_t new_cluster = 0;
    dir_entry_t old_entry;
    dir_entry_t existing;
    int status;

    if (!fs_volume_mounted()) {
        return FS_ERR_NOT_MOUNTED;
    }

    status = path_split(old_path, old_dir, old_leaf);
    if (status != FS_OK) {
        return status;
    }
    status = path_split(new_path, new_dir, new_leaf);
    if (status != FS_OK) {
        return status;
    }
    status = resolve_directory(old_dir, &old_cluster);
    if (status != FS_OK) {
        return status;
    }
    status = resolve_directory(new_dir, &new_cluster);
    if (status != FS_OK) {
        return status;
    }

    status = dir_find(old_cluster, old_leaf, &old_entry);
    if (status != FS_OK) {
        return status;
    }
    if (old_entry.attr & FS_ATTR_DIR) {
        return FS_ERR_IS_DIR;
    }
    if (old_entry.attr & FS_ATTR_READONLY) {
        return FS_ERR_ACCESS;
    }

    /* 目标已存在：文件就覆盖（连它的簇一起释放），目录就拒绝 */
    status = dir_find(new_cluster, new_leaf, &existing);
    if (status == FS_OK) {
        if (existing.attr & FS_ATTR_DIR) {
            return FS_ERR_IS_DIR;
        }
        if (existing.attr & FS_ATTR_READONLY) {
            return FS_ERR_ACCESS;
        }
        status = dir_delete_entry(new_cluster, &existing);
        if (status != FS_OK) {
            return status;
        }
    } else if (status != FS_ERR_NOT_FOUND) {
        return status;
    }

    status = create_entry(new_cluster, new_leaf, (uint8_t)old_entry.attr,
                          old_entry.cluster, old_entry.size);
    if (status != FS_OK) {
        return status;
    }

    return dir_unlink_entry(old_cluster, &old_entry);
}

int fs_delete(const char *path)
{
    return fs_finish(delete_entry_by_path(path));
}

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

int fs_mkdir(const char *path)
{
    return fs_finish(make_directory(path));
}

int fs_rename(const char *old_path, const char *new_path)
{
    return fs_finish(rename_entry(old_path, new_path));
}

int fs_rmdir(const char *path)
{
    return fs_finish(remove_directory(path));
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
