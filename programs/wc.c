/* wc.c — 数行/词/字节（fread + ftell 的端到端例子）
 *
 * 用法：run wc.exe <file>
 * 输出：wc: <path> <lines> lines, <words> words, <bytes> bytes
 */
#include "userlib.h"

int main(int argc, char **argv)
{
    uint8_t block[256];
    uint32_t lines = 0;
    uint32_t words = 0;
    uint32_t bytes = 0;
    int in_word = 0;

    if (argc < 2) {
        printf("usage: wc <file>\n");
        return 1;
    }

    FILE *file = fopen(argv[1], "r");
    if (file == 0) {
        printf("wc: %s: %s\n", argv[1], strerror(errno));
        return 1;
    }

    for (;;) {
        size_t got = fread(block, 1, sizeof(block), file);

        if (got == 0) {
            break;
        }
        for (size_t i = 0; i < got; i++) {
            uint8_t ch = block[i];

            bytes++;
            if (ch == '\n') {
                lines++;
            }
            if (ch == ' ' || ch == '\n' || ch == '\t' || ch == '\r') {
                in_word = 0;
            } else if (!in_word) {
                in_word = 1;
                words++;
            }
        }
    }

    if (ferror(file)) {
        printf("wc: read failed\n");
        fclose(file);
        return 1;
    }
    fclose(file);

    printf("wc: %s %u lines, %u words, %u bytes\n", argv[1], lines, words, bytes);
    return 0;
}
