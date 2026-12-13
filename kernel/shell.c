/* shell.c — 交互式命令行
 *
 * 结构：一张静态命令表负责分发，每个命令是一个 int (*)(int, char **)。
 * 新增命令只需要写一个函数 + 在 commands[] 里加一行。
 *
 * 两条与"用户体验"有关的约定：
 *   1. 所有命令参数里的相对路径都先拼成绝对路径再交给文件系统——fs_* 层没有
 *      cwd 的概念（那是进程概念，M4 才有），`cd` 完全住在这一层；
 *   2. 会超过一屏的输出（ls、cat）都分页，分页时不再静默截断数据。
 */
#include "shell.h"
#include "ata.h"
#include "boot_info.h"
#include "console.h"
#include "fat16.h"
#include "font.h"
#include "frame.h"
#include "io.h"
#include "keyboard.h"
#include "loader.h"
#include "paging.h"
#include "proc.h"
#include "program.h"
#include "selftest.h"
#include "string.h"
#include "types.h"

#define SHELL_LINE_MAX   320          /* 名字上限 255，加上命令和参数要装得下 */
#define SHELL_ARG_MAX    8
#define SHELL_LIST_MAX   20           /* ls 每页 20 条：一屏放得下明细 + 提示 */
#define SHELL_READ_MAX   2048         /* cat 每次读 2 KiB */
#define SHELL_TEXT_MAX   512          /* write 的文本上限 */
#define SHELL_PAGE_LINES 22           /* cat 每页 22 行，留出提示与命令行的位置 */
#define SHELL_HISTORY_MAX 8           /* 上下键能翻回多少条命令 */

typedef int (*command_fn_t)(int argc, char **argv);

typedef struct {
    const char *name;
    const char *usage;
    const char *description;
    const char *detail;               /* help <cmd> 的补充说明；NULL = 没有 */
    command_fn_t handler;
} command_t;

/* ---- 命令实现前置声明（命令表需要引用它们） ---- */
static int cmd_help(int argc, char **argv);
static int cmd_ls(int argc, char **argv);
static int cmd_cat(int argc, char **argv);
static int cmd_write(int argc, char **argv);
static int cmd_rm(int argc, char **argv);
static int cmd_mkdir(int argc, char **argv);
static int cmd_rmdir(int argc, char **argv);
static int cmd_mv(int argc, char **argv);
static int cmd_cd(int argc, char **argv);
static int cmd_pwd(int argc, char **argv);
static int cmd_df(int argc, char **argv);
static int cmd_echo(int argc, char **argv);
static int cmd_font(int argc, char **argv);
static int cmd_run(int argc, char **argv);
static int cmd_spawn(int argc, char **argv);
static int cmd_ps(int argc, char **argv);
static int cmd_kill(int argc, char **argv);
static int cmd_reap(int argc, char **argv);
static int cmd_mem(int argc, char **argv);
static int cmd_paging(int argc, char **argv);
static int cmd_info(int argc, char **argv);
static int cmd_clear(int argc, char **argv);
static int cmd_reboot(int argc, char **argv);

