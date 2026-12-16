/* more.c — 读文件/管道：fopen / fgets / fclose
 *
 * 用法：run more.exe [path]；不给路径时从 stdin（管道）读到 EOF。
 * 用 libc 的文件流之后，读一个 2.9 KiB 的文件只发 6 次系统调用（512 字节一块），
 * 而不是逐字节几百次——每次 sys_read 都要重新解析路径、找簇链。
 */
#include "syscall.h"
#include "userlib.h"

int main(int argc, char **argv)
{
    char line[256];

    if (argc < 2) {
        /* 没给路径：从 stdin（管道）读，读到 EOF */
        static uint8_t block[256];
        for (;;) {
            int count = sys_read_in(block, sizeof(block));

            if (count <= 0) {
                break;
            }
            sys_write((const char *)block, (uint32_t)count);
        }
        printf("more: end of input\n");
        return 0;
    }

    FILE *file = fopen(argv[1], "r");

    if (file == 0) {
        printf("more: %s: %s\n", argv[1], strerror(errno));
        return 1;
    }

    while (fgets(line, sizeof(line), file) != 0) {
        fputs(line, stdout);
    }
    if (ferror(file)) {
        printf("more: read failed\n");
        fclose(file);
        return 1;
    }

    fclose(file);
    printf("more: end of file\n");
    return 0;
}
