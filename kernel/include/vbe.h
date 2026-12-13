/* vbe.h — Bochs/QEMU "dispi" VBE 接口
 *
 * 引导器里试过 BIOS 的 int 0x10/4F00..4F02，但 SeaBIOS 的 vgabios 在这台
 * QEMU 上返回的信息块无法可靠解读（见 ROADMAP 阶段 22 的踩坑记录），
 * 于是改用 Bochs VBE 扩展：两个 IO 端口 0x1CE（索引）/0x1CF（数据）。
 * QEMU 的 -vga std、Bochs、VirtualBox 都实现它，够本项目（测试跑在 QEMU）。
 *
 * F1a 只探测与读当前模式；真正切模式（vbe_set_mode）由显示后端 F1b 调。
 */
#ifndef KERNEL_VBE_H
#define KERNEL_VBE_H

#include "types.h"

#define VBE_DISPI_IOPORT_INDEX 0x01CEu
#define VBE_DISPI_IOPORT_DATA  0x01CFu

#define VBE_DISPI_INDEX_ID      0x00u
#define VBE_DISPI_INDEX_XRES    0x01u
#define VBE_DISPI_INDEX_YRES    0x02u
#define VBE_DISPI_INDEX_BPP     0x03u
#define VBE_DISPI_INDEX_ENABLE  0x04u
#define VBE_DISPI_INDEX_BANK    0x05u
#define VBE_DISPI_INDEX_VIRT_WIDTH 0x06u
#define VBE_DISPI_INDEX_VIRT_HEIGHT 0x07u
#define VBE_DISPI_INDEX_X_OFFSET 0x08u
#define VBE_DISPI_INDEX_Y_OFFSET 0x09u

/* 索引 0x0A 读出来是线性 framebuffer 基址（单位 64 KiB） */
#define VBE_DISPI_INDEX_FB_BASE 0x0Au

#define VBE_DISPI_ENABLED    0x01u
#define VBE_DISPI_LFB_ENABLED 0x40u

#define VBE_DISPI_ID_FIRST   0xB0C0u   /* 之后是 B0C1..B0C5，都算同一族 */

/* 探测接口。0 = 找到；-1 = 没有 dispi（就用文本模式） */
int vbe_probe(void);

/* 状态查询（vbe_probe 成功后才有效） */
int      vbe_is_present(void);
uint16_t vbe_id(void);
uint16_t vbe_width(void);
uint16_t vbe_height(void);
uint16_t vbe_bpp(void);

/* 设置线性 framebuffer 模式。0 = 成功；负数 = 失败（未探测到/参数不支持） */
int      vbe_set_mode(uint16_t width, uint16_t height, uint16_t bpp);
uint32_t vbe_framebuffer(void);   /* 物理地址 */

/* 读 dispi 报的线性 framebuffer 基址（单位 64 KiB → 字节），不依赖是否已设模式 */
uint32_t vbe_probe_framebuffer(void);

/* 关掉 VBE 模式，把卡交回文本模式（显示后端切换失败时的退路） */
void     vbe_disable(void);
uint16_t vbe_pitch(void);         /* 每行字节数 */

#endif /* KERNEL_VBE_H */
