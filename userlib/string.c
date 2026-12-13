/* string.c — 用户侧的字符串/内存函数
 *
 * 内核里也有一份（kernel/lib/string.c），但不能共用：程序只映射了 0x400000
 * 起的窗口，内核代码根本不在它的地址空间里。两份实现各自只有几十行，复制比
 * 共享（也就是把内核映射给用户）安全得多。
 *
 * memset/memcpy 的符号名不能改：GCC 生成的代码有时会直接调用它们。
 */
#include "userlib.h"

void *memset(void *dst, int value, size_t count)
{
    uint8_t *bytes = (uint8_t *)dst;

    for (size_t i = 0; i < count; i++) {
        bytes[i] = (uint8_t)value;
    }
    return dst;
}

void *memcpy(void *dst, const void *src, size_t count)
{
    uint8_t *out = (uint8_t *)dst;
    const uint8_t *in = (const uint8_t *)src;

    for (size_t i = 0; i < count; i++) {
        out[i] = in[i];
    }
    return dst;
}

int memcmp(const void *a, const void *b, size_t count)
{
    const uint8_t *left = (const uint8_t *)a;
    const uint8_t *right = (const uint8_t *)b;

    for (size_t i = 0; i < count; i++) {
        if (left[i] != right[i]) {
            return (int)left[i] - (int)right[i];
        }
    }
    return 0;
}

size_t strlen(const char *text)
{
    size_t length = 0;

    while (text[length] != '\0') {
        length++;
    }
    return length;
}

int strcmp(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

int strncmp(const char *a, const char *b, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        if (a[i] != b[i] || a[i] == '\0') {
            return (int)(uint8_t)a[i] - (int)(uint8_t)b[i];
        }
    }
    return 0;
}

char *strcpy(char *dst, const char *src)
{
    size_t i = 0;

    while (src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
    return dst;
}
