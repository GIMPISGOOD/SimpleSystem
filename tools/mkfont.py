#!/usr/bin/env python3
"""mkfont.py — 把字体光栅化成 VGA 文本模式用的 8x16 字形表（0x20..0x7E）

用法:
    python tools/mkfont.py --ttf C:\\Windows\\Fonts\\CascadiaMono.ttf \
                           --out kernel/drivers/font_8x16.c
    python tools/mkfont.py --psf2 assets/fonts/terminus-8x16.psf2 \
                           --out kernel/drivers/font_8x16.c

两种输入:
  * --ttf  TrueType/OpenType：按 --size 光栅化，超采样（--scale）后缩回 8x16，
           再按 --threshold 二值化。TTF 在 8x16 这种极小尺寸下必然要调参，
           默认参数是拿 Cascadia Mono 逐个试出来的（14px / 基线在第 12 行 / 阈值 90）。
  * --psf2 Linux 控制台字体（PSF2）：本来就是位图，8x16 的直接搬过来，
           不做缩放。Terminus 这类为小字号手工 hint 过的字体走这条路径。

只生成 0x20..0x7E 这 95 个可打印 ASCII 字形（95 x 16 = 1520 字节）：
0x80..0xFF 的 CP437 制表符/块字符保留 VGA ROM 里的原样，见 kernel/drivers/font.c。

输出是确定性的：同样的输入参数产生逐字节相同的 C 文件（没有时间戳、没有随机数），
所以它可以直接提交进仓库——换机器构建时不需要 Windows 字体文件在场。

依赖：TTF 路径需要 Pillow（PIL）；PSF2 路径只用标准库。
"""

import argparse
import os
import struct
import sys

CELL_W, CELL_H = 8, 16
FIRST_CHAR = 0x20
LAST_CHAR = 0x7E
GLYPH_COUNT = LAST_CHAR - FIRST_CHAR + 1

# 没给 --ttf/--psf2 时按顺序找这几个；都没有就报错并说明怎么指定
DEFAULT_TTFS = [
    r"C:\Windows\Fonts\CascadiaMono.ttf",
    r"C:\Windows\Fonts\consola.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
]

PSF2_MAGIC = 0x72B54A86


# ------------------------------------------------------------------ TTF

def render_ttf_cells(font_path, size, y_offset, threshold, scale):
    """返回 {code: [16 字节]}，每字节是一行 8 个像素的位掩码"""
    from PIL import Image, ImageDraw, ImageFont   # 只有这条路径需要 Pillow

    font = ImageFont.truetype(font_path, size * scale)
    cells = {}

    for code in range(FIRST_CHAR, LAST_CHAR + 1):
        char = chr(code)
        image = Image.new("L", (CELL_W * scale, CELL_H * scale), 0)
        draw = ImageDraw.Draw(image)

        # 垂直方向必须按**基线**对齐：用"墨迹框顶部"对齐会把 . , _ 这类
        # 处在基线上下的字符全推到单元格顶部（踩过这个坑）。anchor="ls" 表示
        # "左下、基线"，所以 y 直接就是基线所在行。
        # 水平方向反过来要按墨迹框居中：等宽字体在 8 像素格里推进宽度往往
        # 超过 8 像素，按推进宽度排会让字形整体偏左。
        bbox = draw.textbbox((0, 0), char, font=font, anchor="ls")
        x = (CELL_W * scale - (bbox[2] - bbox[0])) // 2 - bbox[0]
        draw.text((x, y_offset * scale), char, font=font, anchor="ls", fill=255)

        small = image.resize((CELL_W, CELL_H), Image.LANCZOS)
        rows = []
        for row in range(CELL_H):
            bits = 0
            for col in range(CELL_W):
                if small.getpixel((col, row)) >= threshold:
                    bits |= 0x80 >> col
            rows.append(bits)
        cells[code] = rows

    return cells, "%s %dpx" % (os.path.splitext(os.path.basename(font_path))[0], size)


# ------------------------------------------------------------------ PSF2

def load_psf2_cells(path):
    """PSF2 是位图字体：8x16 的直接拷，其它尺寸拒绝（不猜缩放规则）"""
    with open(path, "rb") as handle:
        data = handle.read()

    magic, version, header_size, flags, length, charsize, height, width = \
        struct.unpack_from("<IIIIIIII", data, 0)
    if magic != PSF2_MAGIC:
        raise ValueError("%s 不是 PSF2 字体（magic 0x%08X）" % (path, magic))
    if version != 0:
        raise ValueError("%s 的 PSF2 版本是 %d，只支持 0" % (path, version))
    if (width, height) != (CELL_W, CELL_H):
        raise ValueError("%s 是 %dx%d，这里只接受 8x16" % (path, width, height))
    if charsize < CELL_H:
        raise ValueError("%s 的字符大小 %d 小于行高 %d" % (path, charsize, CELL_H))
    if length < LAST_CHAR - FIRST_CHAR + 1:
        raise ValueError("%s 只有 %d 个字形，装不下 0x20..0x7E" % (path, length))

    cells = {}
    for code in range(FIRST_CHAR, LAST_CHAR + 1):
        base = header_size + code * charsize
        cells[code] = list(data[base:base + CELL_H])

    name = os.path.splitext(os.path.basename(path))[0]
    return cells, name