static const command_t commands[] = {
    { "help",   "help [cmd]",        "list all commands, or explain one",
      "one line per command; 'help ls' explains a single command", cmd_help },
    { "ls",     "ls [path]",         "list directory contents",
      "20 entries per page: space continues, q quits", cmd_ls },
    { "cat",    "cat <file>",        "print a file",
      "22 lines per page: space continues, q quits", cmd_cat },
    { "write",  "write <file> [text]", "create or overwrite a file",
      "arguments are joined with spaces and end with a newline (<= 511 bytes)", cmd_write },
    { "rm",     "rm <file>...",      "delete files",
      "read-only files are refused; directories need rmdir", cmd_rm },
    { "mkdir",  "mkdir <dir>",       "create a directory",
      "the parent directory must already exist", cmd_mkdir },
    { "rmdir",  "rmdir <dir>",       "remove an empty directory",
      "refuses non-empty, read-only and non-directory targets", cmd_rmdir },
    { "mv",     "mv <old> <new>",    "rename a file",
      "same volume only; rewrites the entry, data stays where it is", cmd_mv },
    { "cd",     "cd [dir]",          "change the current directory",
      "no argument goes back to '/'; '.' and '..' are understood", cmd_cd },
    { "pwd",    "pwd",               "print the current directory", NULL, cmd_pwd },
    { "df",     "df",                "show filesystem usage", NULL, cmd_df },
    { "echo",   "echo [text...]",    "print the arguments", NULL, cmd_echo },
    { "run",    "run <file.exe>",    "run a program in the foreground",
      "PE32 image, ImageBase 0x400000, 1 s cpu budget; exit/write/open/read", cmd_run },
    { "spawn",  "spawn <file.exe>",  "run a program in the background",
      "no cpu budget: it runs until it exits or you kill it", cmd_spawn },
    { "ps",     "ps",                "list processes",
      "pid, state, cpu ticks, exit status, name", cmd_ps },
    { "kill",   "kill <pid>",        "terminate a process",
      "the exit status becomes -101 (killed)", cmd_kill },
    { "reap",   "reap",              "reap exited processes",
      "non-blocking: 'run' is the blocking one", cmd_reap },
    { "mem",    "mem",               "show the E820 memory map",
      "base and length are 64-bit; type 1 is usable RAM", cmd_mem },
    { "paging", "paging",            "show the page tables and check them",
      "identity 1 MiB + 512 KiB user window + 64 KiB stack; guard pages are unmapped",
      cmd_paging },
    { "info",   "info",              "show disk and filesystem info",
      "FAT variant, cluster size, cluster count, free clusters", cmd_info },
    { "font",   "font [rom|custom]", "switch the VGA 8x16 font",
      "'font rom' falls back to the VGA ROM glyphs (always available)", cmd_font },
    { "fstest", "fstest [big|names|many|fill]", "run filesystem self-tests",
      "big/names = quick, many = 25 files for ls paging, fill = fill the disk", selftest_command },
    { "clear",  "clear",             "clear the screen", NULL, cmd_clear },
    { "reboot", "reboot",            "restart the machine", NULL, cmd_reboot },
};

#define COMMAND_COUNT (sizeof(commands) / sizeof(commands[0]))

static char  line_buffer[SHELL_LINE_MAX];
static char *argument_vector[SHELL_ARG_MAX];

/* shell 自己的当前目录：绝对路径，总是以 '/' 开头 */
static char current_dir[FS_PATH_MAX] = "/";

/* ---------------------------------------------------------------- 工具 */

static void print_padded(const char *text, int width)
{
    int length = (int)strlen(text);

    console_write(text);
    /* 超宽时也要留一个空格，否则 usage 和说明会粘在一起 */
    int padding = (width > length) ? width - length : 1;
    for (int i = 0; i < padding; i++) {
        console_putc(' ');
    }
}

/* 把文件系统的错误码翻译成一句话，避免每个命令各写一套 */
static const char *fs_error_text(int status)
{
    switch (status) {
    case FS_ERR_NOT_FOUND:   return "no such file or directory";
    case FS_ERR_IS_DIR:      return "is a directory";
    case FS_ERR_NO_SPACE:    return "no space left on device";
    case FS_ERR_IO:          return "I/O error";
    case FS_ERR_BAD_NAME:    return "invalid name";
    case FS_ERR_NOT_MOUNTED: return "filesystem not mounted";
    case FS_ERR_ACCESS:      return "read-only file";
    case FS_ERR_EXISTS:      return "already exists";
    case FS_ERR_NOT_EMPTY:   return "directory not empty";
    case FS_ERR_NOT_DIR:     return "not a directory";
    default:                 return "unknown error";
    }
}

/* ---------------------------------------------------------------- 路径 */

