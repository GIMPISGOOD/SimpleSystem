/* console.h — VGA 文本控制台 */
#ifndef KERNEL_CONSOLE_H
#define KERNEL_CONSOLE_H

#include "types.h"

/* VGA 文本模式常用颜色，可直接与 0x00~0x0F 的数值互换使用 */
#define VGA_BLACK        0
#define VGA_BLUE         1
#define VGA_GREEN        2
#define VGA_CYAN         3
#define VGA_RED          4
#define VGA_MAGENTA      5
#define VGA_BROWN        6
#define VGA_LIGHT_GREY   7
#define VGA_DARK_GREY    8
#define VGA_LIGHT_BLUE   9
#define VGA_LIGHT_GREEN  10
#define VGA_LIGHT_CYAN   11
#define VGA_LIGHT_RED    12
#define VGA_LIGHT_MAGENTA 13
#define VGA_YELLOW       14
#define VGA_WHITE        15

void console_init(void);
void console_clear(void);

/* 换了显示后端之后整屏重画（像素模式切过去时屏幕是空的） */
void console_redraw(void);
void console_set_color(uint8_t fg, uint8_t bg);
void console_putc(char c);
void console_write(const char *text);

/* 输出后再补空格到 width 列（至少补一个，避免两列粘在一起） */
void console_write_padded(const char *text, int width);

/* 滚屏回看：lines > 0 往回翻，< 0 往前翻（最远到历史开头）。
 * 回看期间**新的输出不会把你拉回来**——它照常进历史，只在状态条上记一笔
 * "又有 N 行新的"。按任意非滚屏键（或 End）才回到实时视图。 */
void console_scroll_view(int lines);

/* 直接跳到历史最开头 / 回到实时视图 */
void console_scroll_to_top(void);
void console_scroll_to_bottom(void);

/* 回到实时视图（键盘驱动在"用户敲了别的键"时调用） */
void console_view_reset(void);

/* 支持 %c %s %d %u %x %p %% 以及 %0Nx / %Nd 形式的宽度填充 */
void kprintf(const char *fmt, ...);

#endif /* KERNEL_CONSOLE_H */
