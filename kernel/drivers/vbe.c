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

#define PCI_CONFIG_ADDRESS 0x0CF8u
#define PCI_CONFIG_DATA    0x0CFCu

/* 从 PCI 配置空间读 32 位字（机制 #1：0xCF8 写地址、0xCFC 读数据） */
static uint32_t pci_read32(uint8_t bus, uint8_t device, uint8_t function, uint8_t offset)
{
    uint32_t address = 0x80000000u | ((uint32_t)bus << 16) | ((uint32_t)device << 11) |
                       ((uint32_t)function << 8) | (uint32_t)(offset & 0xFCu);

    outl(PCI_CONFIG_ADDRESS, address);
    return inl(PCI_CONFIG_DATA);
}

/* 找显示控制器（class 0x0300）的 BAR0。QEMU 的标准 VGA 把它放在 0xFD000000，
 * **dispi 的 0x0A 索引在 QEMU 上返回的是 framebuffer 大小（16 MiB），不是基址**，
 * 所以基址只能从 PCI 配置空间取。 */
static uint32_t pci_vga_bar0(void)
{
    for (uint8_t device = 0; device < 32u; device++) {
        uint32_t vendor = pci_read32(0, device, 0, 0x00);
        uint32_t class_code;

        if ((vendor & 0xFFFFu) == 0xFFFFu) {
            continue;
        }
        class_code = pci_read32(0, device, 0, 0x08) >> 16;
        if ((class_code & 0xFF00u) != 0x0300u) {
            continue;
        }
        {
            uint32_t bar0 = pci_read32(0, device, 0, 0x10);
            if ((bar0 & 0x01u) != 0) {        /* bit0 = 1 表示这是 IO 空间 */
                continue;
            }
            return bar0 & 0xFFFFFFF0u;
        }
    }
    return 0;
}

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
    frame_base     = pci_vga_bar0();
    if (frame_base == 0) {
        /* 没有 PCI 信息的模拟器才退回 dispi 的 64 KiB 单位字段 */
        frame_base = (uint32_t)dispi_read(VBE_DISPI_INDEX_FB_BASE) * 0x10000u;
    }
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

uint32_t vbe_probe_framebuffer(void)
{
    uint32_t base = pci_vga_bar0();
    return (base != 0) ? base : (uint32_t)dispi_read(VBE_DISPI_INDEX_FB_BASE) * 0x10000u;
}

void vbe_disable(void)
{
    if (!probe_ok) {
        return;
    }
    dispi_write(VBE_DISPI_INDEX_ENABLE, 0);
    frame_base  = 0;
    frame_pitch = 0;
}
