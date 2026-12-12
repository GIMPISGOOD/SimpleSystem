#!/usr/bin/env python3
"""mkdisk.py — 把一个目录打包成 FAT16 磁盘镜像

用法:
    python tools/mkdisk.py --src fsroot --out build/disk.img

支持:
  * 任意深度的目录树；
  * 长文件名（VFAT LFN），短名别名按 Windows 的规则自动派生（NAME~1.TXT）；
  * 固定时间戳，保证同样输入产生逐字节相同的镜像。

约束（与内核实现保持一致）:
  * 文件名最长 63 个字符，且必须是 ASCII —— VGA 字体没有中文字形；
  * 目录树里不区分大小写，重名会直接报错。

不依赖任何第三方库。生成结果可以用 7-Zip 或 Linux 的 mount 独立校验。
"""

import argparse
import os
import struct
import sys

SECTOR_SIZE = 512
RESERVED_SECTORS = 1
NUM_FATS = 2
ROOT_ENTRIES = 512
SECTORS_PER_CLUSTER = 4          # 2048 字节/簇

ATTR_READ_ONLY = 0x01
ATTR_ARCHIVE = 0x20
ATTR_DIRECTORY = 0x10
ATTR_VOLUME_ID = 0x08
ATTR_LFN = 0x0F

FAT16_MIN_CLUSTERS = 4085
FAT16_MAX_CLUSTERS = 65524

# 固定时间戳: 2026-01-01 00:00:00
FAT_DATE = ((2026 - 1980) << 9) | (1 << 5) | 1

NAME_MAX = 63
ALLOWED = set("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_$~!#%&'()-@^`{}")

# LFN 条目里 13 个 UTF-16 码元的位置
LFN_OFFSETS = [1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30]


class Entry:
    """目录树中的一个节点"""

    def __init__(self, name, is_dir, data=b""):
        self.name = name            # 展示用名字（可能是长名）
        self.is_dir = is_dir
        self.data = data
        self.children = []
        self.short = b""            # 11 字节短名
        self.lfn = []               # LFN 目录项（已按写入顺序排好）
        self.cluster = 0
        self.cluster_count = 0

    @property
    def size(self):
        return 0 if self.is_dir else len(self.data)

    @property
    def slots(self):
        """占用的目录项个数：LFN 条目 + 短名条目"""
        return len(self.lfn) + 1


# ------------------------------------------------------------------ 短名

def sanitize(text: str) -> str:
    return "".join(c if c in ALLOWED else "_" for c in text.upper())


def split_name(filename: str):
    dot = filename.rfind(".")
    if dot < 0:
        base, ext = filename, ""
    else:
        base, ext = filename[:dot], filename[dot + 1:]
    base = sanitize(base) or "_"
    ext = sanitize(ext)
    return base, ext


def is_plain_83(filename: str) -> bool:
    """名字本身就是合法的、全大写的 8.3，此时不需要 LFN"""
    dot = filename.rfind(".")
    if dot < 0:
        base, ext = filename, ""
    else:
        base, ext = filename[:dot], filename[dot + 1:]
    if not base or len(base) > 8 or len(ext) > 3:
        return False
    if dot >= 0 and "." in base:
        return False
    return all(c in ALLOWED for c in base + ext)


def pack11(base: str, ext: str) -> bytes:
    return (base.ljust(8)[:8] + ext.ljust(3)[:3]).encode("ascii")


def short_text(short11: bytes) -> str:
    base = short11[:8].decode("ascii").rstrip()
    ext = short11[8:].decode("ascii").rstrip()
    return base if not ext else f"{base}.{ext}"


def make_short(filename: str, taken: set):
    """返回 (11 字节短名, 是否需要 LFN)"""
    if is_plain_83(filename):
        base, ext = split_name(filename)
        candidate = pack11(base, ext)
        if candidate not in taken:
            return candidate, False

    base, ext = split_name(filename)
    for number in range(1, 100):
        digits = str(number)
        prefix_len = 8 - 1 - len(digits)
        stem = base[:prefix_len].ljust(prefix_len, "_")
        candidate = pack11(f"{stem}~{digits}", ext)
        if candidate not in taken:
            return candidate, True
    raise ValueError(f"同名文件太多，无法为 {filename} 生成短名")


# ------------------------------------------------------------------ LFN

def lfn_checksum(short11: bytes) -> int:
    total = 0
    for byte in short11:
        total = (((total & 1) << 7) + (total >> 1) + byte) & 0xFF
    return total


def build_lfn(name: str, short11: bytes) -> list:
    data = name.encode("ascii")
    chunks = (len(data) + 12) // 13
    checksum = lfn_checksum(short11)
    entries = []

    for ordinal in range(chunks, 0, -1):        # 高序号在前，紧贴短名条目
        entry = bytearray(32)
        entry[0] = ordinal | (0x40 if ordinal == chunks else 0x00)
        entry[11] = ATTR_LFN
        entry[13] = checksum
        for index, offset in enumerate(LFN_OFFSETS):
            position = (ordinal - 1) * 13 + index
            char = data[position] if position < len(data) else 0
            entry[offset] = char
            entry[offset + 1] = 0
        entries.append(bytes(entry))
    return entries


