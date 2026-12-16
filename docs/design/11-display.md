# 显示后端（F1b）

> 这一篇讲 80×25 字符网格怎样在"文本模式"和"QEMU dispi 像素模式"两套后端上画出来，
> 以及 LFB 基址和读屏镜像两个坑。要改 `kernel/drivers/display.c`、`vbe.c`、切换
> 默认显示模式，或排查"像素模式黑屏/回归读不到屏"时读它。

屏幕是 80×25 的字符网格，但**怎么画出来**有两套实现（`kernel/drivers/display.c`）：

| 后端 | 怎么画 | 什么时候用 |
|------|--------|-----------|
| `text` | 直接写 0xB8000，光标走 CRTC | 没有 dispi 的机器；`-vga cirrus` 之类 |
| `framebuffer` | dispi 切到 1024×768×32，把 8×16 字形画成 640×400 居中 | QEMU `-vga std`（默认） |

切换点是 `paging_init()` 之后：framebuffer 要先把 LFB 映射进内核地址空间（复用
0xF0000000 高内存窗口的高端 768 个槽位，见 `paging.h` 的 `WINDOW_LFB_SLOT`），
再 `vbe_set_mode(1024, 768, 32)`。切完屏幕是空的，所以 `console_redraw()` 立刻用
shadow 重画一遍。

两件事值得记住：

- **LFB 基址从 PCI 配置空间取**（class 0x0300 的 BAR0，QEMU 是 0xFD000000）。
  dispi 的 0x0A 索引在 QEMU 上返回的是 **framebuffer 大小**（16 MiB），不是基址；
  照它算会写到 0x01000000 去，屏幕上什么都不会出现。
- **字符网格镜像是内核 `.bss` 符号 `g_display_mirror`**（4000 字节，`display.h`
  的 `DISPLAY_MIRROR` 指向它），两种后端都写。VBE 图形模式下 0xB8000 不再是普通
  内存（`pmemsave 0xb8000` 读回全 0），回归脚本从 `build/layout.json` 读符号地址
  再 `pmemsave` 读屏，所以两种后端下都能跑、不用改断言。早期把镜像放在固定低地址
  （0x80000，后迁 0x83000）导致内核 `.bss` 长进保留区：滚屏写镜像把 `tick_count`
  写成屏幕单元，`scroll_live` 卡在 `tick 40/200`。教训是镜像地址必须来自符号表/
  布局产物，由 `check_layout.py` 校验大小与位置，不能靠固定地址约定。
- **文本后端滚屏要清两份**：`display_scroll_up()` 的文本分支必须把 0xB8000
  最后 `rows` 行也写成 `fill_cell`，不能只清 `g_display_mirror`。镜像正确、
  硬件显存底行残留时，下一次滚屏会把旧底行复制到上一行，屏幕底部出现重复的
  欢迎提示/命令残尾；而 smoke_test 和 `display_selftest` 都只读镜像，发现不了。
  这类问题要用 `pmemsave 0xb8000 4000` 看真实文本显存。

现在的局限（F1c/F1d 解决）：像素模式**还没有光标**、回看状态条没有反色高亮、
滚屏是整屏重画而不是按行搬移。

---

相关：字形来源与生成器见 [02-font.md](02-font.md)；LFB 用的高内存窗口见
[09-memory-window.md](09-memory-window.md)；VBE/dispi 的踩坑记录见 `AGENTS.md`
§6 第 18–20 条。
