/* cat.c — 第一个真正读文件的用户程序（M4b）
 *
 * M4 的验收里欠着"一个程序读 /docs/readme.txt 并打印"，这个程序就是它：
 *   sys_open  路径 -> fd（内核在进程自己的文件表里记下路径、偏移、大小）
 *   sys_read  顺序读，返回字节数，0 = 文件末尾
 *   sys_write 打到控制台
 *   sys_close 释放 fd
 *
 * 缓冲区在**用户栈**上：内核写进去之前会逐页查这个进程的页表（U 位 + 可写），
 * 所以哪怕程序传一个内核地址进来，也只会拿到 SYS_ERR_FAULT。
 */
#include "program.h"
#include "syscall.h"

static void write_str(const char *text);
static uint32_t text_length(const char *text);

void program_entry(void)
{
    char buffer[256];
    int fd = sys_open("docs/readme.txt", 0);

    if (fd < 0) {
        write_str("cat: cannot open docs/readme.txt\n");
        sys_exit(1);
    }

    for (;;) {
        int count = sys_read(fd, buffer, sizeof(buffer));

        if (count < 0) {
            write_str("cat: read failed\n");
            sys_close(fd);
            sys_exit(1);
        }
        if (count == 0) {
            break;
        }
        sys_write(buffer, (uint32_t)count);
    }

    sys_close(fd);
    write_str("cat: end of file\n");
    sys_exit(0);
}

static void write_str(const char *text)
{
    sys_write(text, text_length(text));
}

static uint32_t text_length(const char *text)
{
    uint32_t length = 0;

    while (text[length] != '\0') {
        length++;
    }
    return length;
}
