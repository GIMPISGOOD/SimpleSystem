/* cat.c — 读文件：fopen / fgets / fclose
 *
 * 用法：run cat.exe [path]，默认 docs/readme.txt。
 * 用 libc 的文件流之后，读一个 2.9 KiB 的文件只发 6 次系统调用（512 字节一块），
 * 而不是逐字节几百次——每次 sys_read 都要重新解析路径、找簇链。
 */
#include "syscall.h"
#include "userlib.h"

int main(int argc, char **argv)
{
    char line[256];
    const char *path = (argc > 1) ? argv[1] : "docs/readme.txt";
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
        printf("cat: end of input\n");
        return 0;
    }

    FILE *file = fopen(path, "r");

    if (file == 0) {
        printf("cat: %s: %s\n", path, strerror(errno));
        return 1;
    }

    while (fgets(line, sizeof(line), file) != 0) {
        fputs(line, stdout);
    }
    if (ferror(file)) {
        printf("cat: read failed\n");
        fclose(file);
        return 1;
    }

    fclose(file);
    printf("cat: end of file\n");
    return 0;
}
