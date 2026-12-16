/* shell_fs.c — 文件系统相关命令：ls / cat / write / rm / mkdir / rmdir / mv / cd / pwd / df
 *
 * 从 shell.c 拆出来的：这些命令只依赖 fat16.h 的公开接口和 shell 的路径/分页工具，
 * 和进程、硬件没有任何关系。拆开之后没有哪个文件超过 400 行。
 */
#include "shell_internal.h"
#include "fsck.h"

static void print_entry(const fs_entry_t *entry)
{
    /* 长名可能比列宽还长，至少要保证名字和后面的大小之间有一个空格 */
    int width = (int)strlen(entry->name) + 1;
    console_write_padded(entry->name, (width < 22) ? 22 : width);
    if ((entry->attr & FS_ATTR_DIR) != 0) {
        console_write("<DIR>");
    } else {
        kprintf("%u bytes", entry->size);
    }
    /* 只读项标出来，否则用户不明白为什么 rm 会失败 */
    if ((entry->attr & FS_ATTR_READONLY) != 0) {
        console_write("  [ro]");
    }
    console_putc('\n');
}

int cmd_ls(int argc, char **argv)
{
    /* 20 项 × 264 字节 ≈ 5 KiB：名字上限 255 之后不能再放栈上。
     * 数组多留一格：多取一项只为了知道"后面还有没有"，它不打印。 */
    static fs_entry_t entries[SHELL_LIST_MAX + 1];
    char path[FS_PATH_MAX];

    if (path_argument("ls", (argc > 1) ? argv[1] : ".", path) != FS_OK) {
        return 1;
    }

    int offset = 0;
    int total = 0;
    int first_page = 1;

    for (;;) {
        int count = fs_list(path, entries, SHELL_LIST_MAX + 1, offset);
        if (count < 0) {
            kprintf("ls: %s: %s\n", (argc > 1) ? argv[1] : path, fs_error_text(count));
            return 1;
        }
        if (count == 0 && first_page) {
            kprintf("(empty directory)\n");
            return 0;
        }

        /* 多出来的那一项说明还有下一页；正好一页就不该再问一次 */
        int more = (count > SHELL_LIST_MAX);
        if (more) {
            count = SHELL_LIST_MAX;
        }
        for (int i = 0; i < count; i++) {
            print_entry(&entries[i]);
        }
        offset += count;
        total += count;
        first_page = 0;
        if (!more) {
            break;
        }
        if (!page_prompt()) {
            break;
        }
    }

    kprintf("%d entr%s\n", total, (total == 1) ? "y" : "ies");
    return 0;
}

int cmd_cat(int argc, char **argv)
{
    static char buffer[SHELL_READ_MAX];
    char path[FS_PATH_MAX];
    fs_entry_t entry;
    uint32_t offset = 0;
    uint32_t total = 0xFFFFFFFFu;       /* 拿不到大小就当成"后面还有" */
    int lines = 0;
    int last_char = '\n';
    int stop = 0;

    if (argc < 2) {
        kprintf("usage: cat <file>\n");
        return 1;
    }
    if (argc > 2) {
        kprintf("cat: built-in cat takes one file (use more.exe for pipelines)\n");
        return 1;
    }
    if (path_argument("cat", argv[1], path) != FS_OK) {
        return 1;
    }
    if (fs_stat(path, &entry) == FS_OK) {
        total = entry.size;
    }

    while (!stop) {
        int length = fs_read_at(path, offset, buffer, sizeof(buffer));
        if (length < 0) {
            kprintf("cat: %s: %s\n", argv[1], fs_error_text(length));
            return 1;
        }
        if (length == 0) {
            break;
        }
        for (int i = 0; i < length; i++) {
            char ch = buffer[i];
            if (ch == '\r') {
                continue;                       /* 文件里是 CRLF，控制台只认 LF */
            }
            console_putc(ch);
            last_char = ch;
            if (ch == '\n' && ++lines >= SHELL_PAGE_LINES) {
                lines = 0;
                /* 文件在这一行结束就不再问：多按一次键很恼人，而且那个
                 * 多余的按键会吞掉下一条命令的头几个字符。 */
                if (offset + (uint32_t)i + 1u >= total) {
                    continue;
                }
                if (!page_prompt()) {
                    stop = 1;
                    break;
                }
            }
        }
        offset += (uint32_t)length;
        if (length < (int)sizeof(buffer)) {
            break;
        }
    }

    if (last_char != '\n') {
        console_putc('\n');
    }
    return 0;
}

int cmd_write(int argc, char **argv)
{
    static char text[SHELL_TEXT_MAX];
    char path[FS_PATH_MAX];

    if (argc < 2) {
        kprintf("usage: write <file> [text...]\n");
        return 1;
    }
    if (path_argument("write", argv[1], path) != FS_OK) {
        return 1;
    }

    /* 把剩余参数用单个空格拼起来，末尾补换行，方便 cat 直接看 */
    int length = 0;
    for (int i = 2; i < argc; i++) {
        if (i > 2 && length < SHELL_TEXT_MAX - 1) {
            text[length++] = ' ';
        }
        for (const char *p = argv[i]; *p != '\0' && length < SHELL_TEXT_MAX - 1; p++) {
            text[length++] = *p;
        }
    }
    if (length < SHELL_TEXT_MAX - 1) {
        text[length++] = '\n';
    }
    text[length] = '\0';

    int status = fs_write(path, text, (uint32_t)length);
    if (status != FS_OK) {
        kprintf("write: %s: %s\n", argv[1], fs_error_text(status));
        return 1;
    }
    kprintf("wrote %d bytes to %s\n", length, argv[1]);
    return 0;
}

