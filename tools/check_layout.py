#!/usr/bin/env python3
"""check_layout.py — 构建期布局断言

这些断言原来散在 build.ps1 里。抽成独立脚本的好处是：不管用 Makefile 还是
PowerShell 构建，走的都是**同一份**检查，不会出现"某个入口少检查了一条"。

三条不变量（对应 README 的"运行时布局"一节）：
  1. .text 的 VMA == 入口符号地址 == boot.asm 里的 KERNEL_BASE
  2. kernel.bin 必须覆盖到最高节区末端（.bss 已按实际长度补零写进镜像）
  3. 内核镜像末端必须留在 0x90000 的引导栈顶之下，否则栈会长进内核数据
程序还有一条（M5 改成 PE 之后）：ImageBase 必须是 0x400000、SizeOfImage 不超过
512 KiB、入口必须落在某个 CODE 节区里、每个节区的数据都在文件范围内。

分页之后（阶段 6）多了三条更硬的：镜像末端不能越过内核栈的 guard 页，页目录
与两张页表必须 4 KiB 对齐并且互不重叠。前一条是"镜像长大到压住 guard 页"，
后两条是"CR3 装了个错位的表"——两者在运行期都只会表现为黑屏或莫名的 #PF。

显示字符镜像是普通 .bss 全局符号（display.c 的 g_display_mirror），不再占固定
地址区间：以前 0x80000/0x83000 的“固定保留区”会被内核 .bss 长进来，滚屏写镜像
时把 tick_count 写成屏幕单元，tick 命令永远等不到时间（实测 scroll_live 卡在
tick 40/200）。现在这里查符号地址与大小，断言它落在 .bss 内、大小等于
DISPLAY_MIRROR_BYTES、末端留在 guard 之下；smoke_test.ps1 从 build/layout.json
读镜像地址，不写死任何地址。

内核扁平镜像只由 boot.asm `incbin` 加载 .text/.data/.rdata/.bss；链接器为 PE
格式生成的 .idata/.reloc 与运行无关，构建时用 objcopy 剔除，否则它们以及 PE 的
4 KiB 节区对齐空隙会白白吃掉 guard 前的空间。镜像末端距 guard
至少保留 KERNEL_MIN_HEADROOM（4 KiB），避免下一次加字段就贴着 guard 页。

数据盘还有一条（阶段 3 加的）：解析镜像自己的分区表与 BPB，断言
volume_start、簇数、FAT 大小、变体标记与分区类型码互不自相矛盾。
分区偏移算错是"全部 LBA 一起错"的故障，在构建期抓住比在 QEMU 里猜便宜得多。

输出刻意只用 ASCII：这些文字要经过 make -> cmd -> 管道，中间任何一层的代码页
不匹配都会变成乱码。中文写在注释和文档里就够了。

子命令:
    kernel  <boot.asm> <kernel.elf> <kernel.bin> [<paging.h> [<layout.json>]]
    program <program.exe> <expected-image-base>
    boot    <boot.bin> <kernel.bin> <kernel-base>
    disk    <disk.img>

退出码: 0 = 全部通过，1 = 断言失败
"""

import json
import os
import re
import struct
import subprocess
import sys

KERNEL_STACK_TOP = 0x90000
PAGE_BYTES = 0x1000

# 内核扁平镜像只加载这些节；PE 链接器生成的导入表/基址重定位表不在其中。
KERNEL_PE_ONLY_SECTIONS = (".idata", ".reloc")
# 镜像末端到栈 guard 页的最小余量：留出后续加 .bss 字段的空间，别贴着边。
KERNEL_MIN_HEADROOM = 0x1000

# 必须 4 KiB 对齐的内核页表符号。名字允许带 i386pe 的前导下划线。
# 用户页表不在这里：M4b 之后它们是每进程从页框池里分配的，运行期才存在。
PAGED_SYMBOLS = ("page_directory", "kernel_table")

SECTOR_SIZE = 512
FAT16_MIN_CLUSTERS = 4085
FAT16_MAX_CLUSTERS = 65524
FAT32_MIN_CLUSTERS = 65525
FSINFO_LEAD = 0x41615252
FSINFO_STRUCT = 0x61417272
FSINFO_TRAIL = 0xAA550000
FSINFO_SECTOR_OFFSET = 0x1E8

