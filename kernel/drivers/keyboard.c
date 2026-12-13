/* keyboard.c — PS/2 键盘驱动（扫描码集 1，IRQ1） */
#include "keyboard.h"
#include "console.h"
#include "idt.h"
#include "pic.h"
#include "io.h"
#include "proc.h"
#include "types.h"

#define KEYBOARD_DATA_PORT   0x60
#define KEYBOARD_QUEUE_SIZE  256

#define SCANCODE_ESCAPE      0x01
#define SCANCODE_LEFT_SHIFT  0x2A
#define SCANCODE_RIGHT_SHIFT 0x36
#define SCANCODE_EXTENDED    0xE0

static volatile uint8_t  queue[KEYBOARD_QUEUE_SIZE];
static volatile uint16_t queue_head;
static volatile uint16_t queue_tail;

static int shift_pressed;
static int extended_pending;

/* 扫描码集 1 -> ASCII（未按 Shift） */
static const char keymap_normal[128] = {
    [0x02] = '1', [0x03] = '2', [0x04] = '3', [0x05] = '4', [0x06] = '5',
    [0x07] = '6', [0x08] = '7', [0x09] = '8', [0x0A] = '9', [0x0B] = '0',
    [0x0C] = '-', [0x0D] = '=',
    [0x0E] = '\b', [0x0F] = '\t',
    [0x10] = 'q', [0x11] = 'w', [0x12] = 'e', [0x13] = 'r', [0x14] = 't',
    [0x15] = 'y', [0x16] = 'u', [0x17] = 'i', [0x18] = 'o', [0x19] = 'p',
    [0x1A] = '[', [0x1B] = ']', [0x1C] = '\n',
    [0x1E] = 'a', [0x1F] = 's', [0x20] = 'd', [0x21] = 'f', [0x22] = 'g',
    [0x23] = 'h', [0x24] = 'j', [0x25] = 'k', [0x26] = 'l',
    [0x27] = ';', [0x28] = '\'', [0x29] = '`', [0x2B] = '\\',
    [0x2C] = 'z', [0x2D] = 'x', [0x2E] = 'c', [0x2F] = 'v', [0x30] = 'b',
    [0x31] = 'n', [0x32] = 'm', [0x33] = ',', [0x34] = '.', [0x35] = '/',
    [0x39] = ' ',
};

/* 扫描码集 1 -> ASCII（按住 Shift） */
static const char keymap_shift[128] = {
    [0x02] = '!', [0x03] = '@', [0x04] = '#', [0x05] = '$', [0x06] = '%',
    [0x07] = '^', [0x08] = '&', [0x09] = '*', [0x0A] = '(', [0x0B] = ')',
    [0x0C] = '_', [0x0D] = '+',
    [0x0E] = '\b', [0x0F] = '\t',
    [0x10] = 'Q', [0x11] = 'W', [0x12] = 'E', [0x13] = 'R', [0x14] = 'T',
    [0x15] = 'Y', [0x16] = 'U', [0x17] = 'I', [0x18] = 'O', [0x19] = 'P',
    [0x1A] = '{', [0x1B] = '}', [0x1C] = '\n',
    [0x1E] = 'A', [0x1F] = 'S', [0x20] = 'D', [0x21] = 'F', [0x22] = 'G',
    [0x23] = 'H', [0x24] = 'J', [0x25] = 'K', [0x26] = 'L',
    [0x27] = ':', [0x28] = '"', [0x29] = '~', [0x2B] = '|',
    [0x2C] = 'Z', [0x2D] = 'X', [0x2E] = 'C', [0x2F] = 'V', [0x30] = 'B',
    [0x31] = 'N', [0x32] = 'M', [0x33] = '<', [0x34] = '>', [0x35] = '?',
    [0x39] = ' ',
};

static void queue_push(uint8_t ch)
{
    uint16_t next = (uint16_t)((queue_head + 1) % KEYBOARD_QUEUE_SIZE);
    if (next == queue_tail) {
        return;                        /* 队列满，丢弃新字符 */
    }
    queue[queue_head] = ch;
    queue_head = next;
}

