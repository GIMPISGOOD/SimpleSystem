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

size_t strnlen(const char *text, size_t limit)
{
    size_t length = 0;

    while (length < limit && text[length] != '\0') {
        length++;
    }
    return length;
}

char *strncpy(char *dst, const char *src, size_t count)
{
    size_t i = 0;

    while (i < count && src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    /* 标准要求：不够长就补零，而且不保证结尾有 '\0' */
    while (i < count) {
        dst[i] = '\0';
        i++;
    }
    return dst;
}

char *strcat(char *dst, const char *src)
{
    strcpy(dst + strlen(dst), src);
    return dst;
}

char *strncat(char *dst, const char *src, size_t count)
{
    size_t at = strlen(dst);
    size_t i = 0;

    while (i < count && src[i] != '\0') {
        dst[at + i] = src[i];
        i++;
    }
    dst[at + i] = '\0';
    return dst;
}

char *strchr(const char *text, int ch)
{
    for (;;) {
        if ((uint8_t)*text == (uint8_t)ch) {
            return (char *)text;
        }
        if (*text == '\0') {
            return NULL;
        }
        text++;
    }
}

char *strrchr(const char *text, int ch)
{
    const char *last = NULL;

    for (;;) {
        if ((uint8_t)*text == (uint8_t)ch) {
            last = text;
        }
        if (*text == '\0') {
            return (char *)last;
        }
        text++;
    }
}

char *strstr(const char *text, const char *needle)
{
    size_t length = strlen(needle);

    if (length == 0) {
        return (char *)text;
    }
    for (; *text != '\0'; text++) {
        if (*text == needle[0] && strncmp(text, needle, length) == 0) {
            return (char *)text;
        }
    }
    return NULL;
}

int strcasecmp(const char *a, const char *b)
{
    while (*a != '\0' && tolower((uint8_t)*a) == tolower((uint8_t)*b)) {
        a++;
        b++;
    }
    return tolower((uint8_t)*a) - tolower((uint8_t)*b);
}

int strncasecmp(const char *a, const char *b, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        int left = tolower((uint8_t)a[i]);
        int right = tolower((uint8_t)b[i]);

        if (left != right || left == 0) {
            return left - right;
        }
    }
    return 0;
}

void *memmove(void *dst, const void *src, size_t count)
{
    uint8_t *out = (uint8_t *)dst;
    const uint8_t *in = (const uint8_t *)src;

    if (out == in || count == 0) {
        return dst;
    }
    if (out < in) {
        for (size_t i = 0; i < count; i++) {
            out[i] = in[i];
        }
    } else {
        for (size_t i = count; i > 0; i--) {
            out[i - 1] = in[i - 1];
        }
    }
    return dst;
}

void *memchr(const void *memory, int ch, size_t count)
{
    const uint8_t *bytes = (const uint8_t *)memory;

    for (size_t i = 0; i < count; i++) {
        if (bytes[i] == (uint8_t)ch) {
            return (void *)(bytes + i);
        }
    }
    return NULL;
}

/* 在 text 里找第一个属于 accept 的字节；找不到返回 NULL */
char *strpbrk(const char *text, const char *accept)
{
    for (; *text != '\0'; text++) {
        if (strchr(accept, *text) != NULL) {
            return (char *)text;
        }
    }
    return NULL;
}

/* 开头连续属于 accept 的字节数 */
size_t strspn(const char *text, const char *accept)
{
    size_t length = 0;

    while (text[length] != '\0' && strchr(accept, text[length]) != NULL) {
        length++;
    }
    return length;
}

/* 开头连续不属于 accept 的字节数 */
size_t strcspn(const char *text, const char *reject)
{
    size_t length = 0;

    while (text[length] != '\0' && strchr(reject, text[length]) == NULL) {
        length++;
    }
    return length;
}

/* 用静态指针保存"上一次切到哪"：标准库就是这么做的，多线程程序才需要 strtok_r */
char *strtok(char *text, const char *delimiters)
{
    static char *cursor;

    return strtok_r(text, delimiters, &cursor);
}

/* 可重入版：状态全在 *save 里，两个 tokenizer 可以交替用 */
char *strtok_r(char *text, const char *delimiters, char **save)
{
    char *cursor;

    if (save == NULL) {
        return NULL;
    }
    cursor = (text != NULL) ? text : *save;
    if (cursor == NULL) {
        return NULL;
    }

    while (*cursor != '\0' && strchr(delimiters, *cursor) != NULL) {
        cursor++;
    }
    if (*cursor == '\0') {
        *save = cursor;
        return NULL;
    }

    char *token = cursor;
    while (*cursor != '\0' && strchr(delimiters, *cursor) == NULL) {
        cursor++;
    }
    if (*cursor != '\0') {
        *cursor = '\0';
        cursor++;
    }
    *save = cursor;
    return token;
}