# 分区类型码 -> 该类型声明的 FAT 位宽
FAT_PARTITION_TYPES = {0x01: 16, 0x04: 16, 0x06: 16, 0x0B: 32, 0x0C: 32, 0x0E: 16}


class LayoutError(Exception):
    pass


def objdump(args):
    result = subprocess.run(["objdump"] + args, capture_output=True, text=True)
    if result.returncode != 0:
        raise LayoutError("objdump failed: " + result.stderr.strip())
    return result.stdout


def sections(elf):
    """返回 [(名字, 大小, VMA)]，按 objdump -h 的顺序"""
    found = []
    for line in objdump(["-h", elf]).splitlines():
        parts = line.split()
        if len(parts) >= 6 and parts[0].isdigit():
            try:
                found.append((parts[1], int(parts[2], 16), int(parts[3], 16)))
            except ValueError:
                raise LayoutError("cannot parse objdump section line: " + repr(line))
    if not found:
        raise LayoutError("no sections found in objdump output")
    return found


def entry_address(elf):
    match = re.search(r"start address 0x([0-9A-Fa-f]+)", objdump(["-f", elf]))
    if not match:
        raise LayoutError("no start address in objdump -f output")
    return int(match.group(1), 16)


def kernel_base(boot_asm):
    with open(boot_asm, encoding="utf-8") as handle:
        source = handle.read()
    match = re.search(r"^\s*KERNEL_BASE\s+equ\s+(0x[0-9A-Fa-f]+)", source, re.M)
    if not match:
        raise LayoutError("KERNEL_BASE not found in " + boot_asm)
    return int(match.group(1), 16)


def check_text_is_entry(elf, expected, what):
    text = next((s for s in sections(elf) if s[0] == ".text"), None)
    if text is None:
        raise LayoutError("no .text section in " + elf)
    text_vma = text[2]
    start = entry_address(elf)

    print("      .text @ 0x%04X, entry @ 0x%04X, expected 0x%04X"
          % (text_vma, start, expected))
    if text_vma != start:
        raise LayoutError("%s: .text is at 0x%04X but entry is at 0x%04X"
                          " (entry object not first in the link line?)"
                          % (what, text_vma, start))
    if start != expected:
        raise LayoutError("%s: entry is at 0x%04X, expected 0x%04X"
                          % (what, start, expected))
    return text_vma


def header_constant(path, name):
    """从 C 头文件里读一个十六进制常量（#define NAME 0x1234）"""
    try:
        with open(path, encoding="utf-8") as handle:
            source = handle.read()
    except OSError as error:
        raise LayoutError("cannot read %s: %s" % (path, error))
    match = re.search(r"^#define\s+" + name + r"\s+(0x[0-9A-Fa-f]+)", source, re.M)
    if not match:
        raise LayoutError("%s not found in %s" % (name, path))
    return int(match.group(1), 16)


def symbol_address(elf, name):
    """符号的绝对地址；允许 i386pe 的前导下划线。找不到返回 None"""
    result = subprocess.run(["nm", elf], capture_output=True, text=True)
    if result.returncode != 0:
        raise LayoutError("nm failed: " + result.stderr.strip())
    for line in result.stdout.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[2] in ("_" + name, name):
            try:
                return int(parts[0], 16)
            except ValueError:
                continue
    return None


def symbol_with_size(elf, name):
    """返回 (地址, 大小)；允许 i386pe 的前导下划线。找不到返回 None。

    注意必须带 --print-size：i386pe 的 nm 默认不打印符号大小；--size-sort 同时
    保证带 size 的格式稳定为 address size type name。"""
    result = subprocess.run(["nm", "--print-size", "--size-sort", elf],
                            capture_output=True, text=True)
    if result.returncode != 0:
        raise LayoutError("nm failed: " + result.stderr.strip())
    for line in result.stdout.splitlines():
        parts = line.split()
        if len(parts) == 4 and parts[3] in ("_" + name, name):
            try:
                return int(parts[0], 16), int(parts[1], 16)
            except ValueError:
                continue
    return None