/* 把用户输入的路径变成绝对路径。
 *
 * 规则：'/' 开头直接用，否则拼在当前目录后面；"." 与 ".." 在这里就地折叠，
 * 因为 fs_* 层只认绝对路径、不认识这两个特殊目录。
 *
 * 返回 FS_ERR_BAD_NAME 表示路径为空或太长。 */
static int resolve_path(const char *input, char *out, size_t capacity)
{
    char work[FS_PATH_MAX];
    size_t length;

    if (input == NULL || input[0] == '\0') {
        return FS_ERR_BAD_NAME;
    }
    if (input[0] == '/') {
        length = strlen(input);
        if (length >= sizeof(work)) {
            return FS_ERR_BAD_NAME;
        }
        memcpy(work, input, length + 1);
    } else {
        size_t cwd_length = strlen(current_dir);
        int separator = !(cwd_length == 1 && current_dir[0] == '/');

        length = cwd_length + (size_t)separator + strlen(input);
        if (length >= sizeof(work)) {
            return FS_ERR_BAD_NAME;
        }
        memcpy(work, current_dir, cwd_length);
        size_t at = cwd_length;
        if (separator) {
            work[at++] = '/';
        }
        memcpy(work + at, input, strlen(input) + 1);
    }

    int result = 0;
    out[0] = '\0';
    char *cursor = work;
    while (*cursor != '\0') {
        while (*cursor == '/') {
            cursor++;
        }
        if (*cursor == '\0') {
            break;
        }
        char *segment = cursor;
        while (*cursor != '\0' && *cursor != '/') {
            cursor++;
        }
        size_t segment_length = (size_t)(cursor - segment);

        if (segment_length == 1 && segment[0] == '.') {
            continue;
        }
        if (segment_length == 2 && segment[0] == '.' && segment[1] == '.') {
            while (result > 0 && out[result - 1] != '/') {
                result--;
            }
            if (result > 0) {
                result--;                       /* 去掉分隔符 */
            }
            out[result] = '\0';
            continue;
        }
        if ((size_t)result + segment_length + 2 > capacity) {
            return FS_ERR_BAD_NAME;
        }
        out[result++] = '/';
        memcpy(out + result, segment, segment_length);
        result += (int)segment_length;
        out[result] = '\0';
    }

    if (result == 0) {
        if (capacity < 2) {
            return FS_ERR_BAD_NAME;
        }
        out[0] = '/';
        out[1] = '\0';
    }
    return FS_OK;
}

/* 解析参数里的路径；失败时由这里统一报错，命令只管返回 */
static int path_argument(const char *command, const char *input, char *out)
{
    int status = resolve_path(input, out, FS_PATH_MAX);

    if (status != FS_OK) {
        kprintf("%s: %s: %s\n", command, input, fs_error_text(status));
    }
    return status;
}

/* ---------------------------------------------------------------- 分页 */

/* 分页提示：空格/回车继续，q 退出。提示本身会被退格擦掉，不占一行。 */
static int page_prompt(void)
{
    static const char prompt[] = "-- more --";
    const int width = (int)sizeof(prompt) - 1;

    console_write(prompt);
    for (;;) {
        char ch = keyboard_getc();
        if (ch == ' ') {
            break;
        }
        if (ch == '\n') {
            console_putc('\n');                 /* 回车：换行后继续 */
            return 1;
        }
        if (ch == 'q' || ch == 'Q') {
            for (int i = 0; i < width; i++) {
                console_putc('\b');
            }
            console_putc('\n');
            return 0;
        }
    }
    for (int i = 0; i < width; i++) {
        console_putc('\b');
    }
    return 1;
}

/* ---------------------------------------------------------------- 命令 */

static const command_t *find_command(const char *name)
{
    for (unsigned i = 0; i < COMMAND_COUNT; i++) {
        if (strcmp(commands[i].name, name) == 0) {
            return &commands[i];
        }
    }
    return NULL;
}

