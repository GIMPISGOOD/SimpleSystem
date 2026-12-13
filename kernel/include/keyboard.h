/* keyboard.h — PS/2 键盘（IRQ1）
 *
 * 中断处理里只做"取扫描码 -> 转字符 -> 入环形缓冲"，不做任何输出，
 * 避免在中断上下文里操作控制台造成重入。
 */
#ifndef KERNEL_KEYBOARD_H
#define KERNEL_KEYBOARD_H

#include "types.h"

void keyboard_init(void);

/* 非阻塞：有字符则返回该字符，否则返回 -1 */
int  keyboard_trygetc(void);

/* 阻塞：用 hlt 让 CPU 睡眠等待下一个字符（要求中断已开启） */
char keyboard_getc(void);

/* 非阻塞：没有字符返回 -1 */
int keyboard_poll(void);

/* 把一个字符退回输入队列（分页提示期间打进来的"预输入"用这个保住） */
void keyboard_ungetc(char ch);

/* 扩展键（E0 前缀）映射成 0x11..0x14 这几个不可打印的控制码，混在字符流里
 * 交给 shell——这样 shell 的 read_line 可以用同一套"取一个键"的接口处理历史。 */
#define KEY_UP     0x11
#define KEY_DOWN   0x12
#define KEY_LEFT   0x13
#define KEY_RIGHT  0x14

#endif /* KERNEL_KEYBOARD_H */
