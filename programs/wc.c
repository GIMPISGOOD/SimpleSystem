/* wc.c — 数行/词/字节（fread/ftell 与 stdin 管道的端到端例子）
 *
 * 用法：run wc.exe [file]；不给文件时从 stdin（管道）读，与 grep.exe 一致。
 * 输出：wc: <path> <lines> lines, <words> words, <bytes> bytes
 */
#include "userlib.h"
#include "syscall.h"

static void count_block(const uint8_t *block, size_t got,
                        uint32_t *lines, uint32_t *words, uint32_t *bytes,
                        int *in_word)
{
    for (size_t i = 0; i < got; i++) {
        uint8_t ch = block[i];

        (*bytes)++;
        if (ch == '\n') {
            (*lines)++;
        }
        if (ch == ' ' || ch == '\n' || ch == '\t' || ch == '\r') {
            *in_word = 0;
        } else if (!*in_word) {
            *in_word = 1;
            (*words)++;
        }
    }
}

int main(int argc, char **argv)
{
    uint8_t block[256];
    uint32_t lines = 0;
    uint32_t words = 0;
    uint32_t bytes = 0;
    int in_word = 0;
    int use_stdin = (argc < 2);
    FILE *file = 0;

    if (!use_stdin) {
        file = fopen(argv[1], "r");
        if (file == 0) {
            printf("wc: %s: %s\n", argv[1], strerror(errno));
            return 1;
        }
    }

    for (;;) {
        size_t got;

        if (use_stdin) {
            int count = sys_read_in(block, sizeof(block));
            /* SYS_READ_IN 的 -1 是管道 EOF，不是错误（与 grep.c 相同）。 */
            if (count == -1) {
                break;
            }
            if (count < 0) {
                printf("wc: read: %s\n", strerror(count));
                return 1;
            }
            got = (size_t)count;
        } else {
            got = fread(block, 1, sizeof(block), file);
        }

        if (got == 0) {
            break;
        }
        count_block(block, got, &lines, &words, &bytes, &in_word);
    }

    if (!use_stdin) {
        if (ferror(file)) {
            printf("wc: read failed\n");
            fclose(file);
            return 1;
        }
        fclose(file);
    }

    printf("wc: %s %u lines, %u words, %u bytes\n",
           use_stdin ? "<stdin>" : argv[1], lines, words, bytes);
    return 0;
}
