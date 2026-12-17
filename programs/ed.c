/* ed.c — 简单的行编辑器（用 userlib 的 FILE/stdio 和键盘 gets）
 *
 * 用法：ed <file>。文件不存在时从空缓冲区开始，退出前用 w 写盘。
 * 命令：
 *   a             在文件末尾追加若干行，单独一行 '.' 结束
 *   i <n>         在第 n 行前插入若干行，单独一行 '.' 结束
 *   d <n>         删除第 n 行
 *   s <n> <text>  把第 n 行替换成 text（text 可为空）
 *   l             列出带行号的全部内容
 *   w             写回文件
 *   q             退出；有未保存修改时拒绝，q! 强制丢弃
 *   h             帮助
 *
 * 全部操作走 userlib（fopen/fgets/fputs/fclose/printf/gets/strtol），
 * 不直接调用系统调用。固定容量是为了不用堆：128 行、每行最多 159 字节。
 */
#include "userlib.h"

#define ED_MAX_LINES 128
#define ED_LINE_MAX  160

static char ed_lines[ED_MAX_LINES][ED_LINE_MAX];
static int ed_line_count;
static int ed_modified;
static const char *ed_path;

static const char *skip_spaces(const char *text)
{
    while (*text == ' ' || *text == '\t') {
        text++;
    }
    return text;
}

/* 命令词匹配（允许尾部空格）；如 "q " 也算 q */
static int command_is(const char *text, const char *name)
{
    size_t length = strlen(name);

    if (strncmp(text, name, length) != 0) {
        return 0;
    }
    return *skip_spaces(text + length) == '\0';
}

/* 解析 1..max_value 的行号；rest 指向数字后面的位置 */
static int parse_number(const char *text, int max_value, int *number,
                        const char **rest)
{
    char *end;
    long value;

    text = skip_spaces(text);
    if (*text < '0' || *text > '9') {
        return 0;
    }
    value = strtol(text, &end, 10);
    if (value < 1 || value > max_value) {
        return 0;
    }
    if (*end != '\0' && *end != ' ' && *end != '\t') {
        return 0;
    }
    *number = (int)value;
    *rest = end;
    return 1;
}

static void insert_line(int at, const char *text)
{
    int index;

    for (index = ed_line_count; index > at; index--) {
        strcpy(ed_lines[index], ed_lines[index - 1]);
    }
    strcpy(ed_lines[at], text);
    ed_line_count++;
}

static void delete_line(int index)
{
    int at;

    for (at = index; at + 1 < ed_line_count; at++) {
        strcpy(ed_lines[at], ed_lines[at + 1]);
    }
    ed_line_count--;
}

static int load_file(void)
{
    FILE *file;
    char buffer[ED_LINE_MAX + 2];

    file = fopen(ed_path, "r");
    if (file == NULL) {
        if (errno == ENOENT) {
            printf("ed: new file %s\n", ed_path);
            return 0;
        }
        printf("ed: %s: %s\n", ed_path, strerror(errno));
        return -1;
    }

    while (fgets(buffer, (int)sizeof(buffer), file) != NULL) {
        size_t length = strlen(buffer);

        if (length > 0 && buffer[length - 1] == '\n') {
            buffer[--length] = '\0';
        } else if (!feof(file)) {
            printf("ed: line longer than %d characters\n", ED_LINE_MAX - 1);
            fclose(file);
            return -1;
        }
        if (length > 0 && buffer[length - 1] == '\r') {
            buffer[--length] = '\0';
        }
        if (length >= ED_LINE_MAX) {
            printf("ed: line longer than %d characters\n", ED_LINE_MAX - 1);
            fclose(file);
            return -1;
        }
        if (ed_line_count >= ED_MAX_LINES) {
            printf("ed: file has too many lines (max %d)\n", ED_MAX_LINES);
            fclose(file);
            return -1;
        }
        strcpy(ed_lines[ed_line_count], buffer);
        ed_line_count++;
    }
    if (ferror(file)) {
        int error = errno;

        fclose(file);
        printf("ed: %s: %s\n", ed_path, strerror(error));
        return -1;
    }
    fclose(file);
    printf("ed: loaded %s (%d lines)\n", ed_path, ed_line_count);
    return 0;
}