static int cmd_help(int argc, char **argv)
{
    if (argc > 1) {
        const command_t *command = find_command(argv[1]);

        if (command == NULL) {
            kprintf("help: %s: no such command\n", argv[1]);
            return 1;
        }
        kprintf("usage: %s\n", command->usage);
        kprintf("  %s\n", command->description);
        if (command->detail != NULL) {
            kprintf("  %s\n", command->detail);
        }
        return 0;
    }

    /* 命令表已经超过一屏，所以和 ls/cat 一样分页：每页 20 行，空格继续。
     * 每页留出 5 行余量给提示行和下一屏的 header。 */
    static const int per_page = 20;
    int printed = 0;

    kprintf("Available commands:\n");
    for (unsigned i = 0; i < COMMAND_COUNT; i++) {
        if (printed == per_page) {
            if (!page_prompt()) {
                return 0;
            }
            printed = 0;
        }
        console_write("  ");
        print_padded(commands[i].usage, 24);
        kprintf("%s\n", commands[i].description);
        printed++;
    }
    kprintf("Type 'help <command>' for more.\n");
    return 0;
}

static int cmd_clear(int argc, char **argv)
{
    UNUSED(argc);
    UNUSED(argv);
    console_clear();
    return 0;
}

static void print_entry(const fs_entry_t *entry)
{
    /* 长名可能比列宽还长，至少要保证名字和后面的大小之间有一个空格 */
    int width = (int)strlen(entry->name) + 1;
    print_padded(entry->name, (width < 22) ? 22 : width);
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

static int cmd_ls(int argc, char **argv)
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

static int cmd_cat(int argc, char **argv)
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

static int cmd_write(int argc, char **argv)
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

static int cmd_rm(int argc, char **argv)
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

static int cmd_mkdir(int argc, char **argv)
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

static int cmd_rmdir(int argc, char **argv)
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

static int cmd_mv(int argc, char **argv)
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

static int cmd_cd(int argc, char **argv)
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
    memcpy(current_dir, path, strlen(path) + 1);
    return 0;
}

static int cmd_pwd(int argc, char **argv)
{
    UNUSED(argc);
    UNUSED(argv);
    kprintf("%s\n", current_dir);
    return 0;
}

static int cmd_df(int argc, char **argv)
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

static int cmd_echo(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        if (i > 1) {
            console_putc(' ');
        }
        console_write(argv[i]);
    }
    console_putc('\n');
    return 0;
}

/* 字体开关：切换之后整屏（包括已经画好的文字）立刻按新字形重画，
 * 所以这也是"字体上传失败"时的退路——`font rom` 一句话就回到原样。 */
static int cmd_font(int argc, char **argv)
{
    if (argc > 1) {
        if (strcmp(argv[1], "rom") == 0) {
            font_select(0);
        } else if (strcmp(argv[1], "custom") == 0) {
            font_select(1);
        } else {
            kprintf("usage: font [rom|custom]\n");
            return 1;
        }
    }

    if (font_is_custom()) {
        kprintf("font: custom 8x16, %s\n", font_source());
    } else {
        kprintf("font: VGA ROM 8x16\n");
    }
    return 0;
}

/* spawn / run 共用的失败说明：process 层的错误码 + loader 透传的 FS 错误码 */
static void report_spawn_error(const char *command, const char *name,
                               int result, int load_error)
{
    if (result == PROC_ERR_LOAD) {
        if (load_error == PROG_ERR_FORMAT) {
            kprintf("%s: %s: not a PE image\n", command, name);
        } else {
            kprintf("%s: %s: %s\n", command, name, fs_error_text(load_error));
        }
    } else if (result == PROC_ERR_MEM) {
        kprintf("%s: %s: out of physical frames (%u of %u in use)\n",
                command, name, frame_used(), frame_total());
    } else {
        kprintf("%s: %s: no free process slot (max %d)\n", command, name, PROC_MAX);
    }
}

