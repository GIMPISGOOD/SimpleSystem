/* hello.c — M1 示例程序：跑在 ring 3，所有输出都走 int 0x80
 *
 * program_entry 必须是文件里定义的第一个函数（入口要落在镜像偏移 0），
 * 辅助函数因此放在它后面并前置声明。
 * 它不能 return——用户栈上没有返回地址——结束程序只能靠 sys_exit()。
 */
#include "program.h"
#include "syscall.h"

static void     write_str(const char *text);
static void     write_uint(uint32_t value);
static void     write_hex(uint32_t value);
static uint32_t read_cs(void);
static uint32_t text_length(const char *text);

void program_entry(void)
{
    uint32_t cs = read_cs();

    write_str("Hello from ring 3!\n");
    write_str("my cs = ");
    write_hex(cs);
    write_str(", cpl = ");
    write_uint(cs & 3u);
    write_str("\n\n");

    write_str("Every line here went through int 0x80: no direct access\n");
    write_str("to the VGA buffer, the disk, or any I/O port.\n\n");

    uint32_t total = 0;
    for (uint32_t i = 1; i <= 10; i++) {
        total += i * i;
    }
    write_str("sum of squares 1..10 = ");
    write_uint(total);
    write_str("\n");

    static const char payload[] = "payload\n";
    int written = sys_write(payload, text_length(payload));
    write_str("sys_write() returned ");
    write_uint((uint32_t)written);
    write_str(" bytes\n");

    /* 故意传一个内核地址：系统调用应该在入口就把它挡下来 */
    int rejected = sys_write((const char *)(uintptr_t)0x9000u, 4);
    write_str("write to kernel memory rejected: ");
    write_str((rejected < 0) ? "yes" : "no");
    write_str("\n");

    write_str("calling sys_exit(0)\n");
    sys_exit(0);
}

/* cs 的低两位就是当前特权级：0 = 内核，3 = 用户 */
static uint32_t read_cs(void)
{
    uint32_t cs;

    __asm__ __volatile__("mov %%cs, %0" : "=r"(cs));
    return cs;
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

static void write_uint(uint32_t value)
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
    sys_write(buffer, (uint32_t)length);
}

static void write_hex(uint32_t value)
{
    static const char digits[] = "0123456789abcdef";
    char buffer[6];

    buffer[0] = '0';
    buffer[1] = 'x';
    for (int i = 0; i < 4; i++) {
        buffer[2 + i] = digits[(value >> (12 - i * 4)) & 0xFu];
    }
    sys_write(buffer, 6);
}
