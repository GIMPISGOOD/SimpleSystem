/* grep.c — 按行过滤文件（M6b）
 *
 * 用法：run grep.exe <pattern> <file>
 *
 * 做的是"读一个文件、按行筛、打到屏幕上"：open/read/close 三条系统调用，
 * 加 libc 的 strstr（M-bookkeeping 之后 userlib 里有了 strstr，手写的那份删掉了）。
 * 退出码沿用 grep 的习惯：0 = 至少匹配到一行，1 = 没匹配到。
 *
 * 行缓冲只有 256 字节：超长行会被截断成几段，每段单独匹配——对这个玩具够用，
 * 而且比"读到内存里再切"省得多。
 */
#include "userlib.h"
#include "syscall.h"

#define GREP_LINE_MAX 256
#define GREP_CHUNK    512

int main(int argc, char **argv)
{
    char line[GREP_LINE_MAX];
    int length = 0;
    int matches = 0;
    int fd;
    static uint8_t buffer[GREP_CHUNK];

    if (argc < 2) {
        printf("usage: grep <pattern> [file] (no file = read stdin)\n");
        return 1;
    }

    /* 没有文件名（run cat.exe x | grep.exe pat）：从 stdin 管道读 */
    int use_stdin = (argc < 3);

    fd = use_stdin ? -1 : sys_open(argv[2], 0);
    if (!use_stdin && fd < 0) {
        printf("grep: %s: %s\n", argv[2], strerror(fd));
        return 1;
    }

    for (;;) {
        int count = use_stdin ? sys_read_in(buffer, GREP_CHUNK)
                              : sys_read(fd, buffer, GREP_CHUNK);
        /* SYS_READ_IN 约定：管道写端关闭时返回 -1（是 EOF，不是错误）；
         * 文件读的 EOF 是 0。别把 -1 丢给 strerror()。 */
        if (use_stdin && count == -1) {
            break;
        }
        if (count < 0) {
            printf("grep: read: %s\n", strerror(count));
            if (!use_stdin) { sys_close(fd); }
            return 1;
        }
        if (count == 0) {
            break;
        }
        for (int i = 0; i < count; i++) {
            char ch = (char)buffer[i];

            if (ch == '\r') {
                continue;
            }
            if (ch != '\n') {
                if (length + 1 < GREP_LINE_MAX) {
                    line[length++] = ch;
                    continue;
                }
                /* 行太长：当作断行处理，避免吞掉后半段 */
            }

            line[length] = '\0';
            if (strstr(line, argv[1]) != NULL) {
                printf("%s\n", line);
                matches++;
            }
            length = 0;
        }
    }

    if (length > 0) {
        line[length] = '\0';
        if (strstr(line, argv[1]) != NULL) {
            printf("%s\n", line);
            matches++;
        }
    }

    if (!use_stdin) { sys_close(fd); }
    printf("grep: %d line%s matched\n", matches, (matches == 1) ? "" : "s");
    return (matches > 0) ? 0 : 1;
}
