/* shell_path.c — 程序搜索路径（PATH）与程序名解析
 *
 * 内置命令在 shell.c 的命令表里，先匹配；其余名字（不含 '/'）按 PATH 找
 * name 与 name.exe。含 '/' 的名字按当前目录解析，和 run 的路径参数一致。
 * 默认 PATH 是 /BIN：程序镜像都在那里，那个目录是只读的。
 *
 * PATH 用 ';' 分隔（DOS 习惯），最多 SHELL_PATH_MAX 项，运行期生效、不落盘：
 * 盘上只有一眼就能写死的固定布局，没有需要持久化的配置文件。
 */
#include "shell_internal.h"

#define SHELL_PATH_MAX 4

char shell_search_path[FS_PATH_MAX] = "/BIN";

/* 解析一个程序名：含 '/' 就走当前目录；否则按 PATH 逐个目录试 name 与 name.exe。
 * 返回值：FS_OK 或负的错误码（找不到是 FS_ERR_NOT_FOUND，目录是 FS_ERR_IS_DIR）。 */
int shell_resolve_program(const char *name, char *out, size_t capacity)
{
    fs_entry_t entry;
    size_t name_length;

    if (name[0] == '\0') {
        return FS_ERR_BAD_NAME;
    }
    if (strchr(name, '/') != NULL) {
        int status = resolve_path(name, out, capacity);

        if (status != FS_OK) {
            return status;
        }
        status = fs_stat(out, &entry);
        if (status != FS_OK) {
            return status;
        }
        return (entry.attr & FS_ATTR_DIR) != 0 ? FS_ERR_IS_DIR : FS_OK;
    }

    name_length = strlen(name);
    const char *cursor = shell_search_path;
    while (*cursor != '\0') {
        const char *end = cursor;

        while (*end != '\0' && *end != ';') {
            end++;
        }
        size_t dir_length = (size_t)(end - cursor);
        if (dir_length > 0 && dir_length < FS_PATH_MAX - 2) {
            for (int with_ext = 0; with_ext < 2; with_ext++) {
                char candidate[FS_PATH_MAX];
                size_t length = 0;

                if (dir_length >= sizeof(candidate) - 2) {
                    break;
                }
                memcpy(candidate, cursor, dir_length);
                length = dir_length;
                if (candidate[length - 1] != '/') {
                    candidate[length++] = '/';
                }
                if (length + name_length + 4 >= sizeof(candidate)) {
                    break;
                }
                memcpy(candidate + length, name, name_length);
                length += name_length;
                if (with_ext != 0) {
                    memcpy(candidate + length, ".exe", 4);
                    length += 4;
                }
                candidate[length] = '\0';
                if (fs_stat(candidate, &entry) == FS_OK
                    && (entry.attr & FS_ATTR_DIR) == 0) {
                    if (length >= capacity) {
                        return FS_ERR_BAD_NAME;
                    }
                    memcpy(out, candidate, length + 1);
                    return FS_OK;
                }
            }
        }
        cursor = (*end == ';') ? end + 1 : end;
    }
    return FS_ERR_NOT_FOUND;
}

/* 校验一项 PATH 目录：绝对路径、存在、是目录；结尾的 '/' 顺手去掉（根目录保留）。
 * item 会被原地改写，返回 FS_OK 或负的错误码。 */
static int check_path_item(char *item, size_t *length)
{
    fs_entry_t entry;
    int status;

    while (*length > 1 && item[*length - 1] == '/') {
        item[--(*length)] = '\0';
    }
    if (item[0] != '/') {
        return FS_ERR_BAD_NAME;
    }
    if (*length == 1) {
        return FS_OK;                    /* 只有 "/"：根目录，不能查 fs_stat */
    }
    status = fs_stat(item, &entry);
    if (status != FS_OK) {
        return status;
    }
    return (entry.attr & FS_ATTR_DIR) == 0 ? FS_ERR_NOT_DIR : FS_OK;
}

int cmd_path(int argc, char **argv)
{
    static char next[FS_PATH_MAX];       /* shell 不重入；但别放 4 KiB 栈上 */
    size_t used = 0;
    int count = 0;

    if (argc > 2) {
        kprintf("usage: path [dir;dir...]\n");
        return 1;
    }
    if (argc == 1) {
        kprintf("path: %s\n", shell_search_path);
        return 0;
    }

    const char *cursor = argv[1];
    for (;;) {
        char item[FS_PATH_MAX];
        const char *end = cursor;
        size_t length;

        while (*end != '\0' && *end != ';') {
            end++;
        }
        length = (size_t)(end - cursor);
        if (length == 0 || length >= sizeof(item)) {
            kprintf("path: %s: bad path entry\n", argv[1]);
            return 1;
        }
        memcpy(item, cursor, length);
        item[length] = '\0';
        if (item[0] != '/') {
            kprintf("path: %s: must be an absolute path\n", item);
            return 1;
        }

        int status = check_path_item(item, &length);
        if (status != FS_OK) {
            kprintf("path: %s: %s\n", item, fs_error_text(status));
            return 1;
        }
        if (count >= SHELL_PATH_MAX) {
            kprintf("path: too many entries (max %d)\n", SHELL_PATH_MAX);
            return 1;
        }
        if (used + length + (count > 0 ? 1 : 0) >= sizeof(next)) {
            kprintf("path: too long\n", argv[1]);
            return 1;
        }
        if (count > 0) {
            next[used++] = ';';
        }
        memcpy(next + used, item, length);
        used += length;
        count++;
        if (*end == '\0') {
            break;
        }
        cursor = end + 1;
    }
    next[used] = '\0';
    memcpy(shell_search_path, next, used + 1);
    kprintf("path: %s\n", shell_search_path);
    return 0;
}