static int cmd_run(int argc, char **argv)
{
    char path[FS_PATH_MAX];
    int status = 0;
    int load_error = 0;

    if (argc < 2) {
        kprintf("usage: run <file.exe>\n");
        return 1;
    }
    if (path_argument("run", argv[1], path) != FS_OK) {
        return 1;
    }

    /* 前台：spawn 之后 pid 0 阻塞在这个调用里，CPU 交给子进程 */
    /* argv[0] 就是程序名，后面原样传给程序（run hello.exe a b） */
    int result = proc_run_file(path, argc - 1, &argv[1], &status, &load_error);
    if (result != 0) {
        report_spawn_error("run", argv[1], result, load_error);
        return 1;
    }
    kprintf("program exited with status %d", status);
    if (status == PROGRAM_STATUS_TIMEOUT) {
        kprintf(" (cpu budget exhausted)");
    } else if (status == PROGRAM_STATUS_KILLED) {
        kprintf(" (killed)");
    }
    kprintf("\n");
    return 0;
}

static int cmd_spawn(int argc, char **argv)
{
    char path[FS_PATH_MAX];
    int load_error = 0;

    if (argc < 2) {
        kprintf("usage: spawn <file.exe>\n");
        return 1;
    }
    if (path_argument("spawn", argv[1], path) != FS_OK) {
        return 1;
    }

    /* 后台：预算 0 = 不限。它和 shell 一起被轮转，靠 kill 收掉。 */
    int pid = proc_spawn(path, argc - 1, &argv[1], 0, &load_error);
    if (pid < 0) {
        report_spawn_error("spawn", argv[1], pid, load_error);
        return 1;
    }
    kprintf("spawned pid %d in the background\n", pid);
    return 0;
}

static int cmd_ps(int argc, char **argv)
{
    UNUSED(argc);
    UNUSED(argv);
    proc_list();
    return 0;
}

/* "12" -> 12；不是纯数字就返回 -1（没有 libc 的 strtol） */
static int parse_pid(const char *text)
{
    int value = 0;

    if (text[0] == '\0') {
        return -1;
    }
    for (int i = 0; text[i] != '\0'; i++) {
        if (text[i] < '0' || text[i] > '9') {
            return -1;
        }
        value = value * 10 + (text[i] - '0');
        if (value >= 1000) {
            return -1;
        }
    }
    return value;
}

static int cmd_kill(int argc, char **argv)
{
    if (argc < 2) {
        kprintf("usage: kill <pid>\n");
        return 1;
    }

    int pid = parse_pid(argv[1]);
    if (pid < 0) {
        kprintf("kill: %s: not a pid\n", argv[1]);
        return 1;
    }
    if (proc_kill(pid) != 0) {
        kprintf("kill: pid %d: no such process\n", pid);
        return 1;
    }
    kprintf("killed pid %d\n", pid);
    return 0;
}

static int cmd_reap(int argc, char **argv)
{
    UNUSED(argc);
    UNUSED(argv);

    int reaped = proc_reap_all();
    if (reaped == 0) {
        kprintf("reap: nothing to reap\n");
    } else {
        kprintf("reaped %d process%s\n", reaped, (reaped == 1) ? "" : "es");
    }
    return 0;
}

static int cmd_mem(int argc, char **argv)
{
    UNUSED(argc);
    UNUSED(argv);

    const boot_info_t *bi = boot_info();
    if (bi->magic != BOOT_INFO_MAGIC) {
        kprintf("mem: invalid boot info (magic=0x%08x)\n", bi->magic);
        return 1;
    }

    const e820_entry_t *entries = boot_info_e820();
    kprintf("E820 memory map: %u entries\n", bi->e820_count);
    console_write("  ");
    print_padded("base", 18);
    print_padded("length", 18);
    console_write("type\n");

    for (uint32_t i = 0; i < bi->e820_count; i++) {
        kprintf("  %08x%08x  %08x%08x  %u%s\n",
                (uint32_t)(entries[i].base >> 32), (uint32_t)entries[i].base,
                (uint32_t)(entries[i].length >> 32), (uint32_t)entries[i].length,
                entries[i].type,
                (entries[i].type == 1) ? " (usable)" : "");
    }
    return 0;
}

