/* sort.c — 把命令行里的数字排序（libc 的 atoi + qsort 的端到端例子）
 *
 * 用法：run sort.exe 5 3 9 1 -2
 *
 * 这个程序本身没什么用，它的价值是"证明用户侧的标准库真的能用"：
 * atoi 解析 argv、qsort 排序、printf 输出，全在 ring 3 里跑。
 */
#include "userlib.h"
#include "syscall.h"

#define SORT_MAX 12

static int compare_ints(const void *a, const void *b)
{
    int left = *(const int *)a;
    int right = *(const int *)b;

    return (left > right) - (left < right);
}

int main(int argc, char **argv)
{
    int values[SORT_MAX];
    int count = 0;

    if (argc < 2) {
        printf("usage: sort <number> [number...]\n");
        return 1;
    }

    for (int i = 1; i < argc && count < SORT_MAX; i++) {
        values[count++] = atoi(argv[i]);
    }

    qsort(values, (size_t)count, sizeof(int), compare_ints);

    for (int i = 0; i < count; i++) {
        printf("%d", values[i]);
        if (i + 1 < count) {
            printf(" ");
        }
    }
    printf("\n");
    return 0;
}
