/* font.c — 启动时把 8x16 字形表上传到 VGA 的字符发生器（plane 2）
 *
 * 为什么能这么干：文本模式的字形不在 B8000 的显存里，而在"字符发生器"的
 * plane 2——一块 4 KiB 的 RAM，正常映射在 A0000 的图形窗口里。平时 CPU 看到
 * 的 A0000 是图形显存，要碰到字形就得临时把 VGA 切成"只访问 plane 2"的模式，
 * 写完之后再把寄存器全部还原。这套寄存器顺序在 8250/OSDev 的资料里是标准做法：
 *
 *   Sequencer  0x02 = 0x04   映射掩码：只选 plane 2
 *              0x04 = 0x06   内存模式：ext-memory 开，关 chain-2 与 odd/even
 *   Graphics   0x04 = 0x02   读映射选 plane 2（备份 ROM 字形时要读）
 *              0x05 = 0x00   写模式 0，关 odd/even
 *              0x06 = 0x04   A0000 起 64 KiB 窗口，关 odd/even
 *
 * 还原时把这些寄存器写回进入前的值（先在文本模式下读出来存好），所以无论
 * 上传成功与否，文本模式都不会被留在半截的图形状态里。
 *
 * 可回退：ROM 字形在上传前已经备份到 rom_font[]，font_select(0) 直接写回去。
 */
#include "font.h"
#include "io.h"
#include "string.h"
#include "types.h"

#define VGA_SEQ_INDEX    0x3C4
#define VGA_SEQ_DATA     0x3C5
#define VGA_GC_INDEX     0x3CE
#define VGA_GC_DATA      0x3CF
#define VGA_FONT_WINDOW  0xA0000u

/* VGA 的字符发生器按"32 字节一个字符"寻址（地址 = 字符码 * 32 + 行号），
 * 所以 plane 2 是 8 KiB 而不是 4 KiB。8x16 字体只用每个槽的前 16 字节，
 * 后 16 字节是 8x32 字体的下半截。
 *
 * 这一条踩过坑：按 16 字节步长把 4 KiB 直接拷进去，屏幕上每个字符都会变成
 * "它前一个字符的后半截 + 自己的前半截"——文本全花。内部统一用 16 字节紧排
 * 的 4 KiB 表，读写 plane 2 时才展开成 32 字节步长。 */
#define VGA_SLOT_BYTES   32u
#define VGA_FONT_BYTES   (256u * FONT_GLYPH_BYTES)     /* 4 KiB：紧排 */
#define VGA_PLANE_BYTES  (256u * VGA_SLOT_BYTES)       /* 8 KiB：真实布局 */

static uint8_t rom_font[VGA_FONT_BYTES];
static uint8_t custom_font[VGA_FONT_BYTES];
static int     rom_saved;
static int     custom_active;

/* 进入/离开 plane 2 窗口时用到的寄存器：只保存会被改的几个 */
typedef struct {
    uint8_t seq_map_mask;      /* Sequencer 0x02 */
    uint8_t seq_memory_mode;   /* Sequencer 0x04 */
    uint8_t gc_read_map;       /* Graphics  0x04 */
    uint8_t gc_mode;           /* Graphics  0x05 */
    uint8_t gc_misc;           /* Graphics  0x06 */
} vga_state_t;

static uint8_t vga_in(uint16_t index_port, uint16_t data_port, uint8_t index)
{
    outb(index_port, index);
    return inb(data_port);
}

static void vga_out(uint16_t index_port, uint16_t data_port, uint8_t index, uint8_t value)
{
    outb(index_port, index);
    outb(data_port, value);
}

static void vga_save(vga_state_t *state)
{
    state->seq_map_mask    = vga_in(VGA_SEQ_INDEX, VGA_SEQ_DATA, 0x02);
    state->seq_memory_mode = vga_in(VGA_SEQ_INDEX, VGA_SEQ_DATA, 0x04);
    state->gc_read_map     = vga_in(VGA_GC_INDEX, VGA_GC_DATA, 0x04);
    state->gc_mode         = vga_in(VGA_GC_INDEX, VGA_GC_DATA, 0x05);
    state->gc_misc         = vga_in(VGA_GC_INDEX, VGA_GC_DATA, 0x06);
}

