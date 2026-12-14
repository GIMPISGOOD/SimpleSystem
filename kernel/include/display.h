/* display.h — 显示后端（文本 VGA / 像素 framebuffer）
 *
 * 控制台只认"80x25 的字符单元"（u16，低字节字符、高字节属性），后端负责把它
 * 画到屏幕上。两套实现：
 *
 *   text        直接写 0xB8000，光标走 CRTC 寄存器（0-9 阶段一直是这个）
 *   framebuffer dispi 1024x768x32，把 8x16 字形放大到 640x400 居中画
 *
 * **两种后端都同步维护字符网格镜像**（DISPLAY_MIRROR / g_display_mirror）。不是
 * 为了显示，而是为了让 tools/smoke_test.ps1 继续用同一份 `pmemsave` 读屏——回归
 * 脚本不该为了换显示后端重写一遍。图形模式下 0xB8000 不是普通内存，所以镜像
 * 是内核自己的 .bss 符号（见下方说明），测试脚本从 build/layout.json 取地址。
 *
 * 初始化分两步，因为像素后端要等分页就绪才能映射 framebuffer：
 *   console_init()      -> display_init()          只装文本后端
 *   paging_init() 之后  -> display_try_framebuffer() 有 dispi 就切过去
 */
#ifndef KERNEL_DISPLAY_H
#define KERNEL_DISPLAY_H

#include "types.h"

#define DISPLAY_TEXT        0
#define DISPLAY_FRAMEBUFFER 1

#define DISPLAY_COLS  80
#define DISPLAY_ROWS  25
#define DISPLAY_CELLS (DISPLAY_COLS * DISPLAY_ROWS)

/* 文本模式下的显存基址 */
#define DISPLAY_VGA_MEMORY 0x000B8000u

/* 字符网格镜像：**两种后端都写**，内容是屏幕上那 2000 个单元。
 *
 * 为什么不直接用 0xB8000 当镜像：VBE 图形模式下 QEMU 不再把 0xB8000 当普通内存
 * （`pmemsave 0xb8000` 读回来全是 0），回归脚本会一条都读不到。镜像现在是普通的
 * .bss 全局符号 g_display_mirror（定义在 display.c），不再占用固定地址区间——
 * 以前 0x80000/0x83000 的“固定保留区”会被内核 .bss 长进来，滚屏写镜像时把
 * tick_count 写成屏幕单元，tick 命令永远等不到时间（scroll_live 卡在 tick 40/200）。
 * tools/smoke_test.ps1 从 build/layout.json 读符号地址；check_layout.py 校验符号
 * 大小与 DISPLAY_MIRROR_BYTES 一致、落在 .bss 内且末端不越过 guard 页。 */
extern volatile uint16_t g_display_mirror[DISPLAY_CELLS];
#define DISPLAY_MIRROR_BYTES 0x00000FA0u   /* 80x25x2 = 4000 字节 */
#define DISPLAY_MIRROR      (g_display_mirror)

/* 像素模式的分辨率与字形格 */
#define DISPLAY_FB_WIDTH   1024u
#define DISPLAY_FB_HEIGHT  768u
#define DISPLAY_CELL_WIDTH 8u
#define DISPLAY_CELL_HEIGHT 16u

/* 光标闪烁的节拍数：PIT 是 100 Hz，50 拍 = 500 ms 一次翻转 */
#define DISPLAY_BLINK_TICKS 50u

/* 先装文本后端。此时分页还没开，不能碰 framebuffer。 */
void display_init(void);

/* 分页就绪之后再试：有 dispi、能设模式、能映射 LFB 就切到像素后端。
 * 返回切换后的后端（DISPLAY_TEXT 表示没切）。切换成功时屏幕已清空，
 * 调用方要重画（console_redraw）。 */
int display_try_framebuffer(void);

int display_kind(void);
const char *display_name(void);

/* 后端画一屏：cells 是 2000 个 u16 */
void display_blit(const uint16_t *cells);

/* 画一行（回看时的状态条用），cells 是 80 个 u16 */
void display_blit_line(uint32_t row, const uint16_t *cells);

/* 画一个单元（index = row * 80 + col） */
void display_put_cell(uint32_t index, uint16_t cell);

/* 清屏成同一个单元 */
void display_clear(uint16_t cell);

/* 整屏上移 rows 行（滚屏），最后 rows 行填成 fill_cell。
 * 只搬字符区、不重画字形：这是像素模式滚屏不卡的关键。 */
void display_scroll_up(uint32_t rows, uint16_t fill_cell);

/* 100 Hz 节拍里调用：像素后端的块状光标每 DISPLAY_BLINK_TICKS 拍翻转一次 */
void display_tick(void);

/* 显示层自检：在真实后端上画图案、滚屏、比对镜像，最后把屏幕恢复原样。
 * 返回失败条数，*checks 回填总共查了几条。 */
int display_selftest(int *checks);

/* 光标：文本后端走 CRTC 硬件光标；像素后端画一个反色的字符单元，
 * 由 display_tick() 负责闪烁。visible = 0 时藏起来（回看状态条）。 */
void display_set_cursor(int row, int col, int visible);

#endif /* KERNEL_DISPLAY_H */