# ------------------------------------------------------------------ 扫描

def validate(path: str, name: str):
    if len(name) > NAME_MAX:
        raise ValueError(f"文件名超过 {NAME_MAX} 字符: {name}")
    try:
        name.encode("ascii")
    except UnicodeEncodeError:
        raise ValueError(f"文件名必须是 ASCII（VGA 字体没有中文字形）: {name}")


def scan_directory(path: str, taken=None) -> list:
    """扫描一个目录。taken 由调用方传入时，短名查重可以跨目录进行。"""
    entries = []
    if taken is None:
        taken = set()

    for name in sorted(os.listdir(path)):
        validate(path, name)
        short, needs_lfn = make_short(name, taken)
        taken.add(short)

        full = os.path.join(path, name)
        if os.path.isdir(full):
            entry = Entry(name, True)
            entry.children = scan_directory(full)
        elif os.path.isfile(full):
            with open(full, "rb") as handle:
                entry = Entry(name, False, handle.read())
        else:
            raise ValueError(f"不支持的文件类型: {full}")

        entry.short = short
        if needs_lfn or short_text(short) != name:
            entry.lfn = build_lfn(name, short)
        entries.append(entry)

    return entries


# ------------------------------------------------------------------ 目录项

def make_dirent(name: bytes, attr: int, cluster: int, size: int) -> bytes:
    return struct.pack(
        "<11sBBBHHHHHHHI",
        name,
        attr,
        0,                  # NT 保留
        0,                  # 创建时间(十分之一秒)
        0,                  # 创建时间
        FAT_DATE,           # 创建日期
        FAT_DATE,           # 最后访问日期
        0,                  # 起始簇号高 16 位
        0,                  # 修改时间
        FAT_DATE,           # 修改日期
        cluster & 0xFFFF,   # 起始簇号低 16 位
        size,
    )


def entry_bytes(entry: Entry) -> list:
    """一个子项在目录里占用的全部 32 字节条目（LFN 在前，短名在后）

    随盘内容一律打上只读位（0x01）：这些是"系统文件"，内核会拒绝 rm/覆盖。
    想改它们得改 fsroot/ 重新构建——这正是防止手滑删掉文档的目的。
    """
    blocks = list(entry.lfn)
    attr = ATTR_DIRECTORY if entry.is_dir else ATTR_ARCHIVE
    blocks.append(make_dirent(
        entry.short,
        attr | ATTR_READ_ONLY,
        entry.cluster,
        entry.size))
    return blocks


# ------------------------------------------------------------------ 组镜像