# ------------------------------------------------------------------ 检查

def check_cells(cells):
    """挡住"字体上传成功但屏幕一片空白"这类失败：可打印字符不许全空，
    也不许整格全亮（阈值调错时会变成方块）。

    空格（0x20）本来就是全空，不参与检查——这是唯一允许没有墨迹的字形。"""
    empty = []
    solid = []
    for code in range(FIRST_CHAR + 1, LAST_CHAR + 1):   # 跳过 0x20
        rows = cells[code]
        ink = sum(bin(row).count("1") for row in rows)
        if ink == 0:
            empty.append(chr(code))
        elif ink >= CELL_W * CELL_H:
            solid.append(chr(code))
    return empty, solid


# ------------------------------------------------------------------ 输出

def emit_c(cells, source_name, out_path, command):
    lines = []
    lines.append("/* font_8x16.c — VGA 8x16 字形表，只含可打印 ASCII（0x20..0x7E）")
    lines.append(" *")
    lines.append(" * 由 tools/mkfont.py 生成，不要手改；改字体就改参数重新生成。")
    lines.append(" * 源: " + source_name)
    lines.append(" * 生成: " + command)
    lines.append(" *")
    lines.append(" * 0x80..0xFF（CP437 制表符与块字符）刻意不在这里：内核上传时会")
    lines.append(" * 保留 VGA ROM 里那部分字形，见 kernel/drivers/font.c。")
    lines.append(" *")
    lines.append(" * 许可: 本表是从上述字体光栅化出来的位图派生作品，随字体本身的许可以")
    lines.append(" * 分发（Cascadia Mono 是 SIL OFL-1.1）。要公开发布镜像时请附上该许可。")
    lines.append(" */")
    lines.append('#include "font.h"')
    lines.append("")
    lines.append('const char font_8x16_source[] = "%s";' % source_name)
    lines.append("")
    lines.append("const uint8_t font_8x16_ascii[FONT_ASCII_BYTES] = {")
    for code in range(FIRST_CHAR, LAST_CHAR + 1):
        rows = cells[code]
        body = " ".join("0x%02X," % row for row in rows)
        lines.append("    /* 0x%02X '%s' */ %s" % (code, chr(code), body))
    lines.append("};")
    lines.append("")

    text = "\n".join(lines)
    directory = os.path.dirname(os.path.abspath(out_path))
    os.makedirs(directory, exist_ok=True)
    with open(out_path, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(text)
    return len(text)


def main() -> int:
    parser = argparse.ArgumentParser(description="生成 VGA 8x16 字形表")
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--ttf", help="TrueType/OpenType 字体路径（需要 Pillow）")
    source.add_argument("--psf2", help="PSF2 位图字体路径（8x16）")
    parser.add_argument("--out", default="kernel/drivers/font_8x16.c",
                        help="输出的 C 文件，默认 kernel/drivers/font_8x16.c")
    parser.add_argument("--size", type=int, default=14, help="TTF 字号，默认 14")
    parser.add_argument("--y", type=int, default=12, help="TTF 基线所在行(0..15)，默认 12")
    parser.add_argument("--threshold", type=int, default=90,
                        help="TTF 二值化阈值(0..255)，默认 90")
    parser.add_argument("--scale", type=int, default=4,
                        help="TTF 超采样倍数，默认 4")
    args = parser.parse_args()

    path = args.ttf or args.psf2
    if not path:
        path = next((candidate for candidate in DEFAULT_TTFS if os.path.isfile(candidate)), None)
        if not path:
            print("error: no usable font found; pass --ttf or --psf2", file=sys.stderr)
            print("       e.g. --ttf C:\\Windows\\Fonts\\CascadiaMono.ttf", file=sys.stderr)
            return 1
    if not os.path.isfile(path):
        print("error: font file not found: %s" % path, file=sys.stderr)
        return 1

    try:
        if args.psf2 or path.lower().endswith(".psf2"):
            cells, name = load_psf2_cells(path)
            command = "python tools/mkfont.py --psf2 %s" % path
        else:
            if args.scale < 1:
                raise ValueError("--scale must be at least 1")
            cells, name = render_ttf_cells(path, args.size, args.y, args.threshold, args.scale)
            command = ("python tools/mkfont.py --ttf %s --size %d --y %d "
                       "--threshold %d --scale %d"
                       % (path, args.size, args.y, args.threshold, args.scale))
    except (OSError, ValueError) as error:
        print("error: %s" % error, file=sys.stderr)
        return 1

    empty, solid = check_cells(cells)
    if empty:
        print("error: these glyphs came out empty: %s" % " ".join(empty), file=sys.stderr)
        print("       adjust --size / --y / --threshold, or use a --psf2 bitmap font",
              file=sys.stderr)
        return 1
    if solid:
        print("error: these glyphs are fully lit (threshold too low?): %s" % " ".join(solid), file=sys.stderr)
        return 1

    written = emit_c(cells, name, args.out, command)
    print("wrote %s (%d bytes, %d glyphs, source '%s')" % (args.out, written, GLYPH_COUNT, name))
    return 0


if __name__ == "__main__":
    sys.exit(main())
