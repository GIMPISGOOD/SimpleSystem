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

#endif /* KERNEL_KEYBOARD_H */
