/* shell.c — 交互式命令行
 *
 * 结构：一张静态命令表负责分发，每个命令是一个 int (*)(int, char **)。
 * 新增命令只需要写一个函数 + 在 commands[] 里加一行。
 */
#include "shell.h"
#include "ata.h"
#include "boot_info.h"
#include "console.h"
#include "fat16.h"
#include "io.h"
#include "keyboard.h"
#include "loader.h"
#include "selftest.h"
#include "string.h"
#include "types.h"

#define SHELL_LINE_MAX   320          /* 名字上限 255，加上命令和参数要装得下 */
#define SHELL_ARG_MAX    8
#define SHELL_LIST_MAX   32
#define SHELL_READ_MAX   2048
#define SHELL_TEXT_MAX   512

typedef int (*command_fn_t)(int argc, char **argv);

typedef struct {
    const char *name;
    const char *usage;
    const char *description;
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
static int cmd_run(int argc, char **argv);
static int cmd_mem(int argc, char **argv);
static int cmd_info(int argc, char **argv);
static int cmd_clear(int argc, char **argv);
static int cmd_reboot(int argc, char **argv);

static const command_t commands[] = {
    { "help",   "help",        "list all commands",       cmd_help   },
    { "ls",     "ls [path]",   "list directory contents", cmd_ls     },
    { "cat",    "cat <file>",  "print a file",           cmd_cat    },
    { "write",  "write <file> [text]", "create/overwrite a file", cmd_write },
    { "rm",     "rm <file>...", "delete files",          cmd_rm     },
    { "mkdir",  "mkdir <dir>", "create a directory",     cmd_mkdir  },
    { "rmdir",  "rmdir <dir>", "remove an empty directory", cmd_rmdir },
    { "run",    "run <file.bin>", "load and run a program", cmd_run  },
    { "mem",    "mem",         "show the E820 memory map", cmd_mem   },
    { "info",   "info",        "show disk and filesystem info", cmd_info },
    { "fstest", "fstest [big|names|fill]", "run filesystem self-tests", selftest_command },
    { "clear",  "clear",       "clear the screen",       cmd_clear  },
    { "reboot", "reboot",      "restart the machine",    cmd_reboot },
};

#define COMMAND_COUNT (sizeof(commands) / sizeof(commands[0]))

static char  line_buffer[SHELL_LINE_MAX];
static char *argument_vector[SHELL_ARG_MAX];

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

/* ---------------------------------------------------------------- 命令 */

static int cmd_help(int argc, char **argv)
{
    UNUSED(argc);
    UNUSED(argv);

    kprintf("Available commands:\n");
    for (unsigned i = 0; i < COMMAND_COUNT; i++) {
        console_write("  ");
        print_padded(commands[i].usage, 24);
        kprintf("%s\n", commands[i].description);
    }
    return 0;
}

static int cmd_clear(int argc, char **argv)
{
    UNUSED(argc);
    UNUSED(argv);
    console_clear();
    return 0;
}

static int cmd_ls(int argc, char **argv)
{
    const char *path = (argc > 1) ? argv[1] : "/";
    /* 32 项 × 264 字节 ≈ 8 KiB：名字上限提到 255 之后不能再放栈上 */
    static fs_entry_t entries[SHELL_LIST_MAX];

    int count = fs_list(path, entries, SHELL_LIST_MAX);
    if (count < 0) {
        kprintf("ls: %s: %s\n", path, fs_error_text(count));
        return 1;
    }
    if (count == 0) {
        kprintf("(empty directory)\n");
        return 0;
    }

    for (int i = 0; i < count; i++) {
        /* 长名可能比列宽还长，至少要保证名字和后面的大小之间有一个空格 */
        int width = (int)strlen(entries[i].name) + 1;
        print_padded(entries[i].name, (width < 22) ? 22 : width);
        if ((entries[i].attr & FS_ATTR_DIR) != 0) {
            console_write("<DIR>");
        } else {
            kprintf("%u bytes", entries[i].size);
        }
        /* 只读项标出来，否则用户不明白为什么 rm 会失败 */
        if ((entries[i].attr & FS_ATTR_READONLY) != 0) {
            console_write("  [ro]");
        }
        console_putc('\n');
    }
    kprintf("%d entries\n", count);
    return 0;
}

static int cmd_cat(int argc, char **argv)
{
    static uint8_t buffer[SHELL_READ_MAX] = { 0 };

    if (argc < 2) {
        kprintf("usage: cat <file>\n");
        return 1;
    }

    int length = fs_read(argv[1], buffer, SHELL_READ_MAX - 1);
    if (length < 0) {
        kprintf("cat: %s: %s\n", argv[1], fs_error_text(length));
        return 1;
    }
    buffer[length] = '\0';

    for (int i = 0; i < length; i++) {
        char ch = (char)buffer[i];
        if (ch == '\r') {
            continue;                     /* 文件里是 CRLF，控制台只认 LF */
        }
        console_putc(ch);
    }
    if (length > 0 && buffer[length - 1] != '\n') {
        console_putc('\n');
    }
    return 0;
}

static int cmd_write(int argc, char **argv)
{
    static char text[SHELL_TEXT_MAX] = { 0 };

    if (argc < 2) {
        kprintf("usage: write <file> [text...]\n");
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

    int status = fs_write(argv[1], text, (uint32_t)length);
    if (status != FS_OK) {
        kprintf("write: %s: %s\n", argv[1], fs_error_text(status));
        return 1;
    }
    kprintf("wrote %d bytes to %s\n", length, argv[1]);
    return 0;
}

static int cmd_rm(int argc, char **argv)
{
    if (argc < 2) {
        kprintf("usage: rm <file>...\n");
        return 1;
    }

    int failed = 0;
    for (int i = 1; i < argc; i++) {
        int status = fs_delete(argv[i]);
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
    if (argc < 2) {
        kprintf("usage: mkdir <dir>\n");
        return 1;
    }
    int status = fs_mkdir(argv[1]);
    if (status != FS_OK) {
        kprintf("mkdir: %s: %s\n", argv[1], fs_error_text(status));
        return 1;
    }
    kprintf("created directory %s\n", argv[1]);
    return 0;
}

static int cmd_rmdir(int argc, char **argv)
{
    if (argc < 2) {
        kprintf("usage: rmdir <dir>\n");
        return 1;
    }
    int status = fs_rmdir(argv[1]);
    if (status != FS_OK) {
        kprintf("rmdir: %s: %s\n", argv[1], fs_error_text(status));
        return 1;
    }
    kprintf("removed directory %s\n", argv[1]);
    return 0;
}

static int cmd_run(int argc, char **argv)
{
    if (argc < 2) {
        kprintf("usage: run <file.bin>\n");
        return 1;
    }

    int status = 0;
    int result = program_run(argv[1], &status);
    if (result != FS_OK) {
        kprintf("run: %s: %s\n", argv[1], fs_error_text(result));
        return 1;
    }
    kprintf("program exited with status %d\n", status);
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

static int read_line(char *buffer, int capacity)
{
    int length = 0;

    for (;;) {
        char ch = keyboard_getc();

        if (ch == '\n') {
            console_putc('\n');
            buffer[length] = '\0';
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
            continue;                     /* 忽略不可打印字符 */
        }
        if (length + 1 >= capacity) {
            continue;                     /* 行满，丢弃后续输入 */
        }
        buffer[length++] = ch;
        console_putc(ch);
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

        int handled = 0;
        for (unsigned i = 0; i < COMMAND_COUNT; i++) {
            if (strcmp(commands[i].name, argument_vector[0]) == 0) {
                commands[i].handler(argc, argument_vector);
                handled = 1;
                break;
            }
        }
        if (!handled) {
            kprintf("unknown command: %s (type 'help')\n", argument_vector[0]);
        }
    }
}