/* 页表实况 + 自检。之所以值得一条独立命令：分页正确与否在屏幕上看不出来，
 * 只能逐条问页表（见 kernel/mm/paging_test.c）。 */
static int cmd_paging(int argc, char **argv)
{
    UNUSED(argc);
    UNUSED(argv);

    paging_report();
    return (paging_selftest() == 0) ? 0 : 1;
}

static int cmd_info(int argc, char **argv)
{
    UNUSED(argc);
    UNUSED(argv);

    const ata_device_t *disk = ata_device();
    const fs_info_t    *fs   = fs_get_info();

    if (disk->present) {
        kprintf("disk: %s\n", disk->model);
        kprintf("  size: %u sectors (%u KiB)\n", disk->sector_count, disk->sector_count / 2);
    } else {
        kprintf("disk: no ATA device\n");
    }

    if (fs->mounted) {
        uint32_t free_clusters = 0;
        int free_ok = (fs_free_clusters(&free_clusters) == FS_OK);

        kprintf("filesystem: %s, label '%s'\n", fs->is_fat32 ? "FAT32" : "FAT16",
                fs->volume_label);
        kprintf("  cluster size: %u bytes (%u sectors)\n", fs->cluster_bytes, fs->sectors_per_cluster);
        kprintf("  clusters: %u\n", fs->cluster_count);
        if (free_ok) {
            kprintf("  free: %u clusters (%u KiB)\n", free_clusters,
                    (free_clusters * fs->cluster_bytes) / 1024);
        } else {
            kprintf("  free: unknown\n");
        }
        kprintf("  capacity: %u KiB\n", (fs->cluster_count * fs->cluster_bytes) / 1024);
    } else {
        kprintf("filesystem: not mounted\n");
    }

    /* 物理页框：进程的镜像、栈、页表都从这里拿，所以它是"还能开几个进程"的答案 */
    kprintf("memory: %u of %u frames used (%u KiB of %u KiB pool)\n",
            frame_used(), frame_total(),
            (frame_used() * FRAME_BYTES) / 1024,
            (frame_total() * FRAME_BYTES) / 1024);
    return 0;
}

static int cmd_reboot(int argc, char **argv)
{
    UNUSED(argc);
    UNUSED(argv);

    kprintf("rebooting...\n");

    /* 向 8042 键盘控制器发脉冲复位，这是最通用的重启方式 */
    for (int i = 0; i < 100; i++) {
        if ((inb(0x64) & 0x02) == 0) {
            break;
        }
    }
    outb(0x64, 0xFE);

    cpu_cli();
    for (;;) {
        cpu_hlt();
    }
    return 0;                     /* 不会执行到这里 */
}

/* ---------------------------------------------------------------- 输入 */

/* 命令历史：线性数组，满了就把最旧的挤掉。重复命令不记。 */
static char shell_history[SHELL_HISTORY_MAX][SHELL_LINE_MAX];
static int  shell_history_count;

static void history_add(const char *line)
{
    if (line[0] == '\0') {
        return;
    }
    if (shell_history_count > 0 &&
        strcmp(shell_history[shell_history_count - 1], line) == 0) {
        return;
    }
    if (shell_history_count == SHELL_HISTORY_MAX) {
        for (int i = 1; i < SHELL_HISTORY_MAX; i++) {
            memcpy(shell_history[i - 1], shell_history[i], SHELL_LINE_MAX);
        }
        shell_history_count--;
    }
    size_t length = strlen(line);
    if (length >= SHELL_LINE_MAX) {
        length = SHELL_LINE_MAX - 1;
    }
    memcpy(shell_history[shell_history_count], line, length);
    shell_history[shell_history_count][length] = '\0';
    shell_history_count++;
}

