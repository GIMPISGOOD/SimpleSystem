/* hello.c — M0 示例程序
 *
 * 编译成平铺二进制，由内核加载到 0x400000 并调用。
 * 注意 program_entry 必须是文件里定义的第一个函数：构建脚本会断言它落在
 * 镜像偏移 0，也就是加载地址本身。辅助函数因此放在它后面并前置声明。
 */
#include "program.h"

static uint32_t checksum(const char *text);
static void write_uint(const program_api_t *api, uint32_t value);

int program_entry(const program_api_t *api)
{
    if (api == NULL || api->magic != PROGRAM_API_MAGIC) {
        return 1;                               /* API 版本不对，直接退出 */
    }

    api->write("Hello from a loaded program!\n");
    api->write("I am a flat binary read from the FAT16 disk,\n");
    api->write("loaded at 0x400000 and called by the kernel.\n\n");

    /* 算点东西，证明是真的在执行指令，而不是把字符串搬上屏幕 */
    uint32_t total = 0;
    for (uint32_t i = 1; i <= 10; i++) {
        total += i * i;
    }

    api->write("sum of squares 1..10 = ");
    write_uint(api, total);
    api->write("\n");

    api->write("checksum(\"hello\") = ");
    write_uint(api, checksum("hello"));
    api->write("\n");

    api->write("done, returning to the kernel\n");
    return 0;
}

/* 简单的字符串散列，用来产出一些不可预知的数字 */
static uint32_t checksum(const char *text)
{
    uint32_t sum = 0;

    while (*text != '\0') {
        sum = sum * 31u + (uint32_t)(uint8_t)*text;
        text++;
    }
    return sum;
}

/* 程序里没有 kprintf，自己实现一个十进制输出：这本身就是"程序自带运行时"的雏形 */
static void write_uint(const program_api_t *api, uint32_t value)
{
    char buffer[12];
    int length = 0;

    do {
        buffer[length++] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value != 0);

    for (int i = 0; i < length / 2; i++) {
        char swap = buffer[i];
        buffer[i] = buffer[length - 1 - i];
        buffer[length - 1 - i] = swap;
    }
    buffer[length] = '\0';

    api->write(buffer);
}
