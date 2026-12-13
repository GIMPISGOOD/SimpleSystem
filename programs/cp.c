/* cp.c — 流式复制文件：open/read + open_write/pwrite（M6b）
 *
 * 用法：run cp.exe <src> <dst>
 *
 * 和 M6a 那版相比：不再把整个文件读进堆里，而是 4 KiB 一块地搬。
 * 所以文件大小只受磁盘限制，堆只用来给 shell/printf 用。
 * 两个 fd 都在写模式/读模式下打开，写模式会先把目标清空。
 */
#include "userlib.h"
#include "syscall.h"

#define CP_CHUNK 4096

int main(int argc, char **argv)
{
    uint32_t total = 0;

    if (argc < 3) {
        printf("usage: cp <src> <dst>\n");
        return 1;
    }

    int source = sys_open(argv[1], 0);
    if (source < 0) {
        printf("cp: %s: %s\n", argv[1], strerror(source));
        return 1;
    }

    int target = sys_open_write(argv[2]);
    if (target < 0) {
        printf("cp: %s: %s\n", argv[2], strerror(target));
        sys_close(source);
        return 1;
    }

    /* 放 .bss：用户栈只有 64 KiB，4 KiB 的缓冲放栈上也还行，但 .bss 更稳 */
    static uint8_t buffer[CP_CHUNK];

    for (;;) {
        int count = sys_read(source, buffer, CP_CHUNK);
        if (count < 0) {
            printf("cp: read: %s\n", strerror(count));
            sys_close(source);
            sys_close(target);
            return 1;
        }
        if (count == 0) {
            break;
        }
        int written = sys_pwrite(target, buffer, (uint32_t)count);
        if (written < 0) {
            printf("cp: write: %s\n", strerror(written));
            sys_close(source);
            sys_close(target);
            return 1;
        }
        total += (uint32_t)count;
    }

    sys_close(source);
    sys_close(target);

    printf("cp: %s -> %s (%u bytes)\n", argv[1], argv[2], total);
    return 0;
}
