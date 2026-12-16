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
#include "path.h"
#include "proc.h"
#include "program.h"
#include "selftest.h"
#include "string.h"
#include "types.h"

#define SHELL_HISTORY_MAX 8           /* 上下键能翻回多少条命令（shell.c 私有） */

typedef int (*command_fn_t)(int argc, char **argv);

typedef struct {
    const char *name;
    const char *usage;
    const char *description;
    const char *detail;               /* help <cmd> 的补充说明；NULL = 没有 */
    command_fn_t handler;
} command_t;

#include "shell_internal.h"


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
    { "fsck",   "fsck",              "check volume consistency", NULL, cmd_fsck },
    { "echo",   "echo [text...]",    "print the arguments", NULL, cmd_echo },
    { "date",   "date",              "show the real time clock",
      "also what FAT directory entries get as their timestamp", cmd_date },
    { "tick",   "tick <lines>",      "print a line every ~30 ms",
      "slow output source: good for trying scrollback", cmd_tick },
    { "run",    "run <file.exe>",    "run a program in the foreground",
      "PE32 image, 1 s cpu budget; a.exe | b.exe pipes (type | as Shift+\\)", cmd_run },
    { "spawn",  "spawn <file.exe>",  "run a program in the background",
      "no cpu budget: it runs until it exits or you kill it", cmd_spawn },
    { "path",   "path [dir;dir...]", "show or set the program search path",
      "default /BIN; bare names find programs there, a name+'.exe' also works", cmd_path },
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
static char  shell_history[SHELL_HISTORY_MAX][SHELL_LINE_MAX];
static int   shell_history_count;
static char *argument_vector[SHELL_ARG_MAX];

/* shell 自己的当前目录：绝对路径，总是以 '/' 开头 */
char shell_current_dir[FS_PATH_MAX] = "/";

/* ---------------------------------------------------------------- 工具 */

/* 把文件系统的错误码翻译成一句话，避免每个命令各写一套 */
const char *fs_error_text(int status)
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
    case FS_ERR_READONLY_DIR: return "directory is read-only";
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
/* 路径折叠现在住在 kernel/lib/path.c（纯函数，主机侧有单元测试）。
 * shell 只是把"当前目录"传进去。 */
int resolve_path(const char *input, char *out, size_t capacity)
{
    return path_join(shell_current_dir, input, out, capacity);
}

/* 解析参数里的路径；失败时由这里统一报错，命令只管返回 */
int path_argument(const char *command, const char *input, char *out)
{
    int status = resolve_path(input, out, FS_PATH_MAX);

    if (status != FS_OK) {
        kprintf("%s: %s: %s\n", command, input, fs_error_text(status));
    }
    return status;
}

/* ---------------------------------------------------------------- 分页 */

/* 分页提示：空格/回车继续，q 退出。提示本身会被退格擦掉，不占一行。 */
int page_prompt(void)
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
        /* 别的键：用户显然在敲下一条命令了。把它退回队列，分页到此为止，
         * 否则这些字符会被提示吃掉（自动化里表现为"下一条命令少了几个字"）。 */
        if (ch != 0) {
            keyboard_ungetc(ch);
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
        if (strcasecmp(commands[i].name, name) == 0) {
            return &commands[i];
        }
    }
    return NULL;
}

/* argv 里有没有管道符。只有 run 自己会解析管道；其它内置命令遇到时
 * 不能静默丢掉右半截。 */
static int has_pipe(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "|") == 0) {
            return 1;
        }
    }
    return 0;
}

int cmd_help(int argc, char **argv)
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
        console_write_padded(commands[i].usage, 24);
        kprintf("%s\n", commands[i].description);
        printed++;
    }
    kprintf("Type 'help <command>' for more.\n");
    return 0;
}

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
        console_write("system:");
        console_write(shell_current_dir);
        console_write("> ");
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
        if (command != NULL && command->handler != cmd_run
            && has_pipe(argc, argument_vector)) {
            /* 内置命令不支持管道：有同名外部程序就交给它（如 run 的管道
             * 解析），没有就明确报错，绝不把 '|' 后面的内容静默吞掉。 */
            char program[FS_PATH_MAX];

            if (shell_resolve_program(argument_vector[0], program, sizeof(program)) == FS_OK) {
                shell_run_program(argument_vector[0], argc, argument_vector, 0);
            } else {
                kprintf("%s: built-in command does not support pipes (use an external program)\n",
                        argument_vector[0]);
            }
        } else if (command != NULL) {
            command->handler(argc, argument_vector);
        } else {
            /* 不是内置命令：按 PATH 找同名程序，找到就直接跑（等同于 run） */
            char program[FS_PATH_MAX];

            if (shell_resolve_program(argument_vector[0], program, sizeof(program)) == FS_OK) {
                shell_run_program(argument_vector[0], argc, argument_vector, 0);
            } else {
                kprintf("unknown command: %s (type 'help')\n", argument_vector[0]);
            }
        }
    }
}
