/* ask.c — 读一行键盘输入（getchar 的端到端例子）
 *
 * 用法：run ask.exe
 * 先打 "name? "，然后逐字符读键盘（内核回显），回车结束，再打 "hi, <name>"。
 */
#include "userlib.h"

int main(int argc, char **argv)
{
    char name[32];

    (void)argc;
    (void)argv;

    printf("name? ");
    if (gets(name, sizeof(name)) < 0) {
        printf("\nask: no input\n");
        return 1;
    }
    printf("hi, %s\n", name);
    return 0;
}