def check_paging_symbols(elf):
    """页目录与页表必须 4 KiB 对齐、互不重叠：错位只会表现为运行期黑屏"""
    addresses = []
    for symbol in PAGED_SYMBOLS:
        address = symbol_address(elf, symbol)
        if address is None:
            raise LayoutError("symbol %s not found in %s (was paging.c dropped?)"
                              % (symbol, elf))
        if address % PAGE_BYTES != 0:
            raise LayoutError("%s is at 0x%04X, not %d-byte aligned"
                              % (symbol, address, PAGE_BYTES))
        addresses.append((symbol, address))

    ordered = sorted(addresses, key=lambda item: item[1])
    for (name_a, address_a), (name_b, address_b) in zip(ordered, ordered[1:]):
        if address_b - address_a < PAGE_BYTES:
            raise LayoutError("%s (0x%04X) and %s (0x%04X) overlap"
                              % (name_a, address_a, name_b, address_b))

    print("      page tables: %s"
          % ", ".join("%s@0x%04X" % (name, address) for name, address in ordered))


def cmd_kernel(boot_asm, elf, binary, paging_header=None, layout_path=None):
    base = kernel_base(boot_asm)
    text_vma = check_text_is_entry(elf, base, "kernel")
    if text_vma != base:
        raise LayoutError("kernel: .text at 0x%04X but KERNEL_BASE is 0x%04X"
                          % (text_vma, base))

    all_sections = sections(elf)
    loaded = [item for item in all_sections
              if item[0] not in KERNEL_PE_ONLY_SECTIONS]
    if not loaded:
        raise LayoutError("no loadable sections in " + elf)
    sections_end = max(vma + size for _, size, vma in loaded)
    actual = os.path.getsize(binary)
    expected = sections_end - text_vma
    if actual != expected:
        raise LayoutError("kernel.bin size mismatch: actual %d, expected %d"
                          " (loader image must contain exactly .text/.data/.rdata/.bss;"
                          " did objcopy forget to remove PE-only sections?)"
                          % (actual, expected))
    print("      kernel.bin %d bytes, covers up to 0x%04X (zero-filled .bss included)"
          % (actual, sections_end))
    pe_only = [item for item in all_sections if item[0] in KERNEL_PE_ONLY_SECTIONS]
    if pe_only:
        print("      PE-only sections excluded from flat image: %s"
              % ", ".join("%s@0x%04X+0x%X" % (name, vma, size)
                          for name, size, vma in pe_only))

    guard = None
    mirror = None
    mirror_bytes = None
    if paging_header is None:
        print("      (paging layout checks skipped: pass kernel/include/paging.h)")
    else:
        # 内核镜像不能长进 guard 页：那一页是故意不映射的，镜像盖上去之后
        # 分页一打开，内核自己就落在未映射的地址上。
        guard = header_constant(paging_header, "KERNEL_STACK_GUARD")
        # （guard 在后面的最小余量断言与 layout.json 里都要用）
        if not 0 < guard < KERNEL_STACK_TOP:
            raise LayoutError("KERNEL_STACK_GUARD 0x%04X is not below the stack top 0x%04X"
                              % (guard, KERNEL_STACK_TOP))
        if sections_end > guard:
            raise LayoutError("kernel image ends at 0x%04X, past the kernel stack"
                              " guard page 0x%04X (raise the guard or shrink .bss)"
                              % (sections_end, guard))
        headroom = guard - sections_end
        if headroom < KERNEL_MIN_HEADROOM:
            raise LayoutError("kernel image ends at 0x%04X, only %d bytes below the"
                              " kernel stack guard 0x%04X (need at least %d;"
                              " shrink .bss or move the guard)"
                              % (sections_end, headroom, guard, KERNEL_MIN_HEADROOM))
        print("      kernel headroom to guard: %d bytes (minimum %d)"
              % (headroom, KERNEL_MIN_HEADROOM))
        # 字符网格镜像是普通 .bss 符号 g_display_mirror，不再占固定地址保留区：
        # 当前地址必须由符号表给出，大小必须和 DISPLAY_MIRROR_BYTES 一致，并且
        # 整个数组落在 .bss 内（.bss 已在上面断言不超过 guard）。以前固定区间被
        # .bss 长进来，滚屏写镜像把 tick_count 写成屏幕单元（tick 卡死）。
        display_header = os.path.join(os.path.dirname(paging_header), "display.h")
        mirror_bytes = header_constant(display_header, "DISPLAY_MIRROR_BYTES")
        if mirror_bytes <= 0:
            raise LayoutError("invalid DISPLAY_MIRROR_BYTES %d" % mirror_bytes)
        mirror_symbol = symbol_with_size(elf, "g_display_mirror")
        if mirror_symbol is None:
            raise LayoutError("symbol g_display_mirror not found in %s"
                              " (display mirror must be a loaded .bss symbol)" % elf)
        mirror, mirror_size = mirror_symbol
        if mirror_size != mirror_bytes:
            raise LayoutError("g_display_mirror is %d bytes in %s but"
                              " DISPLAY_MIRROR_BYTES is %d"
                              % (mirror_size, elf, mirror_bytes))
        bss = next((item for item in all_sections if item[0] == ".bss"), None)
        if bss is None:
            raise LayoutError("no .bss section in " + elf)
        bss_vma = bss[2]
        bss_end = bss_vma + bss[1]
        if mirror < bss_vma or mirror + mirror_bytes > bss_end:
            raise LayoutError("g_display_mirror 0x%04X-0x%04X is outside .bss"
                              " 0x%04X-0x%04X"
                              % (mirror, mirror + mirror_bytes, bss_vma, bss_end))
        if mirror + mirror_bytes > guard:
            raise LayoutError("display mirror 0x%04X-0x%04X overlaps the kernel stack"
                              " guard page 0x%04X"
                              % (mirror, mirror + mirror_bytes, guard))
        print("      display mirror g_display_mirror 0x%04X-0x%04X (%d bytes, in .bss)"
              % (mirror, mirror + mirror_bytes, mirror_bytes))
        usable = KERNEL_STACK_TOP - guard - PAGE_BYTES
        print("      kernel stack 0x%04X-0x%04X = %d KiB, guard page at 0x%04X"
              % (guard + PAGE_BYTES, KERNEL_STACK_TOP, usable // 1024, guard))
        check_paging_symbols(elf)

    if sections_end >= KERNEL_STACK_TOP:
        raise LayoutError("kernel image ends at 0x%04X, past the boot stack top 0x%04X"
                          " (the stack would overwrite kernel data)"
                          % (sections_end, KERNEL_STACK_TOP))

    if layout_path is not None:
        if guard is None or mirror is None or mirror_bytes is None:
            raise LayoutError("layout JSON needs the paging header for guard/mirror values")
        layout = {
            "kernel_base": base,
            "kernel_end": sections_end,
            "kernel_bytes": actual,
            "kernel_guard": guard,
            "kernel_headroom": guard - sections_end,
            "display_mirror_base": mirror,
            "display_mirror_bytes": mirror_bytes,
        }
        try:
            with open(layout_path, "w", encoding="utf-8", newline="\n") as handle:
                json.dump(layout, handle, indent=2)
                handle.write("\n")
        except OSError as error:
            raise LayoutError("cannot write layout JSON %s: %s" % (layout_path, error))
        print("      layout JSON: %s (mirror 0x%04X, headroom %d bytes)"
              % (layout_path, mirror, guard - sections_end))


def parse_pe(path):
    """解析 PE32 里我们用到的字段。加载器只看这些，构建期断言也只看这些。"""
    try:
        with open(path, "rb") as handle:
            data = handle.read()
    except OSError as error:
        raise LayoutError("cannot read %s: %s" % (path, error))

    if len(data) < 0x40 or data[0:2] != b"MZ":
        raise LayoutError("%s: no MZ header (not a PE image?)" % path)
    lfanew, = struct.unpack_from("<I", data, 0x3C)
    if lfanew + 24 > len(data) or data[lfanew:lfanew + 4] != b"PE\0\0":
        raise LayoutError("%s: no PE signature at 0x%X" % (path, lfanew))

    machine, nsec, _, _, _, optsz, chars = struct.unpack_from("<HHIIIHH", data, lfanew + 4)
    if machine != 0x014C:
        raise LayoutError("%s: machine 0x%04X is not i386" % (path, machine))
    if not chars & 0x0002:
        raise LayoutError("%s: IMAGE_FILE_EXECUTABLE_IMAGE is not set" % path)

    opt = lfanew + 24
    magic, = struct.unpack_from("<H", data, opt)
    if magic != 0x10B:
        raise LayoutError("%s: optional header magic 0x%03X is not PE32" % (path, magic))
    entry_rva, = struct.unpack_from("<I", data, opt + 16)
    image_base, = struct.unpack_from("<I", data, opt + 28)
    size_image, = struct.unpack_from("<I", data, opt + 56)

    sections = []
    table = opt + optsz
    for index in range(nsec):
        off = table + index * 40
        if off + 40 > len(data):
            raise LayoutError("%s: section table runs past the end of the file" % path)
        name, vsize, va, rsize, rptr = struct.unpack_from("<8sIIII", data, off)
        flags, = struct.unpack_from("<I", data, off + 36)
        sections.append({
            "name": name.rstrip(b"\0").decode("ascii", "replace"),
            "vsize": vsize,
            "va": va,
            "rsize": rsize,
            "rptr": rptr,
            "code": bool(flags & 0x20),
        })

    return {
        "size": len(data),
        "image_base": image_base,
        "entry_rva": entry_rva,
        "size_image": size_image,
        "sections": sections,
    }


PROGRAM_MAX_BYTES = 512 * 1024


def cmd_program(pe, expected_base):
    """PE 程序的构建期断言：ImageBase、尺寸、入口落点、节区是否越界。

    这几条都是"加载器一定会假设"的东西。放进构建期比等到 QEMU 里 #PF 便宜得多。
    """
    expected = int(expected_base, 16)
    info = parse_pe(pe)

    if info["image_base"] != expected:
        raise LayoutError("%s: ImageBase is 0x%08X, expected 0x%08X"
                          % (pe, info["image_base"], expected))
    if info["size_image"] == 0 or info["size_image"] > PROGRAM_MAX_BYTES:
        raise LayoutError("%s: SizeOfImage 0x%X does not fit %d bytes"
                          % (pe, info["size_image"], PROGRAM_MAX_BYTES))

    entry = info["image_base"] + info["entry_rva"]
    if info["entry_rva"] >= info["size_image"]:
        raise LayoutError("%s: entry RVA 0x%X is outside the image" % (pe, info["entry_rva"]))
    if not any(s["code"] and s["va"] <= info["entry_rva"] < s["va"] + max(s["vsize"], 1)
               for s in info["sections"]):
        raise LayoutError("%s: entry 0x%08X is not inside a code section" % (pe, entry))

    for section in info["sections"]:
        if section["va"] + section["vsize"] > info["size_image"]:
            raise LayoutError("%s: section %s ends past SizeOfImage"
                              % (pe, section["name"]))
        if section["rptr"] + section["rsize"] > info["size"]:
            raise LayoutError("%s: section %s data runs past the file"
                              % (pe, section["name"]))

    print("      %s: PE32, %d bytes, ImageBase 0x%04X, entry 0x%08X, image 0x%X, %d sections"
          % (os.path.basename(pe), info["size"], info["image_base"], entry,
             info["size_image"], len(info["sections"])))


def cmd_boot(boot_bin, kernel_bin, base):
    kernel_base_value = int(base, 16)
    expected = (kernel_base_value - 0x7C00) + os.path.getsize(kernel_bin)
    actual = os.path.getsize(boot_bin)
    if actual != expected:
        raise LayoutError("boot.bin size mismatch: actual %d, expected %d"
                          " (loader + kernel.bin)" % (actual, expected))
    print("      boot.bin %d bytes (loader + kernel.bin)" % actual)


# --------------------------------------------------------------------- disk

def short_text(raw):
    """8.3 短名（11 字节）-> 'NAME.EXT' 字符串"""
    base = raw[:8].decode("ascii", "replace").rstrip()
    ext = raw[8:11].decode("ascii", "replace").rstrip()
    return base + ("." + ext if ext else "")


def parse_dir_sector(sector, out):
    """把一个目录扇区里的 8.3 条目追加进 out（跳过 LFN/卷标/已删）。
    遇到 0x00 结束标记返回 False（这个目录后面没有更多条目了）。"""
    for off in range(0, SECTOR_SIZE, 32):
        raw = sector[off:off + 32]
        if raw[0] == 0x00:
            return False
        if raw[0] == 0xE5:
            continue
        attr = raw[11]
        if attr == 0x0F or (attr & 0x08):
            continue
        cluster = (struct.unpack_from("<H", raw, 26)[0]
                   | (struct.unpack_from("<H", raw, 20)[0] << 16))
        size = struct.unpack_from("<I", raw, 28)[0]
        out.append((bytes(raw[0:11]), attr, cluster, size))
    return True


def fat_next(handle, volume_start, fat_start, variant, cluster):
    width = 4 if variant == 32 else 2
    handle.seek((volume_start + fat_start) * SECTOR_SIZE + cluster * width)
    raw = handle.read(width)
    if len(raw) != width:
        raise LayoutError("short read in FAT at cluster %d" % cluster)
    value = struct.unpack_from("<I" if variant == 32 else "<H", raw, 0)[0]
    return value & 0x0FFFFFFF if variant == 32 else value


def read_dir_chain(handle, volume_start, fat_start, variant, spc, data_start,
                   first_cluster):
    """沿簇链读一个目录，返回 parse_dir_sector 收集到的条目列表"""
    entries = []
    cluster = first_cluster
    seen = set()
    while 2 <= cluster < 0x0FFFFFF8:
        if cluster in seen:
            raise LayoutError("directory cluster chain loops at %d" % cluster)
        seen.add(cluster)
        lba = volume_start + data_start + (cluster - 2) * spc
        more = True
        for i in range(spc):
            if more:
                more = parse_dir_sector(read_sector(handle, lba + i), entries)
        if not more:
            break
        cluster = fat_next(handle, volume_start, fat_start, variant, cluster)
    return entries


def read_sector(handle, lba):
    handle.seek(lba * SECTOR_SIZE)
    data = handle.read(SECTOR_SIZE)
    if len(data) != SECTOR_SIZE:
        raise LayoutError("short read at LBA %d (image truncated?)" % lba)
    return data


def find_partition(sector0):
    """返回 (起始 LBA, 扇区数, 类型码)；没有分区表返回 None"""
    if sector0[510:512] != b"\x55\xAA":
        return None
    for index in range(4):
        entry = sector0[446 + index * 16: 446 + (index + 1) * 16]
        part_type = entry[4]
        start, count = struct.unpack_from("<II", entry, 8)
        if part_type in FAT_PARTITION_TYPES and start and count:
            return start, count, part_type
    return None


def cmd_disk(image):
    try:
        size = os.path.getsize(image)
    except OSError as error:
        raise LayoutError("cannot read %s: %s" % (image, error))
    if size % SECTOR_SIZE != 0:
        raise LayoutError("%s is not a whole number of sectors (%d bytes)"
                          % (image, size))
    disk_sectors = size // SECTOR_SIZE

    with open(image, "rb") as handle:
        sector0 = read_sector(handle, 0)

        partition = find_partition(sector0)
        if partition is None:
            volume_start, part_sectors, part_type = 0, disk_sectors, None
        else:
            volume_start, part_sectors, part_type = partition
            if volume_start % 8 != 0:
                raise LayoutError("partition start LBA %d is not 8-sector aligned"
                                  % volume_start)
            if volume_start + part_sectors > disk_sectors:
                raise LayoutError("partition ends at LBA %d, past the %d-sector image"
                                  % (volume_start + part_sectors, disk_sectors))

        bpb = read_sector(handle, volume_start)
        if bpb[510:512] != b"\x55\xAA":
            raise LayoutError("no 0x55AA signature in the volume boot sector")

        (bytes_per_sector, spc, reserved, num_fats, root_entries,
         total16, media, fat_size16, spt, heads,
         hidden, total32) = struct.unpack_from("<HBHBHHBHHHII", bpb, 0x0B)

        if bytes_per_sector != SECTOR_SIZE:
            raise LayoutError("BPB bytes_per_sector is %d, expected %d"
                              % (bytes_per_sector, SECTOR_SIZE))
        if spc == 0 or spc & (spc - 1):
            raise LayoutError("BPB sectors_per_cluster %d is not a power of two" % spc)
        if reserved == 0 or num_fats < 1 or num_fats > 4:
            raise LayoutError("BPB reserved/fat count is invalid (%d/%d)"
                              % (reserved, num_fats))

        total = total16 or total32
        fat_size = fat_size16 or struct.unpack_from("<I", bpb, 0x24)[0]
        if total == 0 or fat_size == 0:
            raise LayoutError("BPB has no total sector count or no FAT size")
        if hidden != volume_start:
            raise LayoutError("BPB hidden_sectors is %d but the volume starts at LBA %d"
                              % (hidden, volume_start))

        root_sectors = (root_entries * 32 + SECTOR_SIZE - 1) // SECTOR_SIZE
        fat_start = reserved
        data_start = fat_start + num_fats * fat_size + root_sectors
        if total <= data_start:
            raise LayoutError("volume is too small: %d sectors, data starts at %d"
                              % (total, data_start))
        clusters = (total - data_start) // spc

        if volume_start + total > disk_sectors:
            raise LayoutError("volume covers %d sectors from LBA %d, past the image"
                              % (total, volume_start))

        if clusters >= FAT32_MIN_CLUSTERS:
            variant = 32
        elif clusters >= FAT16_MIN_CLUSTERS:
            variant = 16
        else:
            raise LayoutError("%d clusters is FAT12 territory; not supported" % clusters)

        if variant == 32:
            if fat_size16 != 0 or root_entries != 0:
                raise LayoutError("cluster count says FAT32 but BPB has FAT16 fields")
            root_cluster = struct.unpack_from("<I", bpb, 0x2C)[0]
            fsinfo_sector = struct.unpack_from("<H", bpb, 0x30)[0]
            backup_boot = struct.unpack_from("<H", bpb, 0x32)[0]
            version = struct.unpack_from("<H", bpb, 0x2A)[0]
            if version != 0:
                raise LayoutError("FAT32 BPB version is %d, only 0.0 is defined" % version)
            if fsinfo_sector == 0 or fsinfo_sector >= reserved:
                raise LayoutError("FSInfo sector %d is outside the reserved area (%d)"
                                  % (fsinfo_sector, reserved))
            if backup_boot == 0 or backup_boot + fsinfo_sector >= reserved:
                raise LayoutError("backup boot sector %d does not fit before LBA %d"
                                  % (backup_boot, reserved))
            if not (2 <= root_cluster < clusters + 2):
                raise LayoutError("root cluster %d is outside the data area" % root_cluster)
            if part_type is not None and FAT_PARTITION_TYPES[part_type] != 32:
                raise LayoutError("cluster count says FAT32 but the partition type is 0x%02X"
                                  % part_type)
        else:
            if fat_size16 == 0 or root_entries == 0:
                raise LayoutError("cluster count says FAT16 but BPB has FAT32 fields")
            if clusters > FAT16_MAX_CLUSTERS:
                raise LayoutError("%d clusters does not fit a 16-bit FAT entry" % clusters)
            if part_type is not None and FAT_PARTITION_TYPES[part_type] != 16:
                raise LayoutError("cluster count says FAT16 but the partition type is 0x%02X"
                                  % part_type)

        entry_bytes = 4 if variant == 32 else 2
        needed = ((clusters + 2) * entry_bytes + SECTOR_SIZE - 1) // SECTOR_SIZE
        if fat_size < needed:
            raise LayoutError("FAT is %d sectors, %d clusters need %d"
                              % (fat_size, clusters, needed))

        # FAT[0] 的低字节是介质描述符，FAT[1] 必须是链尾标记
        fat0 = read_sector(handle, volume_start + fat_start)
        if fat0[0] != media or media != 0xF8:
            raise LayoutError("FAT[0] media byte 0x%02X does not match BPB 0x%02X"
                              % (fat0[0], media))
        first_used = struct.unpack_from("<I" if variant == 32 else "<H", fat0, entry_bytes)[0]
        eoc = 0x0FFFFFFF if variant == 32 else 0xFFFF
        if variant == 32:
            first_used &= 0x0FFFFFFF
        if first_used != eoc:
            raise LayoutError("FAT[1] is 0x%X, expected the end-of-chain mark 0x%X"
                              % (first_used, eoc))

        # 两份 FAT 的内容必须一致（内核改表时同步写所有副本）
        for copy in range(1, num_fats):
            other = read_sector(handle, volume_start + fat_start + copy * fat_size)
            if other != fat0:
                raise LayoutError("FAT copy %d differs from FAT 0 in its first sector"
                                  % copy)

        # ---- 根目录布局：DOCS 与只读的 BIN，程序都在 BIN 里 ----
        if variant == 32:
            root_first = struct.unpack_from("<I", bpb, 0x2C)[0]
            root_list = read_dir_chain(handle, volume_start, fat_start, variant,
                                       spc, data_start, root_first)
        else:
            root_list = []
            root_lba = volume_start + fat_start + num_fats * fat_size
            for i in range(root_sectors):
                if not parse_dir_sector(read_sector(handle, root_lba + i), root_list):
                    break

        root_names = {}
        for name, attr, cluster, size in root_list:
            root_names[short_text(name).upper()] = (attr, cluster, size)
        if "DOCS" not in root_names:
            raise LayoutError("root directory has no DOCS directory")
        if "BIN" not in root_names:
            raise LayoutError("root directory has no BIN directory (programs should live in BIN/)")
        for name, attr, cluster, size in root_list:
            short = short_text(name).upper()
            if short in ("DOCS", "BIN"):
                continue
            if (attr & 0x10) == 0:
                raise LayoutError("unexpected file in root directory: %s "
                                  "(programs belong in BIN/)" % short)
        bin_attr, bin_cluster, bin_size = root_names["BIN"]
        if (bin_attr & 0x10) == 0:
            raise LayoutError("BIN is not a directory")
        if (bin_attr & 0x01) == 0:
            raise LayoutError("BIN directory is not marked read-only")
        bin_entries = read_dir_chain(handle, volume_start, fat_start, variant,
                                     spc, data_start, bin_cluster)
        program_count = 0
        for name, attr, cluster, size in bin_entries:
            short = short_text(name).upper()
            if short in (".", ".."):
                continue
            if attr & 0x10:
                raise LayoutError("BIN contains a subdirectory: %s" % short)
            if not short.endswith(".EXE"):
                raise LayoutError("BIN contains a non-.EXE file: %s" % short)
            program_count += 1
        if program_count == 0:
            raise LayoutError("BIN directory is empty")

        extra = ""
        if variant == 32:
            fsinfo = read_sector(handle, volume_start + fsinfo_sector)
            lead, = struct.unpack_from("<I", fsinfo, 0)
            struct_sig, = struct.unpack_from("<I", fsinfo, 0x1E4)
            free_count, next_free = struct.unpack_from("<II", fsinfo, FSINFO_SECTOR_OFFSET)
            trail, = struct.unpack_from("<I", fsinfo, 0x1FC)
            if (lead, struct_sig, trail) != (FSINFO_LEAD, FSINFO_STRUCT, FSINFO_TRAIL):
                raise LayoutError("FSInfo signatures are wrong (0x%08X/0x%08X/0x%08X)"
                                  % (lead, struct_sig, trail))
            if free_count != 0xFFFFFFFF and free_count > clusters:
                raise LayoutError("FSInfo claims %d free clusters of %d" % (free_count, clusters))
            if next_free != 0xFFFFFFFF and not (2 <= next_free < clusters + 2):
                raise LayoutError("FSInfo next_free %d is outside the data area" % next_free)
            backup = read_sector(handle, volume_start + backup_boot)
            if backup != bpb:
                raise LayoutError("backup boot sector (LBA %d) differs from the primary"
                                  % (volume_start + backup_boot))
            extra = ", %d free" % free_count

        where = ("MBR partition type 0x%02X at LBA %d" % (part_type, volume_start)
                 if part_type is not None else "superfloppy (volume at LBA 0)")
        print("      %s: FAT%d, %d clusters of %d bytes, %s%s"
              % (os.path.basename(image), variant, clusters, spc * SECTOR_SIZE, where, extra))
        print("      root: DOCS/ + BIN/ (read-only, %d programs)" % program_count)


COMMANDS = {
    "kernel": (cmd_kernel, (3, 4, 5)),
    "program": (cmd_program, (2,)),
    "boot": (cmd_boot, (3,)),
    "disk": (cmd_disk, (1,)),
}


def main(argv):
    if len(argv) < 2 or argv[1] not in COMMANDS:
        print(__doc__, file=sys.stderr)
        return 2

    handler, allowed = COMMANDS[argv[1]]
    count = len(argv) - 2
    if count not in allowed:
        print("error: %s takes %s argument(s), got %d"
              % (argv[1], "/".join(str(n) for n in allowed), count), file=sys.stderr)
        return 2

    try:
        handler(*argv[2:])
    except LayoutError as error:
        print("\nlayout check FAILED: " + str(error), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