static void vga_restore(const vga_state_t *state)
{
    /* 改内存模式前先同步复位 sequencer，避免切换瞬间屏幕上出现雪花 */
    vga_out(VGA_SEQ_INDEX, VGA_SEQ_DATA, 0x00, 0x01);
    vga_out(VGA_SEQ_INDEX, VGA_SEQ_DATA, 0x02, state->seq_map_mask);
    vga_out(VGA_SEQ_INDEX, VGA_SEQ_DATA, 0x04, state->seq_memory_mode);
    vga_out(VGA_SEQ_INDEX, VGA_SEQ_DATA, 0x00, 0x03);
    vga_out(VGA_GC_INDEX, VGA_GC_DATA, 0x04, state->gc_read_map);
    vga_out(VGA_GC_INDEX, VGA_GC_DATA, 0x05, state->gc_mode);
    vga_out(VGA_GC_INDEX, VGA_GC_DATA, 0x06, state->gc_misc);
}

/* 打开"只看 plane 2"的 4 KiB 字形窗口（cpu 侧地址仍是 A0000） */
static void vga_plane2_open(void)
{
    vga_out(VGA_SEQ_INDEX, VGA_SEQ_DATA, 0x00, 0x01);   /* 同步复位 */
    vga_out(VGA_SEQ_INDEX, VGA_SEQ_DATA, 0x02, 0x04);   /* 只选 plane 2 */
    vga_out(VGA_SEQ_INDEX, VGA_SEQ_DATA, 0x04, 0x06);   /* 关 chain-2 / odd-even */
    vga_out(VGA_SEQ_INDEX, VGA_SEQ_DATA, 0x00, 0x03);
    vga_out(VGA_GC_INDEX, VGA_GC_DATA, 0x04, 0x02);     /* 读 plane 2 */
    vga_out(VGA_GC_INDEX, VGA_GC_DATA, 0x05, 0x00);     /* 写模式 0 */
    vga_out(VGA_GC_INDEX, VGA_GC_DATA, 0x06, 0x04);     /* A0000 起 64 KiB */
}

/* 把 plane 2 的 8 KiB 收成 4 KiB 紧排表（只取每个槽的前 16 字节）。调用方负责开关窗口。 */
static void font_block_read(uint8_t *out)
{
    const uint8_t *plane = (const uint8_t *)(uintptr_t)VGA_FONT_WINDOW;

    for (uint32_t glyph = 0; glyph < 256u; glyph++) {
        memcpy(out + glyph * FONT_GLYPH_BYTES, plane + glyph * VGA_SLOT_BYTES,
               FONT_GLYPH_BYTES);
    }
}

/* 把 4 KiB 紧排表展开成 32 字节步长写进 plane 2。调用方负责开关窗口。 */
static void font_block_write(const uint8_t *in)
{
    uint8_t *plane = (uint8_t *)(uintptr_t)VGA_FONT_WINDOW;

    /* 先整块清空：8x16 只读每个槽的前 16 字节，但留着别人的后半截会让
     * "以后想换 8x32 字体"时的状态变得不可预期。 */
    memset(plane, 0, VGA_PLANE_BYTES);
    for (uint32_t glyph = 0; glyph < 256u; glyph++) {
        memcpy(plane + glyph * VGA_SLOT_BYTES, in + glyph * FONT_GLYPH_BYTES,
               FONT_GLYPH_BYTES);
    }
}

/* 把 ROM 的 4 KiB 备份与自定义字形拼成完整的一块 */
static void build_custom_block(void)
{
    memcpy(custom_font, rom_font, VGA_FONT_BYTES);
    memcpy(custom_font + FONT_ASCII_FIRST * FONT_GLYPH_BYTES,
           font_8x16_ascii, FONT_ASCII_BYTES);
}

static void upload(const uint8_t *block)
{
    vga_state_t state;

    vga_save(&state);
    vga_plane2_open();
    font_block_write(block);
    vga_restore(&state);
}

int font_init(void)
{
    vga_state_t state;

    rom_saved = 0;
    custom_active = 0;

    vga_save(&state);
    vga_plane2_open();
    font_block_read(rom_font);
    vga_restore(&state);
    rom_saved = 1;

    build_custom_block();
    upload(custom_font);
    custom_active = 1;
    return 0;
}

int font_select(int use_custom)
{
    if (!rom_saved) {
        return 0;
    }
    if (use_custom) {
        build_custom_block();
        upload(custom_font);
        custom_active = 1;
    } else {
        upload(rom_font);
        custom_active = 0;
    }
    return custom_active;
}

int font_is_custom(void)
{
    return custom_active;
}

const char *font_source(void)
{
    return font_8x16_source;
}
