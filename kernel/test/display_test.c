/* display_test.c — 显示层自检（在**真实后端**上跑）
 *
 * 为什么要自检：滚屏从"重画 2000 个单元"改成"搬字符区"之后，错的不是编译，
 * 而是"搬了一行却忘了搬镜像"这种沉默偏差——回归脚本读的是镜像，人看的是屏幕，
 * 两边一旦不同步，测试就再也读不到真实的屏幕内容。
 *
 * 做法：趁启动打印之前把镜像存起来 → 画已知图案 → 滚一行 → 清屏 → 恢复原样。
 * 全程只走 display_* 公开接口，文本后端和像素后端跑的是同一份断言。
 */
#include "display.h"

/* 2 x 4 KiB 的 .bss：镜像 + 图案，别放栈上（内核栈只有 44 KiB） */
static uint16_t saved[DISPLAY_CELLS];
static uint16_t pattern[DISPLAY_CELLS];

#define TEST_ATTR 0x07u   /* 黑底浅灰：和启动横幅一致 */

static int row_matches(const uint16_t *want, uint32_t row)
{
    for (uint32_t col = 0; col < DISPLAY_COLS; col++) {
        uint32_t at = row * DISPLAY_COLS + col;
        if (DISPLAY_MIRROR[at] != want[at]) {
            return 0;
        }
    }
    return 1;
}

static int rows_blank(uint16_t blank, uint32_t from, uint32_t to)
{
    for (uint32_t at = from * DISPLAY_COLS; at < to * DISPLAY_COLS; at++) {
        if (DISPLAY_MIRROR[at] != blank) {
            return 0;
        }
    }
    return 1;
}

int display_selftest(int *checks)
{
    const uint16_t blank = (uint16_t)((uint16_t)' ' | ((uint16_t)TEST_ATTR << 8));
    int total = 0;
    int failures = 0;

    for (uint32_t i = 0; i < DISPLAY_CELLS; i++) {
        saved[i] = DISPLAY_MIRROR[i];
    }

    /* 图案：每一行一个字母、一个属性，行与行之间一定不同 */
    for (uint32_t row = 0; row < DISPLAY_ROWS; row++) {
        uint16_t cell = (uint16_t)((uint16_t)('A' + (row % 26u)) |
                                   ((uint16_t)((row & 0x0Fu) << 8)));
        for (uint32_t col = 0; col < DISPLAY_COLS; col++) {
            pattern[row * DISPLAY_COLS + col] = cell;
        }
    }

    display_blit(pattern);
    for (uint32_t row = 0; row < DISPLAY_ROWS; row++) {
        total++;
        failures += row_matches(pattern, row) ? 0 : 1;
    }

    /* 滚一行：第 r 行应该变成原来的第 r+1 行，最后一行清空 */
    display_scroll_up(1, blank);
    for (uint32_t row = 0; row + 1 < DISPLAY_ROWS; row++) {
        int same = 1;

        for (uint32_t col = 0; col < DISPLAY_COLS; col++) {
            if (DISPLAY_MIRROR[row * DISPLAY_COLS + col] != pattern[(row + 1) * DISPLAY_COLS + col]) {
                same = 0;
                break;
            }
        }
        total++;
        failures += same ? 0 : 1;
    }
    total++;
    failures += rows_blank(blank, DISPLAY_ROWS - 1, DISPLAY_ROWS) ? 0 : 1;

    /* 整屏滚出去 = 清屏 */
    display_scroll_up(DISPLAY_ROWS, blank);
    total++;
    failures += rows_blank(blank, 0, DISPLAY_ROWS) ? 0 : 1;

    /* 恢复原来的屏幕内容，启动横幅不能因为自检丢字 */
    display_blit(saved);
    total++;
    failures += row_matches(saved, 0) ? 0 : 1;

    if (checks != 0) {
        *checks = total;
    }
    return failures;
}
