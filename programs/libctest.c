/* libctest.c — 展示并自检补齐后的用户 libc：字符串/ctype/stdlib/stdio/time/math/signal
 *
 * 程序自己累计失败数，最后打印 "libc failures: N"，smoke 只匹配这一行和退出码，
 * 避免输出超过一屏被滚掉后无法断言。
 */
#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int failures;

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            printf("FAIL line %d: %s\n", __LINE__, #condition);                \
            failures++;                                                        \
        }                                                                      \
    } while (0)

static void on_exit(void)
{
    printf("atexit ran\n");
}

static void on_signal(int number)
{
    printf("signal handler: %d\n", number);
}

static void jump_away(jmp_buf env)
{
    longjmp(env, 3);
}

int main(void)
{
    char buffer[64];
    char line[32];
    char *save;
    char *token;
    fpos_t position;
    FILE *file;
    int *numbers;
    int first_rand;
    int second_rand;
    int tokens;
    time_t fixed = (time_t)946684800;   /* 2000-01-01 00:00:00 UTC */
    time_t now;
    clock_t started;

    /* 标准头与 assert 宏能编译、能求值 */
    assert(1 + 1 == 2);

    /* setjmp/longjmp */
    {
        jmp_buf env;
        int jumped = setjmp(env);
        if (jumped == 0) {
            longjmp(env, 9);
        }
        CHECK(jumped == 9);
        jumped = setjmp(env);
        if (jumped == 0) {
            jump_away(env);
        }
        CHECK(jumped == 3);
        printf("setjmp: ok\n");
    }

    /* 64 位运行时辅助函数（volatile 防止常量折叠；-nostdlib 下靠 runtime64.c） */
    {
        volatile unsigned long long big = 0xFFFFFFFFFFFFFFFFULL;
        volatile unsigned long long den = 1000ULL;
        volatile long long signed_num = -1000000000000LL;
        volatile long long signed_den = 7LL;
        volatile double double_value = 4000000000.0;
        volatile unsigned long long from_double = (unsigned long long)double_value;

        CHECK(big / den == 18446744073709551ULL);
        CHECK(big % den == 615ULL);
        CHECK(signed_num / signed_den == -142857142857LL);
        CHECK(signed_num % signed_den == -1LL);
        CHECK(from_double == 4000000000ULL);
        CHECK((double)big == 18446744073709551616.0);
        printf("runtime64: ok\n");
    }

    /* string / ctype */
    strcpy(buffer, "a,b,,c");
    token = strtok_r(buffer, ",", &save);
    tokens = token != 0 && strcmp(token, "a") == 0;
    while ((token = strtok_r(0, ",", &save)) != 0) {
        tokens++;
    }
    CHECK(tokens == 3);
    memcpy(buffer, "abcdef", 7);
    memmove(buffer + 1, buffer, 4);
    buffer[5] = '\0';
    CHECK(strcmp(buffer, "aabcd") == 0);
    CHECK((char *)memchr("hello", 'l', 5) - (char *)"hello" == 2);
    CHECK(strcmp(strpbrk("hello", "xyzl"), "llo") == 0);
    CHECK(strspn("123abc", "0123456789") == 3);
    CHECK(strcspn("abc123", "0123456789") == 3);
    CHECK(iscntrl('\n') != 0 && isgraph('!') != 0 && isblank(' ') != 0);
    CHECK(isascii(0x80) == 0 && toascii(0xFF) == 0x7F);
    printf("string: ok\n");

    /* stdlib */
    srand(1);
    first_rand = rand();
    srand(1);
    second_rand = rand();
    CHECK(first_rand == second_rand);
    CHECK(getenv("PATH") == 0);
    CHECK(system("x") < 0);

    /* malloc */
    numbers = (int *)calloc(4, sizeof(int));
    CHECK(numbers != 0 && numbers[0] == 0);
    numbers[0] = 7;
    numbers = (int *)realloc(numbers, 8 * sizeof(int));
    numbers[7] = 9;
    CHECK(numbers[0] == 7 && numbers[7] == 9 && numbers[1] == 0);
    printf("stdlib: ok\n");

    /* stdio */
    errno = 0;
    file = fopen("missing.txt", "r");
    CHECK(file == 0 && errno == ENOENT);
    file = fopen("scratch.txt", "w+");
    CHECK(file != 0);
    if (file != 0) {
        fprintf(file, "hello\nworld\n");
        CHECK(fseek(file, 0, SEEK_SET) == 0);
        CHECK(fgets(line, (int)sizeof(line), file) != 0);
        CHECK(strcmp(line, "hello\n") == 0);
        CHECK(ftell(file) == 6);
        fgetpos(file, &position);
        CHECK(ungetc('X', file) == 'X');
        CHECK(fgetc(file) == 'X');
        CHECK(ftell(file) == 6);
        CHECK(fsetpos(file, &position) == 0);
        CHECK(fgetc(file) == 'w');
        fseek(file, 0, SEEK_END);
        fputs("tail\n", file);
        CHECK(ftell(file) == 17);
        rewind(file);
        CHECK(ftell(file) == 0);
        CHECK(fread(line, 1, 5, file) == 5 && strncmp(line, "hello", 5) == 0);
        CHECK(fclose(file) == 0);
        CHECK(rename("scratch.txt", "scratch2.txt") == 0);
        errno = 0;
        file = fopen("scratch2.txt", "r");
        CHECK(file != 0);
        if (file != 0) {
            fclose(file);
        }
        CHECK(remove("scratch2.txt") == 0);
        errno = 0;
        CHECK(fopen("scratch2.txt", "r") == 0 && errno == ENOENT);
        errno = ENOENT;
        perror("gone");
        file = tmpfile();
        CHECK(file != 0);
        if (file != 0) {
            fputs("tmp", file);
            rewind(file);
            CHECK(fgets(line, (int)sizeof(line), file) != 0);
            fclose(file);
            CHECK(remove("TMP0001.TMP") == 0);
            printf("tmpfile: %s\n", line);
        }
    }

    /* time */
    CHECK(strcmp(asctime(gmtime(&fixed)), "Sat Jan  1 00:00:00 2000\n") == 0);
    CHECK(mktime(gmtime(&fixed)) == fixed);
    CHECK(strftime(buffer, sizeof(buffer), "%Y-%m-%d", gmtime(&fixed)) == 10);
    CHECK(strcmp(buffer, "2000-01-01") == 0);
    started = clock();
    now = time(0);
    CHECK(now > 0 && clock() >= started);
    printf("time and gmtime: ok\n");

    /* math */
    CHECK((int)(sqrt(16.0) + 0.5) == 4);
    CHECK((int)(pow(2.0, 10.0) + 0.5) == 1024);
    CHECK(sin(M_PI / 2.0) > 0.999999 && sin(M_PI / 2.0) < 1.000001);
    CHECK((int)(log10(100.0) + 0.5) == 2);
    CHECK((int)floor(-2.5) == -3 && (int)ceil(-2.5) == -2);
    CHECK((int)fmod(7.0, 4.0) == 3);
    printf("math: ok\n");

    /* signal */
    CHECK(signal(SIGINT, on_signal) == SIG_DFL);
    CHECK(raise(SIGINT) == 0);
    CHECK(signal(SIGTERM, SIG_IGN) == SIG_DFL);
    CHECK(raise(SIGTERM) == 0);
    CHECK(raise(-1) != 0);

    atexit(on_exit);
    printf("libc failures: %d\n", failures);
    return 42;
}