int cmd_rm(int argc, char **argv)
{
    char path[FS_PATH_MAX];

    if (argc < 2) {
        kprintf("usage: rm <file>...\n");
        return 1;
    }

    int failed = 0;
    for (int i = 1; i < argc; i++) {
        if (path_argument("rm", argv[i], path) != FS_OK) {
            failed = 1;
            continue;
        }
        int status = fs_delete(path);
        if (status == FS_OK) {
            kprintf("removed %s\n", argv[i]);
        } else {
            kprintf("rm: %s: %s\n", argv[i], fs_error_text(status));
            failed = 1;
        }
    }
    return failed;
}

int cmd_mkdir(int argc, char **argv)
{
    char path[FS_PATH_MAX];

    if (argc < 2) {
        kprintf("usage: mkdir <dir>\n");
        return 1;
    }
    if (path_argument("mkdir", argv[1], path) != FS_OK) {
        return 1;
    }
    int status = fs_mkdir(path);
    if (status != FS_OK) {
        kprintf("mkdir: %s: %s\n", argv[1], fs_error_text(status));
        return 1;
    }
    kprintf("created directory %s\n", argv[1]);
    return 0;
}

int cmd_rmdir(int argc, char **argv)
{
    char path[FS_PATH_MAX];

    if (argc < 2) {
        kprintf("usage: rmdir <dir>\n");
        return 1;
    }
    if (path_argument("rmdir", argv[1], path) != FS_OK) {
        return 1;
    }
    int status = fs_rmdir(path);
    if (status != FS_OK) {
        kprintf("rmdir: %s: %s\n", argv[1], fs_error_text(status));
        return 1;
    }
    kprintf("removed directory %s\n", argv[1]);
    return 0;
}

int cmd_mv(int argc, char **argv)
{
    char from[FS_PATH_MAX];
    char to[FS_PATH_MAX];

    if (argc < 3) {
        kprintf("usage: mv <old> <new>\n");
        return 1;
    }
    if (path_argument("mv", argv[1], from) != FS_OK) {
        return 1;
    }
    if (path_argument("mv", argv[2], to) != FS_OK) {
        return 1;
    }

    int result = fs_rename(from, to);
    if (result != FS_OK) {
        kprintf("mv: %s: %s\n", argv[1], fs_error_text(result));
        return 1;
    }
    kprintf("renamed %s to %s\n", argv[1], argv[2]);
    return 0;
}

int cmd_cd(int argc, char **argv)
{
    char path[FS_PATH_MAX];
    fs_entry_t entry;

    if (argc < 2) {
        path[0] = '/';
        path[1] = '\0';
    } else if (path_argument("cd", argv[1], path) != FS_OK) {
        return 1;
    }

    /* 根目录不是目录项，fs_stat 查不到它，所以单独放行 */
    if (strcmp(path, "/") != 0) {
        int status = fs_stat(path, &entry);
        if (status != FS_OK) {
            kprintf("cd: %s: %s\n", argv[1], fs_error_text(status));
            return 1;
        }
        if ((entry.attr & FS_ATTR_DIR) == 0) {
            kprintf("cd: %s: not a directory\n", argv[1]);
            return 1;
        }
    }
    memcpy(shell_current_dir, path, strlen(path) + 1);
    return 0;
}

int cmd_pwd(int argc, char **argv)
{
    UNUSED(argc);
    UNUSED(argv);
    kprintf("%s\n", shell_current_dir);
    return 0;
}

int cmd_df(int argc, char **argv)
{
    UNUSED(argc);
    UNUSED(argv);

    const fs_info_t *info = fs_get_info();
    uint32_t free_clusters = 0;

    if (!info->mounted) {
        kprintf("df: filesystem not mounted\n");
        return 1;
    }
    if (fs_free_clusters(&free_clusters) != FS_OK) {
        kprintf("df: cannot read the free cluster count\n");
        return 1;
    }

    uint32_t total = info->cluster_count;
    uint32_t used = (free_clusters <= total) ? (total - free_clusters) : total;
    uint32_t cluster_bytes = info->cluster_bytes;

    kprintf("filesystem: %s, %u byte clusters\n", info->is_fat32 ? "FAT32" : "FAT16",
            cluster_bytes);
    kprintf("  clusters: %u total, %u used, %u free\n", total, used, free_clusters);
    kprintf("  size: %u KiB, used %u KiB, free %u KiB\n",
            (total * cluster_bytes) / 1024,
            (used * cluster_bytes) / 1024,
            (free_clusters * cluster_bytes) / 1024);
    return 0;
}


int cmd_fsck(int argc, char **argv)
{
    UNUSED(argc);
    UNUSED(argv);
    return fsck_run() == 0 ? 0 : 1;
}
