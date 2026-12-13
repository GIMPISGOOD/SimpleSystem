/* font.h — VGA 文本模式的 8x16 字形与上传
 *
 * VGA 文本模式从"字符发生器 plane 2"取字形：每个字符 16 字节，256 个字符
 * 共 4 KiB，正常情况下是显卡 ROM 里那套 80 年代的字体。改它不需要动控制台
 * 代码——只要把那 4 KiB 换掉，屏幕上的所有文字（包括已经画好的）立刻按新
 * 字形扫描输出。
 *
 * 这里只替换 0x20..0x7E 这 95 个可打印 ASCII 的字形，0x80..0xFF 的 CP437
 * 制表符/块字符保留 ROM 原样：内核目前只用 ASCII，但留着它们不花任何代价，
 * 以后想画框线也不用再上传一次。
 *
 * 上传过程是"备份 -> 改寄存器 -> 写 -> 还原寄存器"，失败或调用 font_select(0)
 * 都能退回 ROM 字形，因此这一步永远是可回退的。
 */
#ifndef KERNEL_FONT_H
#define KERNEL_FONT_H

#include "types.h"

#define FONT_GLYPH_BYTES   16u                    /* 每个字形 16 字节 = 8x16 */
#define FONT_ASCII_FIRST   0x20u
#define FONT_ASCII_LAST    0x7Eu
#define FONT_ASCII_COUNT   (FONT_ASCII_LAST - FONT_ASCII_FIRST + 1u)   /* 95 */
#define FONT_ASCII_BYTES   (FONT_ASCII_COUNT * FONT_GLYPH_BYTES)       /* 1520 */

/* 由 tools/mkfont.py 生成（kernel/drivers/font_8x16.c） */
extern const uint8_t font_8x16_ascii[FONT_ASCII_BYTES];
extern const char    font_8x16_source[];

/* 启动时备份 ROM 字形并上传自定义字形。必须在 console_init() 之后、
 * 打印任何想要"新字体"的文字之前调用。返回 0 = 已切换到自定义字形。 */
int font_init(void);

/* 在自定义字形与 ROM 字形之间切换；返回切换后是否为自定义字形 */
int font_select(int use_custom);

int font_is_custom(void);

/* 自定义字形的来源描述，例如 "CascadiaMono 14px" */
const char *font_source(void);

#endif /* KERNEL_FONT_H */