/* 把一个字符塞回队列头。
 *
 * 用途：分页提示期间用户可能已经在敲下一条命令了，那些字符不能丢——分页结束前
 * 把它退回队列，下一条 read_line 会照常读到。只退一个字符就够：其余字符本来
 * 还排在队列里，顺序不会乱。 */
/* 非阻塞取一个字符：没有就返回 -1。用户进程读键盘时用它 + proc_yield() 轮询。 */
int keyboard_poll(void)
{
    if (queue_head == queue_tail) {
        return -1;
    }
    uint8_t value = queue[queue_tail];
    queue_tail = (uint16_t)((queue_tail + 1) % KEYBOARD_QUEUE_SIZE);
    return value;
}

void keyboard_ungetc(char ch)
{
    uint16_t slot = (uint16_t)((queue_tail + KEYBOARD_QUEUE_SIZE - 1) % KEYBOARD_QUEUE_SIZE);

    if (slot == queue_head) {
        return;                            /* 队列满了才退不进去 */
    }
    queue[slot] = (uint8_t)ch;
    queue_tail = slot;
}

static int keyboard_irq(registers_t *regs)
{
    UNUSED(regs);

    uint8_t scancode = inb(KEYBOARD_DATA_PORT);   /* 读 0x60 同时确认中断 */

    if (scancode == SCANCODE_EXTENDED) {
        extended_pending = 1;
        return 0;
    }
    if (extended_pending) {
        extended_pending = 0;

        /* 方向键：不带 Shift 时交给 shell 做命令历史；带 Shift 时是"滚动一行"。
         * PageUp/PageDown/Home/End 属于"显示"，直接在驱动这里处理，不进字符流。 */
        switch (scancode) {
        case 0x48:
            if (shift_pressed) {
                console_scroll_view(1);
            } else {
                queue_push(KEY_UP);
            }
            return 0;
        case 0x50:
            if (shift_pressed) {
                console_scroll_view(-1);
            } else {
                queue_push(KEY_DOWN);
            }
            return 0;
        case 0x49: console_scroll_view(23);    return 0;
        case 0x51: console_scroll_view(-23);   return 0;
        case 0x47: console_scroll_to_top();    return 0;   /* Home：跳到最上面 */
        case 0x4F: console_scroll_to_bottom(); return 0;   /* End：回到实时视图 */
        default:   return 0;               /* 其它扩展键（Delete/Insert…）暂不处理 */
        }
    }

    if (scancode == SCANCODE_LEFT_SHIFT || scancode == SCANCODE_RIGHT_SHIFT) {
        shift_pressed = 1;
        return 0;
    }
    if (scancode == (SCANCODE_LEFT_SHIFT | 0x80) || scancode == (SCANCODE_RIGHT_SHIFT | 0x80)) {
        shift_pressed = 0;
        return 0;
    }
    if (scancode & 0x80) {
        return 0;                        /* 其他键的释放码 */
    }
    if (scancode == SCANCODE_ESCAPE) {
        return 0;
    }

    char ch = shift_pressed ? keymap_shift[scancode] : keymap_normal[scancode];
    if (ch != '\0') {
        /* 敲任何字符都意味着"我要回到实时视图"：否则回显会写在看不见的那一屏上 */
        console_view_reset();
        queue_push((uint8_t)ch);
    }

    return 0;
}

void keyboard_init(void)
{
    queue_head = 0;
    queue_tail = 0;
    shift_pressed = 0;
    extended_pending = 0;

    interrupt_register((uint8_t)(PIC_IRQ_BASE + 1), keyboard_irq);
    pic_irq_unmask(1);
}

int keyboard_trygetc(void)
{
    if (queue_head == queue_tail) {
        return -1;
    }
    uint8_t ch = queue[queue_tail];
    queue_tail = (uint16_t)((queue_tail + 1) % KEYBOARD_QUEUE_SIZE);
    return (int)ch;
}

char keyboard_getc(void)
{
    for (;;) {
        int ch = keyboard_trygetc();
        if (ch >= 0) {
            return (char)ch;
        }
        /* 这是整个系统唯一的"空闲点"：有可运行的用户进程就把 CPU 借给它
         * （见 proc_idle）。没有进程可跑时下面的 hlt 仍然让它睡到下一个中断。 */
        proc_idle();
        cpu_hlt();                     /* 无事可做就让 CPU 睡到下一个中断 */
    }
}
