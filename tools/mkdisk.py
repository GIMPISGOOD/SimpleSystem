#!/usr/bin/env python3
"""mkdisk.py — 把一个目录打包成 FAT16 磁盘镜像

用法:
    python tools/mkdisk.py --src fsroot --out build/disk.img

设计约束（有意保持最小可用）:
  * 只生成 8.3 短文件名，遇到长文件名直接报错，避免生成内核读不出来的镜像；
  * 目录树任意深度，但只写短名目录项（不生成 LFN 项）；
  * 时间戳固定，保证同样输入产生逐字节相同的镜像；
  * 不依赖任何第三方库，只用标准库。

生成结果可用 7-Zip 或 Linux 的 mount 独立校验，见 build.ps1 的校验步骤。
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

ATTR_ARCHIVE = 0x20
ATTR_DIRECTORY = 0x10
ATTR_VOLUME_ID = 0x08

FAT16_MIN_CLUSTERS = 4085
FAT16_MAX_CLUSTERS = 65524

# 固定时间戳: 2026-01-01 00:00:00
FAT_DATE = ((2026 - 1980) << 9) | (1 << 5) | 1

ALLOWED_NAME_CHARS = set("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_$~!#%&'()-@^`{}")


class Entry:
    """目录树中的一个节点（文件或目录）"""

    def __init__(self, name, is_dir, data=b""):
        self.name = name            # 8.3 形式，如 "README  TXT"
        self.is_dir = is_dir
        self.data = data
        self.children = []
        self.cluster = 0
        self.cluster_count = 0

    @property
    def size(self):
        return 0 if self.is_dir else len(self.data)


def to_short_name(filename: str) -> str:
    """把 "readme.txt" 转成 FAT 的 11 字节短名 "README  TXT" """
    if filename.startswith("."):
        raise ValueError(f"不支持的隐藏文件名: {filename}")

    base, dot, ext = filename.rpartition(".")
    if not dot:
        base, ext = filename, ""

    base = base.upper()
    ext = ext.upper()

    if not base:
        raise ValueError(f"文件名为空: {filename}")
    if len(base) > 8:
        raise ValueError(f"主文件名超过 8 个字符（不支持长文件名）: {filename}")
    if len(ext) > 3:
        raise ValueError(f"扩展名超过 3 个字符（不支持长文件名）: {filename}")
    for ch in base + ext:
        if ch not in ALLOWED_NAME_CHARS:
            raise ValueError(f"文件名含非法字符 {ch!r}: {filename}")

    return base.ljust(8) + ext.ljust(3)


def scan_directory(path: str) -> list:
    """递归扫描目录，返回 Entry 列表（按名字排序以保证确定性）"""
    entries = []
    for name in sorted(os.listdir(path)):
        full = os.path.join(path, name)
        short = to_short_name(name)
        if os.path.isdir(full):
            entry = Entry(short, True)
            entry.children = scan_directory(full)
        elif os.path.isfile(full):
            with open(full, "rb") as handle:
                entry = Entry(short, False, handle.read())
        else:
            raise ValueError(f"不支持的文件类型: {full}")
        entries.append(entry)
    return entries


def make_dirent(name: str, attr: int, cluster: int, size: int) -> bytes:
    """32 字节目录项，字段顺序严格按 FAT 规范"""
    return struct.pack(
        "<11sBBBHHHHHHHI",
        name.encode("ascii"),
        attr,               # 属性
        0,                  # NT 保留
        0,                  # 创建时间(十分之一秒)
        0,                  # 创建时间
        FAT_DATE,           # 创建日期
        FAT_DATE,           # 最后访问日期
        0,                  # 起始簇号高 16 位（FAT16 恒为 0）
        0,                  # 修改时间
        FAT_DATE,           # 修改日期
        cluster & 0xFFFF,   # 起始簇号低 16 位
        size,               # 文件大小
    )


def build_image(root_entries: list, total_sectors: int) -> bytes:
    root_dir_sectors = (ROOT_ENTRIES * 32 + SECTOR_SIZE - 1) // SECTOR_SIZE

    # FAT 表大小需要迭代求解（它自己占用的空间会影响可用簇数）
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

    # ---- 分配簇 ----
    next_cluster = 2
    flat = []                                   # 需要写数据的节点（非根目录）

    def allocate(entry: Entry):
        nonlocal next_cluster
        if entry.is_dir:
            used = (2 + len(entry.children)) * 32       # '.' '..' + 子项
            entry.cluster_count = max(1, (used + cluster_bytes - 1) // cluster_bytes)
        else:
            entry.cluster_count = max(1, (entry.size + cluster_bytes - 1) // cluster_bytes)
        entry.cluster = next_cluster
        next_cluster += entry.cluster_count
        if entry.cluster_count > 0:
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

    # ---- 镜像缓冲区 ----
    image = bytearray(total_sectors * SECTOR_SIZE)

    def write_at(offset: int, payload: bytes):
        image[offset:offset + len(payload)] = payload

    # 引导扇区 + BPB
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

    # 两份 FAT
    fat_bytes = bytearray(fat_sectors * SECTOR_SIZE)
    for index, value in enumerate(fat):
        struct.pack_into("<H", fat_bytes, index * 2, value)
    for copy in range(NUM_FATS):
        write_at((fat_start + copy * fat_sectors) * SECTOR_SIZE, bytes(fat_bytes))

    # 根目录
    root_dir = bytearray(root_dir_sectors * SECTOR_SIZE)
    offset = 0
    vol = make_dirent("SYSTEM     ", ATTR_VOLUME_ID, 0, 0)
    root_dir[offset:offset + 32] = vol
    offset += 32
    for entry in root_entries:
        root_dir[offset:offset + 32] = make_dirent(
            entry.name,
            ATTR_DIRECTORY if entry.is_dir else ATTR_ARCHIVE,
            entry.cluster,
            entry.size)
        offset += 32
    write_at(root_start * SECTOR_SIZE, bytes(root_dir))

    # 数据区
    def cluster_offset(cluster: int) -> int:
        return (data_start + (cluster - 2) * SECTORS_PER_CLUSTER) * SECTOR_SIZE

    def write_directory(entry: Entry):
        payload = bytearray(entry.cluster_count * cluster_bytes)
        offset = 0
        parent_cluster = 0
        payload[offset:offset + 32] = make_dirent(
            ".          ", ATTR_DIRECTORY, entry.cluster, 0)
        offset += 32
        payload[offset:offset + 32] = make_dirent(
            "..         ", ATTR_DIRECTORY, parent_cluster, 0)
        offset += 32
        for child in entry.children:
            payload[offset:offset + 32] = make_dirent(
                child.name,
                ATTR_DIRECTORY if child.is_dir else ATTR_ARCHIVE,
                child.cluster,
                child.size)
            offset += 32
        write_at(cluster_offset(entry.cluster), bytes(payload))

    # 先写所有目录，再写文件；'..' 的簇号在写之前统一修正
    for entry in flat:
        if entry.is_dir:
            write_directory(entry)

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
        base = cluster_offset(entry.cluster)
        if parent_cluster:
            image[base + 32:base + 64] = make_dirent(
                "..         ", ATTR_DIRECTORY, parent_cluster, 0)

    return bytes(image)


def find_parent(roots: list, target: Entry):
    """返回 target 的父节点；target 挂在根目录下时返回 None"""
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
    parser.add_argument("--src", required=True, help="源目录")
    parser.add_argument("--out", required=True, help="输出镜像路径")
    parser.add_argument("--size-mb", type=int, default=16, help="镜像大小(MiB)，默认 16")
    args = parser.parse_args()

    if not os.path.isdir(args.src):
        print(f"error: source directory not found: {args.src}", file=sys.stderr)
        return 1

    try:
        entries = scan_directory(args.src)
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
