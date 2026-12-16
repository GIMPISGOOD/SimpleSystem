/* stdlib.c — 数字解析、绝对值、排序
 *
 * 不碰系统调用，主机侧有单元测试（malloc/strdup 不在这里：那两个要
 * SYS_BRK，放 malloc.c，主机上没法链接）。注意 strtol/strtoul 会写
 * errors.c 里的全局 errno，所以主机单测的链接命令必须带 errors.c
 * （Makefile 的 UNIT_BIN 已经包含它）；本文件不是无全局状态的可重入实现。
 *
 * 与标准库一致的细节：
 *   - strtol 跳过前导空白，认 '+'/'-'，base 0 时按 0x/0 前缀猜进制；
 *   - base 非 0 且不在 2..36 时不转换，返回 0、endptr 指回原串、errno=EINVAL；
 *   - 溢出时 strtol/strtoul 分别钳位到 LONG_MAX/LONG_MIN、ULONG_MAX，
 *     置 errno=ERANGE；endptr 仍指向已消费数字的末尾（不是开头）；
 *   - endptr 在没有解析到任何数字时指回原始字符串；
 *   - qsort 用比较函数，元素按字节交换，对任意 size 都成立。
 */
#include "userlib.h"

int abs(int value)
{
    /* 用无符号取反，避免 abs(INT_MIN) 触发有符号溢出 UB */
    return (value < 0) ? (int)(0u - (unsigned int)value) : value;
}

long labs(long value)
{
    return (value < 0) ? (long)(0UL - (unsigned long)value) : value;
}

/* 一个字符对应的数字值，非法字符返回 -1 */
static int digit_value(int ch)
{
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'z') {
        return ch - 'a' + 10;
    }
    if (ch >= 'A' && ch <= 'Z') {
        return ch - 'A' + 10;
    }
    return -1;
}

long strtol(const char *text, char **end, int base)
{
    const char *cursor = text;
    int negative = 0;
    unsigned long value = 0;
    unsigned long limit;
    int digits = 0;
    int overflow = 0;

    if (base != 0 && (base < 2 || base > 36)) {
        if (end != NULL) {
            *end = (char *)text;
        }
        errno = EINVAL;
        return 0;
    }

    while (isspace((uint8_t)*cursor)) {
        cursor++;
    }
    if (*cursor == '+' || *cursor == '-') {
        negative = (*cursor == '-');
        cursor++;
    }

    if (base == 0) {
        if (cursor[0] == '0' && (cursor[1] == 'x' || cursor[1] == 'X') &&
            isxdigit((uint8_t)cursor[2])) {
            base = 16;
            cursor += 2;
        } else if (cursor[0] == '0') {
            base = 8;
        } else {
            base = 10;
        }
    } else if (base == 16 && cursor[0] == '0' &&
               (cursor[1] == 'x' || cursor[1] == 'X') &&
               isxdigit((uint8_t)cursor[2])) {
        cursor += 2;
    }
    /* 负数能多容纳一个 LONG_MIN（|LONG_MIN| = LONG_MAX + 1）。 */
    limit = negative ? ((unsigned long)LONG_MAX + 1UL) : (unsigned long)LONG_MAX;

    for (;;) {
        int digit = digit_value((uint8_t)*cursor);
        if (digit < 0 || digit >= base) {
            break;
        }
        if (!overflow) {
            if (value > (limit - (unsigned long)digit) / (unsigned long)base) {
                overflow = 1;
            } else {
                value = value * (unsigned long)base + (unsigned long)digit;
            }
        }
        cursor++;
        digits++;
    }

    if (end != NULL) {
        *end = (char *)((digits > 0) ? cursor : text);
    }
    if (overflow) {
        errno = ERANGE;
        return negative ? LONG_MIN : LONG_MAX;
    }
    if (negative) {
        if (value == (unsigned long)LONG_MAX + 1UL) {
            return LONG_MIN;
        }
        return -(long)value;
    }
    return (long)value;
}