def build_image(root_entries: list, total_sectors: int) -> bytes:
    root_dir_sectors = (ROOT_ENTRIES * 32 + SECTOR_SIZE - 1) // SECTOR_SIZE

    fat_sectors = 1
    for _ in range(16):
        data_sectors = (total_sectors - RESERVED_SECTORS
                        - NUM_FATS * fat_sectors - root_dir_sectors)
        if data_sectors <= 0:
            raise ValueError("镜像太小")
        clusters = data_sectors // SECTORS_PER_CLUSTER
        needed = ((clusters + 2) * 2 + SECTOR_SIZE - 1) // SECTOR_SIZE
        if needed == fat_sectors:
            break
        fat_sectors = needed
    else:
        raise RuntimeError("FAT 大小计算未收敛")

    if not (FAT16_MIN_CLUSTERS <= clusters <= FAT16_MAX_CLUSTERS):
        raise ValueError(
            f"簇数 {clusters} 不在 FAT16 范围 "
            f"[{FAT16_MIN_CLUSTERS}, {FAT16_MAX_CLUSTERS}]，请调整镜像大小或簇大小")

    fat_start = RESERVED_SECTORS
    root_start = fat_start + NUM_FATS * fat_sectors
    data_start = root_start + root_dir_sectors
    cluster_bytes = SECTORS_PER_CLUSTER * SECTOR_SIZE

    root_used = 1 + sum(entry.slots for entry in root_entries)   # 1 = 卷标
    if root_used > ROOT_ENTRIES:
        raise ValueError(f"根目录项超过 {ROOT_ENTRIES} 个")

    # ---- 分配簇 ----
    next_cluster = 2
    flat = []

    def allocate(entry: Entry):
        nonlocal next_cluster
        if entry.is_dir:
            used = (2 + sum(child.slots for child in entry.children)) * 32
            entry.cluster_count = max(1, (used + cluster_bytes - 1) // cluster_bytes)
        else:
            entry.cluster_count = max(1, (entry.size + cluster_bytes - 1) // cluster_bytes)
        entry.cluster = next_cluster
        next_cluster += entry.cluster_count
        flat.append(entry)
        if entry.is_dir:
            for child in entry.children:
                allocate(child)

    for entry in root_entries:
        allocate(entry)

    if next_cluster - 2 > clusters:
        raise ValueError("内容超出镜像容量")

    # ---- FAT ----
    fat = [0] * (clusters + 2)
    fat[0] = 0xFFF8
    fat[1] = 0xFFFF
    for entry in flat:
        for i in range(entry.cluster_count):
            cluster = entry.cluster + i
            fat[cluster] = 0xFFFF if i == entry.cluster_count - 1 else cluster + 1

    image = bytearray(total_sectors * SECTOR_SIZE)

    def write_at(offset: int, payload: bytes):
        image[offset:offset + len(payload)] = payload

    # ---- 引导扇区 + BPB ----
    boot = bytearray(SECTOR_SIZE)
    boot[0:3] = b"\xEB\x3C\x90"
    boot[3:11] = b"SYSTEMFS"
    total16 = total_sectors if total_sectors < 0x10000 else 0
    total32 = 0 if total16 else total_sectors
    struct.pack_into("<HBHBHHBHHHII", boot, 0x0B,
                     SECTOR_SIZE, SECTORS_PER_CLUSTER, RESERVED_SECTORS,
                     NUM_FATS, ROOT_ENTRIES, total16, 0xF8, fat_sectors,
                     32, 64, 0, total32)
    struct.pack_into("<BBBI11s8s", boot, 0x24,
                     0x80, 0, 0x29, 0x5A5A1234, b"SYSTEM     ", b"FAT16   ")
    boot[0x1FE:0x200] = b"\x55\xAA"
    write_at(0, bytes(boot))

    # ---- 两份 FAT ----
    fat_bytes = bytearray(fat_sectors * SECTOR_SIZE)
    for index, value in enumerate(fat):
        struct.pack_into("<H", fat_bytes, index * 2, value)
    for copy in range(NUM_FATS):
        write_at((fat_start + copy * fat_sectors) * SECTOR_SIZE, bytes(fat_bytes))

    # ---- 根目录 ----
    root_dir = bytearray(root_dir_sectors * SECTOR_SIZE)
    offset = 0
    root_dir[0:32] = make_dirent(b"SYSTEM     ", ATTR_VOLUME_ID, 0, 0)
    offset = 32
    for entry in root_entries:
        for block in entry_bytes(entry):
            root_dir[offset:offset + 32] = block
            offset += 32
    write_at(root_start * SECTOR_SIZE, bytes(root_dir))

    # ---- 数据区 ----
    def cluster_offset(cluster: int) -> int:
        return (data_start + (cluster - 2) * SECTORS_PER_CLUSTER) * SECTOR_SIZE

    for entry in flat:
        if not entry.is_dir:
            continue
        payload = bytearray(entry.cluster_count * cluster_bytes)
        offset = 0
        payload[offset:offset + 32] = make_dirent(b".          ", ATTR_DIRECTORY, entry.cluster, 0)
        offset += 32
        payload[offset:offset + 32] = make_dirent(b"..         ", ATTR_DIRECTORY, 0, 0)
        offset += 32
        for child in entry.children:
            for block in entry_bytes(child):
                payload[offset:offset + 32] = block
                offset += 32
        write_at(cluster_offset(entry.cluster), bytes(payload))

    for entry in flat:
        if entry.is_dir:
            continue
        padded = entry.data + b"\x00" * (entry.cluster_count * cluster_bytes - entry.size)
        write_at(cluster_offset(entry.cluster), padded)

    # 修正子目录里 '..' 指向的父目录簇号
    for entry in flat:
        if not entry.is_dir:
            continue
        parent = find_parent(root_entries, entry)
        parent_cluster = parent.cluster if parent is not None else 0
        if parent_cluster:
            base = cluster_offset(entry.cluster)
            image[base + 32:base + 64] = make_dirent(
                b"..         ", ATTR_DIRECTORY, parent_cluster, 0)

    return bytes(image)


def find_parent(roots: list, target: Entry):
    stack = [(node, None) for node in roots]
    while stack:
        node, parent = stack.pop()
        if node is target:
            return parent
        if node.is_dir:
            for child in node.children:
                stack.append((child, node))
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description="生成 FAT16 磁盘镜像")
    parser.add_argument("--src", required=True, action="append",
                        help="源目录，可以给多次（后给的会合并进同一个根目录）")
    parser.add_argument("--out", required=True, help="输出镜像路径")
    parser.add_argument("--size-mb", type=int, default=16, help="镜像大小(MiB)，默认 16")
    args = parser.parse_args()

    for root in args.src:
        if not os.path.isdir(root):
            print(f"error: source directory not found: {root}", file=sys.stderr)
            return 1

    try:
        # 多个 --src 合并成同一个根目录；短名查重要跨目录共享，
        # 否则两个目录里的同名文件会生成相同的 8.3 别名。
        entries = []
        taken = set()
        seen = set()
        for root in args.src:
            for entry in scan_directory(root, taken):
                key = entry.name.lower()
                if key in seen:
                    raise ValueError(f"多个 --src 中存在重名项: {entry.name}")
                seen.add(key)
                entries.append(entry)
        entries.sort(key=lambda item: item.name.lower())
        total_sectors = args.size_mb * 1024 * 1024 // SECTOR_SIZE
        image = build_image(entries, total_sectors)
    except (ValueError, OSError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "wb") as handle:
        handle.write(image)

    print(f"wrote {args.out} ({len(image) // 1024} KiB, {len(image)} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
