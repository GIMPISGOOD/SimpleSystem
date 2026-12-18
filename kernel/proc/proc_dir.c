/* proc_dir.c — 每进程当前目录、路径解析、stat/fstat（阶段 28a）
 *
 * cwd 用低池的一页（4 KiB）承载，进程没切过目录时为 NULL 且逻辑上等于 "/"，
 * 这样不占 .bss。所有路径先在这里做词法归一化（合并 //、消掉 . 和 ..），
 * 存进绝对路径后再交给只认绝对路径的 fs_* 层。
 */
#include "frame.h"
#include "proc_internal.h"
#include "string.h"
#include "syscall.h"

#define S_IFMT   0170000u
#define S_IFDIR  0040000u
#define S_IFREG  0100000u

static const char *current_cwd(void)
{
    if (proc_current != NULL && proc_current->cwd != NULL) {
        return proc_current->cwd;
    }
    return "/";
}

/* 把 cwd + input 归一化成以 '/' 开头的绝对路径。返回 1 = 成功，0 = 名字非法/超长。 */
int proc_resolve_path(const char *input, char *out, uint32_t capacity)
{
    char combined[2 * FS_PATH_MAX];
    uint32_t length = 0;

    if (input == NULL || input[0] == '\0' || capacity < 2) {
        return 0;
    }
    if (input[0] != '/') {
        const char *base = current_cwd();
        uint32_t base_length = strlen(base);

        if (base_length + 2 >= sizeof(combined)) {
            return 0;
        }
        memcpy(combined, base, base_length);
        length = base_length;
        if (length == 0 || combined[length - 1] != '/') {
            combined[length++] = '/';
        }
    }
    uint32_t input_length = strlen(input);
    if (length + input_length + 1 > sizeof(combined)) {
        return 0;
    }
    memcpy(combined + length, input, input_length + 1);

    uint32_t out_length = 0;
    out[out_length++] = '/';
    out[out_length] = '\0';

    char *cursor = combined;
    while (*cursor != '\0') {
        while (*cursor == '/') {
            cursor++;
        }
        if (*cursor == '\0') {
            break;
        }
        char *end = cursor;
        while (*end != '\0' && *end != '/') {
            end++;
        }
        uint32_t part = (uint32_t)(end - cursor);

        if (part == 1 && cursor[0] == '.') {
            /* 当前目录：跳过 */
        } else if (part == 2 && cursor[0] == '.' && cursor[1] == '.') {
            /* 上一级：弹掉 out 的最后一个分量 */
            if (out_length > 1) {
                uint32_t cut = out_length;
                while (cut > 1 && out[cut - 1] != '/') {
                    cut--;
                }
                out_length = (cut > 1) ? cut - 1 : 1;
                out[out_length] = '\0';
            }
        } else {
            if (part >= FS_NAME_MAX) {
                return 0;
            }
            uint32_t need = out_length + part + (out_length > 1 ? 1u : 0u);
            if (need + 1 > capacity) {
                return 0;
            }
            if (out_length > 1) {
                out[out_length++] = '/';
            }
            memcpy(out + out_length, cursor, part);
            out_length += part;
            out[out_length] = '\0';
        }
        cursor = end;
    }
    return 1;
}

static uint32_t mode_from_attr(uint32_t attr)
{
    uint32_t type = (attr & FS_ATTR_DIR) ? S_IFDIR : S_IFREG;
    uint32_t perms;

    if (attr & FS_ATTR_READONLY) {
        perms = (attr & FS_ATTR_DIR) ? 0555u : 0444u;
    } else {
        perms = (attr & FS_ATTR_DIR) ? 0755u : 0644u;
    }
    return type | perms;
}

static void stat_fill(sys_stat_t *out, uint32_t attr, uint32_t size)
{
    out->st_size = size;
    out->st_mode = mode_from_attr(attr);
    out->st_uid = 0;
    out->st_gid = 0;
    out->st_mtime = 0;
    out->st_pad = 0;
}

int proc_chdir(const char *input)
{
    char path[FS_PATH_MAX];
    fs_entry_t entry;
    int result;

    if (!proc_is_user()) {
        return SYS_ERR_INVAL;
    }
    if (!proc_resolve_path(input, path, sizeof(path))) {
        return FS_ERR_BAD_NAME;
    }
    if (strcmp(path, "/") != 0) {
        result = fs_stat(path, &entry);
        if (result != FS_OK) {
            return result;
        }
        if ((entry.attr & FS_ATTR_DIR) == 0) {
            return FS_ERR_NOT_DIR;
        }
    }
    if (proc_current->cwd == NULL) {
        uint32_t page = frame_alloc_low();

        if (page == 0) {
            return PROC_ERR_MEM;
        }
        proc_current->cwd = (char *)(uintptr_t)page;
    }
    copy_text(proc_current->cwd, path, FS_PATH_MAX);
    return 0;
}

int proc_getcwd(char *out, uint32_t capacity)
{
    const char *cwd;
    uint32_t length;

    if (!proc_is_user() || out == NULL) {
        return SYS_ERR_INVAL;
    }
    cwd = current_cwd();
    length = strlen(cwd);
    if (length + 1 > capacity) {
        return SYS_ERR_INVAL;
    }
    memcpy(out, cwd, length + 1);
    return (int)length;
}

int proc_stat_path(const char *path, void *out)
{
    fs_entry_t entry;
    sys_stat_t *stat = (sys_stat_t *)out;
    int result;

    if (out == NULL || path == NULL) {
        return SYS_ERR_INVAL;
    }
    if (strcmp(path, "/") == 0) {
        stat_fill(stat, FS_ATTR_DIR, 0);
        return 0;
    }
    result = fs_stat(path, &entry);
    if (result != FS_OK) {
        return result;
    }
    stat_fill(stat, entry.attr, entry.size);
    return 0;
}

int proc_fstat_fd(int fd, void *out)
{
    process_t *p = proc_current;
    proc_file_t *slot;
    char path[FS_PATH_MAX];
    int result;

    if (!proc_is_user() || out == NULL) {
        return SYS_ERR_INVAL;
    }
    if (fd < 0 || fd >= PROC_MAX_FDS) {
        return PROC_ERR_NO_FD;
    }
    slot = &p->fds[fd];
    if (slot->obj == NULL) {
        return PROC_ERR_NO_FD;
    }
    copy_text(path, slot->obj->path, sizeof(path));
    result = proc_stat_path(path, out);
    if (result == 0 && slot->obj->kind == FILE_KIND_FILE) {
        ((sys_stat_t *)out)->st_size = slot->obj->size;
    }
    return result;
}