static int save_file(void)
{
    FILE *file;
    int index;

    file = fopen(ed_path, "w");
    if (file == NULL) {
        printf("ed: %s: %s\n", ed_path, strerror(errno));
        return -1;
    }
    for (index = 0; index < ed_line_count; index++) {
        if (fputs(ed_lines[index], file) == EOF || fputc('\n', file) == EOF) {
            int error = errno;

            fclose(file);
            printf("ed: %s: %s\n", ed_path, strerror(error));
            return -1;
        }
    }
    if (fclose(file) != 0) {
        printf("ed: %s: %s\n", ed_path, strerror(errno));
        return -1;
    }
    ed_modified = 0;
    printf("ed: wrote %d lines to %s\n", ed_line_count, ed_path);
    return 0;
}

static void list_file(void)
{
    int index;

    if (ed_line_count == 0) {
        printf("ed: (empty)\n");
        return;
    }
    for (index = 0; index < ed_line_count; index++) {
        printf("%3d: %s\n", index + 1, ed_lines[index]);
    }
}

static void read_block(int at)
{
    char line[ED_LINE_MAX];
    int added = 0;
    int reported_full = 0;

    for (;;) {
        if (gets(line, (int)sizeof(line)) < 0) {
            break;
        }
        if (strcmp(line, ".") == 0) {
            break;
        }
        if (ed_line_count >= ED_MAX_LINES) {
            if (!reported_full) {
                printf("ed: too many lines (max %d)\n", ED_MAX_LINES);
                reported_full = 1;
            }
            continue;
        }
        insert_line(at + added, line);
        added++;
    }
    if (added > 0) {
        ed_modified = 1;
        printf("ed: added %d line(s)\n", added);
    }
}

static void print_help(void)
{
    printf("ed: commands (end text blocks with a single '.')\n"
           "  a              append lines\n"
           "  i <n>          insert lines before line n\n"
           "  d <n>          delete line n\n"
           "  s <n> <text>   replace line n\n"
           "  l              list numbered lines\n"
           "  w              write file\n"
           "  q              quit (q! discards changes)\n"
           "  h              show this help\n");
}

int main(int argc, char **argv)
{
    char line[ED_LINE_MAX];

    if (argc < 2) {
        printf("usage: ed <file>\n");
        return 1;
    }
    ed_path = argv[1];
    if (load_file() != 0) {
        return 1;
    }
    printf("ed: h for help\n");

    for (;;) {
        printf("ed> ");
        if (gets(line, (int)sizeof(line)) < 0) {
            printf("\n");
            break;
        }
        const char *command = skip_spaces(line);
        int number;
        const char *rest;

        if (*command == '\0') {
            continue;
        }
        if (command_is(command, "a")) {
            read_block(ed_line_count);
        } else if (command_is(command, "l") || command_is(command, "p")) {
            list_file();
        } else if (command_is(command, "w")) {
            save_file();
        } else if (command_is(command, "h")) {
            print_help();
        } else if (command_is(command, "q")) {
            if (ed_modified) {
                printf("ed: unsaved changes (w = save, q! = discard)\n");
            } else {
                break;
            }
        } else if (command_is(command, "q!")) {
            break;
        } else if (command[0] == 'i' && (command[1] == ' ' ||
                   command[1] == '\t' || command[1] == '\0')) {
            if (!parse_number(command + 1, ed_line_count + 1, &number, &rest) ||
                *skip_spaces(rest) != '\0') {
                printf("ed: usage: i <n> (1..%d)\n", ed_line_count + 1);
            } else {
                read_block(number - 1);
            }
        } else if (command[0] == 'd' && (command[1] == ' ' ||
                   command[1] == '\t' || command[1] == '\0')) {
            if (!parse_number(command + 1, ed_line_count, &number, &rest) ||
                *skip_spaces(rest) != '\0') {
                printf("ed: usage: d <n> (1..%d)\n", ed_line_count);
            } else {
                delete_line(number - 1);
                ed_modified = 1;
                printf("ed: deleted line %d\n", number);
            }
        } else if (command[0] == 's' && (command[1] == ' ' ||
                   command[1] == '\t' || command[1] == '\0')) {
            if (!parse_number(command + 1, ed_line_count, &number, &rest)) {
                printf("ed: usage: s <n> <text> (1..%d)\n", ed_line_count);
            } else {
                rest = skip_spaces(rest);
                strcpy(ed_lines[number - 1], rest);
                ed_modified = 1;
                printf("ed: replaced line %d\n", number);
            }
        } else {
            printf("ed: unknown command (h for help)\n");
        }
    }
    return 0;
}
