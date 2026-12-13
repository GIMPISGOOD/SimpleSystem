/* cat.c — 读文件：open / read / close
 *
 * 用法：run cat.exe [path]，默认 docs/readme.txt。
 * 缓冲区在用户栈上；内核写进去之前会逐页查这个进程的页表（U 位 + 可写）。
 */
#include "userlib.h"
#include "syscall.h"

int main(int argc, char **argv)
{
    char buffer[256];
    const char *path = (argc > 1) ? argv[1] : "docs/readme.txt";
    int fd = sys_open(path, 0);

    if (fd < 0) {
        printf("cat: cannot open %s\n", path);
        return 1;
    }

    for (;;) {
        int count = sys_read(fd, buffer, sizeof(buffer));

        if (count < 0) {
            printf("cat: read failed\n");
            sys_close(fd);
            return 1;
        }
        if (count == 0) {
            break;
        }
        sys_write(buffer, (uint32_t)count);
    }

    sys_close(fd);
    printf("cat: end of file\n");
    return 0;
}
