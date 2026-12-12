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
#include "string.h"
#include "types.h"

#define SHELL_LINE_MAX   128
#define SHELL_ARG_MAX    8
#define SHELL_LIST_MAX   32
#define SHELL_READ_MAX   2048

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
static int cmd_mem(int argc, char **argv);
static int cmd_info(int argc, char **argv);
static int cmd_clear(int argc, char **argv);
static int cmd_reboot(int argc, char **argv);

static const command_t commands[] = {
    { "help",   "help",        "list all commands",       cmd_help   },
    { "ls",     "ls [path]",   "list directory contents", cmd_ls     },
    { "cat",    "cat <file>",  "print a file",           cmd_cat    },
    { "mem",    "mem",         "show the E820 memory map", cmd_mem   },
    { "info",   "info",        "show disk and filesystem info", cmd_info },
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
    for (int i = length; i < width; i++) {
        console_putc(' ');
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
        print_padded(commands[i].usage, 16);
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
    fs_entry_t  entries[SHELL_LIST_MAX];

    int count = fs_list(path, entries, SHELL_LIST_MAX);
    if (count < 0) {
        kprintf("ls: cannot open '%s'\n", path);
        return 1;
    }
    if (count == 0) {
        kprintf("(empty directory)\n");
        return 0;
    }

    for (int i = 0; i < count; i++) {
        print_padded(entries[i].name, 14);
        if ((entries[i].attr & FS_ATTR_DIR) != 0) {
            kprintf("<DIR>\n");
        } else {
            kprintf("%u bytes\n", entries[i].size);
        }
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
        kprintf("cat: cannot read '%s'\n", argv[1]);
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
        kprintf("filesystem: FAT16, label '%s'\n", fs->volume_label);
        kprintf("  cluster size: %u bytes (%u sectors)\n", fs->cluster_bytes, fs->sectors_per_cluster);
        kprintf("  clusters: %u\n", fs->cluster_count);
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
        arguments[count++] = cursor;
        while (*cursor != '\0' && *cursor != ' ') {
            cursor++;
        }
        if (*cursor != '\0') {
            *cursor++ = '\0';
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
