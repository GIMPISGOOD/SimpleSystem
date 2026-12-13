/* cp.c — 复制文件：open/read + malloc + fwrite（M6a）
 *
 * 用法：run cp.exe <src> <dst>
 * 做法很直白：把源文件读进 malloc 出来的缓冲，再一次性写出去。
 * 上限 256 KiB（堆只有 512 KiB，而且 malloc 是 bump 分配器）。
 *
 * 这个程序同时演示了两件 M6a 新增的能力：程序能**写**文件（SYS_FWRITE），
 * 以及堆上拿到的大块内存真的能读写（SYS_BRK 映射了那些页）。
 */
#include "userlib.h"
#include "syscall.h"

#define CP_MAX_BYTES (256u * 1024u)

int main(int argc, char **argv)
{
    uint32_t total = 0;

    if (argc < 3) {
        printf("usage: cp <src> <dst>\n");
        return 1;
    }

    int fd = sys_open(argv[1], 0);
    if (fd < 0) {
        printf("cp: cannot open %s\n", argv[1]);
        return 1;
    }

    uint8_t *buffer = (uint8_t *)malloc(CP_MAX_BYTES);
    if (buffer == 0) {
        printf("cp: out of memory\n");
        sys_close(fd);
        return 1;
    }

    for (;;) {
        if (total >= CP_MAX_BYTES) {
            printf("cp: %s is too big (max %u bytes)\n", argv[1], CP_MAX_BYTES);
            sys_close(fd);
            return 1;
        }
        int count = sys_read(fd, buffer + total, 4096);
        if (count < 0) {
            printf("cp: read failed\n");
            sys_close(fd);
            return 1;
        }
        if (count == 0) {
            break;
        }
        total += (uint32_t)count;
    }
    sys_close(fd);

    if (sys_fwrite(argv[2], buffer, total) < 0) {
        printf("cp: cannot write %s\n", argv[2]);
        return 1;
    }

    printf("cp: %s -> %s (%u bytes)\n", argv[1], argv[2], total);
    return 0;
}
