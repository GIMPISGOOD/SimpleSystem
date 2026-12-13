/* vbe.c — Bochs/QEMU "dispi" VBE 接口
 *
 * 端口协议：先往 0x1CE 写索引，再从 0x1CF 读写数据。ID 寄存器（索引 0）
 * 读出来是一族常量 0xB0C0..0xB0CF；不是这个范围就说明没有 dispi，
 * 显示留在 VGA 文本模式（F1a 的退路，也是回归测试用的路径）。
 */
#include "vbe.h"
#include "io.h"

/* 错误码：显示子系统占一段（和 FS/SYS/PROC/LOADER 分开编号） */
#define VBE_ERR_ABSENT (-501)
#define VBE_ERR_MODE   (-502)

static uint16_t dispi_read(uint16_t index)
{
    outw(VBE_DISPI_IOPORT_INDEX, index);
    return inw(VBE_DISPI_IOPORT_DATA);
}

static void dispi_write(uint16_t index, uint16_t value)
{
    outw(VBE_DISPI_IOPORT_INDEX, index);
    outw(VBE_DISPI_IOPORT_DATA, value);
}

static int      probe_ok;
static uint16_t chip_id;
static uint16_t current_width;
static uint16_t current_height;
static uint16_t current_bpp;

/* 设置模式后由 vbe_set_mode 记下来，供显示后端算 pitch 与边界 */
static uint32_t frame_base;
static uint16_t frame_pitch;

int vbe_probe(void)
{
    chip_id = dispi_read(VBE_DISPI_INDEX_ID);
    if (chip_id < VBE_DISPI_ID_FIRST || chip_id > VBE_DISPI_ID_FIRST + 0x0Fu) {
        probe_ok = 0;
        return -1;
    }

    probe_ok = 1;
    /* 当前（文本模式下的）分辨率：仅用于启动行展示，不参与绘制 */
    current_width  = dispi_read(VBE_DISPI_INDEX_XRES);
    current_height = dispi_read(VBE_DISPI_INDEX_YRES);
    current_bpp    = dispi_read(VBE_DISPI_INDEX_BPP);
    return 0;
}

int vbe_is_present(void)
{
    return probe_ok;
}

uint16_t vbe_id(void)
{
    return chip_id;
}

uint16_t vbe_width(void)
{
    return current_width;
}

uint16_t vbe_height(void)
{
    return current_height;
}

uint16_t vbe_bpp(void)
{
    return current_bpp;
}

int vbe_set_mode(uint16_t width, uint16_t height, uint16_t bpp)
{
    if (!probe_ok) {
        return -VBE_ERR_ABSENT;
    }
    if (width == 0 || height == 0 || (bpp != 16 && bpp != 24 && bpp != 32)) {
        return -VBE_ERR_MODE;
    }

    /* 顺序有讲究：先关、再改尺寸与色深、最后带 LFB 打开。
     * 开着的时候改 XRES/YRES 会让 QEMU 用旧 pitch 继续扫，画面撕成斜条。 */
    dispi_write(VBE_DISPI_INDEX_ENABLE, 0);
    dispi_write(VBE_DISPI_INDEX_XRES, width);
    dispi_write(VBE_DISPI_INDEX_YRES, height);
    dispi_write(VBE_DISPI_INDEX_BPP, bpp);
    dispi_write(VBE_DISPI_INDEX_VIRT_WIDTH, width);
    dispi_write(VBE_DISPI_INDEX_VIRT_HEIGHT, height);
    dispi_write(VBE_DISPI_INDEX_X_OFFSET, 0);
    dispi_write(VBE_DISPI_INDEX_Y_OFFSET, 0);
    dispi_write(VBE_DISPI_INDEX_ENABLE, VBE_DISPI_ENABLED | VBE_DISPI_LFB_ENABLED);

    current_width  = width;
    current_height = height;
    current_bpp    = bpp;
    frame_pitch    = (uint16_t)((uint32_t)width * (bpp / 8u));
    frame_base     = (uint32_t)dispi_read(VBE_DISPI_INDEX_FB_BASE) * 0x10000u;
    return 0;
}

uint32_t vbe_framebuffer(void)
{
    return frame_base;
}

uint16_t vbe_pitch(void)
{
    return frame_pitch;
}