/* 把当前输入行换成 text：先退格擦干净，再逐字符打出来 */
static void replace_line(char *buffer, int *length, int capacity, const char *text)
{
    while (*length > 0) {
        console_putc('\b');
        (*length)--;
    }
    int at = 0;
    while (text[at] != '\0' && at + 1 < capacity) {
        buffer[at] = text[at];
        console_putc(text[at]);
        at++;
    }
    buffer[at] = '\0';
    *length = at;
}

static int read_line(char *buffer, int capacity)
{
    int length = 0;
    int recall = -1;                  /* -1 = 正在敲新行；否则是历史下标 */
    static char draft[SHELL_LINE_MAX];

    for (;;) {
        char ch = keyboard_getc();

        if (ch == KEY_UP) {
            if (shell_history_count == 0) {
                continue;
            }
            if (recall < 0) {
                /* 第一次往上翻：先把手头这行存起来，按 Down 回来还能看到 */
                memcpy(draft, buffer, (size_t)length);
                draft[length] = '\0';
                recall = shell_history_count - 1;
            } else if (recall > 0) {
                recall--;
            }
            replace_line(buffer, &length, capacity, shell_history[recall]);
            continue;
        }
        if (ch == KEY_DOWN) {
            if (recall < 0) {
                continue;
            }
            recall++;
            if (recall >= shell_history_count) {
                recall = -1;
                replace_line(buffer, &length, capacity, draft);
            } else {
                replace_line(buffer, &length, capacity, shell_history[recall]);
            }
            continue;
        }
        if (ch == '\n') {
            console_putc('\n');
            buffer[length] = '\0';
            history_add(buffer);
            return length;
        }
        if (ch == '\b') {
            if (length > 0) {
                length--;
                console_putc('\b');
            }
            continue;
        }
        if (ch < 0x20 || ch > 0x7E) {
            continue;                     /* 忽略其它控制键（左右键、PgUp…） */
        }
        if (length + 1 >= capacity) {
            continue;                     /* 行满，丢弃后续输入 */
        }
        buffer[length++] = ch;
        console_putc(ch);
        recall = -1;
    }
}

static int tokenize(char *line, char **arguments, int capacity)
{
    int count = 0;
    char *cursor = line;

    while (*cursor != '\0') {
        while (*cursor == ' ') {
            cursor++;
        }
        if (*cursor == '\0') {
            break;
        }
        if (count >= capacity) {
            break;
        }
        if (*cursor == '"') {
            /* "long file name.txt"：引号内的空格不再作为分隔符 */
            cursor++;
            arguments[count++] = cursor;
            while (*cursor != '\0' && *cursor != '"') {
                cursor++;
            }
            if (*cursor == '"') {
                *cursor++ = '\0';
            }
        } else {
            arguments[count++] = cursor;
            while (*cursor != '\0' && *cursor != ' ') {
                cursor++;
            }
            if (*cursor != '\0') {
                *cursor++ = '\0';
            }
        }
    }
    return count;
}

/* ---------------------------------------------------------------- 主循环 */

void shell_run(void)
{
    for (;;) {
        console_set_color(VGA_LIGHT_GREEN, VGA_BLACK);
        console_write("system> ");
        console_set_color(VGA_LIGHT_GREY, VGA_BLACK);

        int length = read_line(line_buffer, SHELL_LINE_MAX);
        if (length == 0) {
            continue;
        }

        int argc = tokenize(line_buffer, argument_vector, SHELL_ARG_MAX);
        if (argc == 0) {
            continue;
        }

        const command_t *command = find_command(argument_vector[0]);
        if (command != NULL) {
            command->handler(argc, argument_vector);
        } else {
            kprintf("unknown command: %s (type 'help')\n", argument_vector[0]);
        }
    }
}
