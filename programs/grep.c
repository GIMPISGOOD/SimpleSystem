/* grep.c — 按行过滤文件（M6b）
 *
 * 用法：run grep.exe <pattern> <file>
 *
 * 做的是"读一个文件、按行筛、打到屏幕上"：open/read/close 三条系统调用，
 * 加一个手写的子串查找（userlib 里没有 strstr，也不需要为它加一个）。
 * 退出码沿用 grep 的习惯：0 = 至少匹配到一行，1 = 没匹配到。
 *
 * 行缓冲只有 256 字节：超长行会被截断成几段，每段单独匹配——对这个玩具够用，
 * 而且比"读到内存里再切"省得多。
 */
#include "userlib.h"
#include "syscall.h"

#define GREP_LINE_MAX 256
#define GREP_CHUNK    512

static int contains(const char *haystack, const char *needle)
{
    if (needle[0] == '\0') {
        return 1;
    }
    for (int i = 0; haystack[i] != '\0'; i++) {
        int j = 0;
        while (needle[j] != '\0' && haystack[i + j] == needle[j]) {
            j++;
        }
        if (needle[j] == '\0') {
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    char line[GREP_LINE_MAX];
    int length = 0;
    int matches = 0;
    int fd;
    static uint8_t buffer[GREP_CHUNK];

    if (argc < 3) {
        printf("usage: grep <pattern> <file>\n");
        return 1;
    }

    fd = sys_open(argv[2], 0);
    if (fd < 0) {
        printf("grep: cannot open %s\n", argv[2]);
        return 1;
    }

    for (;;) {
        int count = sys_read(fd, buffer, GREP_CHUNK);
        if (count < 0) {
            printf("grep: read failed\n");
            sys_close(fd);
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
            if (contains(line, argv[1])) {
                printf("%s\n", line);
                matches++;
            }
            length = 0;
        }
    }

    if (length > 0) {
        line[length] = '\0';
        if (contains(line, argv[1])) {
            printf("%s\n", line);
            matches++;
        }
    }

    sys_close(fd);
    printf("grep: %d line%s matched\n", matches, (matches == 1) ? "" : "s");
    return (matches > 0) ? 0 : 1;
}