unsigned long strtoul(const char *text, char **end, int base)
{
    const char *cursor = text;
    int negative = 0;
    unsigned long value = 0;
    int digits = 0;
    int overflow = 0;

    if (base != 0 && (base < 2 || base > 36)) {
        if (end != NULL) {
            *end = (char *)text;
        }
        errno = EINVAL;
        return 0;
    }

    while (isspace((uint8_t)*cursor)) {
        cursor++;
    }
    if (*cursor == '+' || *cursor == '-') {
        negative = (*cursor == '-');
        cursor++;
    }
    if (base == 0) {
        if (cursor[0] == '0' && (cursor[1] == 'x' || cursor[1] == 'X') &&
            isxdigit((uint8_t)cursor[2])) {
            base = 16;
            cursor += 2;
        } else if (cursor[0] == '0') {
            base = 8;
        } else {
            base = 10;
        }
    } else if (base == 16 && cursor[0] == '0' &&
               (cursor[1] == 'x' || cursor[1] == 'X') &&
               isxdigit((uint8_t)cursor[2])) {
        cursor += 2;
    }
    for (;;) {
        int digit = digit_value((uint8_t)*cursor);
        if (digit < 0 || digit >= base) {
            break;
        }
        if (!overflow) {
            if (value > (ULONG_MAX - (unsigned long)digit) / (unsigned long)base) {
                overflow = 1;
            } else {
                value = value * (unsigned long)base + (unsigned long)digit;
            }
        }
        cursor++;
        digits++;
    }

    if (end != NULL) {
        *end = (char *)((digits > 0) ? cursor : text);
    }
    if (overflow) {
        errno = ERANGE;
        return ULONG_MAX;
    }
    return negative ? (0UL - value) : value;
}

/* 目标上 long == int == 32 位，strtol 已经按 LONG_MAX/LONG_MIN 钳位；
 * 但在 64 位主机（long 64 位）上 32 位的 int 可能截断，所以 atoi 再显式
 * 钳一次并置 ERANGE。atol 返回 long，直接继承 strtol 的语义。 */
int atoi(const char *text)
{
    long value = strtol(text, NULL, 10);

    if (value > INT_MAX) {
        errno = ERANGE;
        return INT_MAX;
    }
    if (value < INT_MIN) {
        errno = ERANGE;
        return INT_MIN;
    }
    return (int)value;
}

long atol(const char *text)
{
    return strtol(text, NULL, 10);
}

static void swap_elements(uint8_t *a, uint8_t *b, size_t size)
{
    for (size_t i = 0; i < size; i++) {
        uint8_t tmp = a[i];
        a[i] = b[i];
        b[i] = tmp;
    }
}

/* 小数组用插入排序：没有递归、没有枢轴选择，反而更快更稳 */
static void insertion_sort(uint8_t *base, size_t count, size_t size,
                           int (*compare)(const void *, const void *))
{
    for (size_t i = 1; i < count; i++) {
        for (size_t j = i; j > 0; j--) {
            uint8_t *current = base + j * size;
            uint8_t *previous = base + (j - 1) * size;
            if (compare(previous, current) <= 0) {
                break;
            }
            swap_elements(previous, current, size);
        }
    }
}

/* Lomuto 分区（枢轴固定取最后一个元素），小的那一半递归、大的那一半循环，
 * 这样栈深是 O(log n)。已经完全有序的输入会退化成 O(n^2)——玩具程序够用。 */
static void quick_sort(uint8_t *base, size_t count, size_t size,
                       int (*compare)(const void *, const void *))
{
    while (count > 1) {
        if (count < 8) {
            insertion_sort(base, count, size, compare);
            return;
        }

        uint8_t *pivot = base + (count - 1) * size;
        size_t store = 0;
        for (size_t i = 0; i + 1 < count; i++) {
            if (compare(base + i * size, pivot) < 0) {
                if (store != i) {
                    swap_elements(base + store * size, base + i * size, size);
                }
                store++;
            }
        }
        swap_elements(base + store * size, base + (count - 1) * size, size);

        size_t left = store;
        size_t right = count - store - 1;
        if (left < right) {
            quick_sort(base, left, size, compare);
            base += (store + 1) * size;
            count = right;
        } else {
            quick_sort(base + (store + 1) * size, right, size, compare);
            count = left;
        }
    }
}

void qsort(void *base, size_t count, size_t size, int (*compare)(const void *, const void *))
{
    if (base == NULL || compare == NULL || size == 0 || count < 2) {
        return;
    }
    quick_sort((uint8_t *)base, count, size, compare);
}

void *bsearch(const void *key, const void *base, size_t count, size_t size,
              int (*compare)(const void *, const void *))
{
    const uint8_t *low = (const uint8_t *)base;

    while (count > 0) {
        size_t middle = count / 2;
        const uint8_t *element = low + middle * size;
        int order = compare(key, element);

        if (order == 0) {
            return (void *)element;
        }
        if (order > 0) {
            low = element + size;
            count -= middle + 1;
        } else {
            count = middle;
        }
    }
    return NULL;
}

/* 随机数：线性同余（glibc 的经典参数），状态在 .data（初值非零），进程私有。
 * 返回 0..RAND_MAX（这里 RAND_MAX 取 32767，15 位），足够玩具程序用。 */
static unsigned int random_state = 1;

void srand(unsigned int seed)
{
    random_state = seed;
}

int rand(void)
{
    random_state = random_state * 1103515245u + 12345u;
    return (int)((random_state >> 16) & 0x7FFFu);
}
