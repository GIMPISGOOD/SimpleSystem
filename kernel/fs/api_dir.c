/* api_dir.c — 目录项的构造与增删改
 *
 * 目录项的字节格式在这里生成（build_entry_bytes/create_entry/update_entry），
 * fs_mkdir / fs_rmdir / fs_rename / fs_delete 也在这里实现。文件内容的写入在
 * api_io.c，路径解析与落盘（fs_finish）在 api.c。
 */
#include "api_internal.h"
#include "rtc.h"

/* ------------------------------------------------------------ 目录项构造 */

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

/* 生成一个 32 字节目录项。时间戳来自 RTC（读不到时退回固定值），attr 决定是文件还是目录。
 * 簇号按完整 32 位写：FAT16 用不到高 16 位，FAT32 的簇号却可能超过 65535。 */
void build_entry_bytes(uint8_t out[DIR_ENTRY_SIZE], const uint8_t short11[11],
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
int create_entry(uint32_t dir_cluster, const char *leaf, uint8_t attr,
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

/* 这个目录路径是否带只读位。根目录本身没有目录项，所以永远可写；
 * 路径解析失败时也按可写处理——后面的操作自己会报 NOT_FOUND。 */
int dir_is_readonly(const char *dir_part)
{
    dir_entry_t entry;

    if (dir_part[0] == '\0' || strcmp(dir_part, "/") == 0) {
        return 0;
    }
    if (path_resolve(dir_part, &entry) != FS_OK) {
        return 0;
    }
    return (entry.attr & FS_ATTR_READONLY) ? 1 : 0;
}

/* 把条目的簇号/大小写回它的短名目录项（api_io.c 的增量写靠它推大小）。
 * 时间戳由 build_entry_bytes 从 RTC 取（读不到时退回固定值）。 */
int update_entry(uint32_t dir_cluster, const dir_entry_t *entry, uint32_t size)
{
    uint8_t bytes[DIR_ENTRY_SIZE];

    build_entry_bytes(bytes, entry->short11, entry->attr, entry->cluster, size);
    return dir_write_slot(dir_cluster, entry->short_index, bytes);
}


/* ------------------------------------------------------------ 文件删除 */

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
    if (dir_is_readonly(dir_part)) {
        return FS_ERR_READONLY_DIR;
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
    if (dir_is_readonly(dir_part)) {
        return FS_ERR_READONLY_DIR;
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
    if (dir_is_readonly(dir_part)) {
        return FS_ERR_READONLY_DIR;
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

/* ------------------------------------------------------------ 改名 */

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
    if (dir_is_readonly(old_dir) || dir_is_readonly(new_dir)) {
        return FS_ERR_READONLY_DIR;
    }
    /* 同路径改名什么都不用做；不做这个判断的话会先删掉目标（就是自己）再挂
     * 新条目，数据还在但指向它的条目先没了，读文件会失败。 */
    if (old_cluster == new_cluster && strcasecmp(old_leaf, new_leaf) == 0) {
        return FS_OK;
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

/* ------------------------------------------------------------ 对外接口 */

/* 四个会改盘的操作都套一层 fs_finish：内部实现按"先数据、后目录项"的顺序走，
 * 每一步都可能提前返回，把落盘统一放在外面，就不会漏掉任何一条出口。 */

int fs_delete(const char *path)
{
    return fs_finish(delete_entry_by_path(path));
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
