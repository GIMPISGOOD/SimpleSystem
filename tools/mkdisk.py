#!/usr/bin/env python3
"""mkdisk.py — 把一个目录打包成 FAT16 或 FAT32 磁盘镜像

用法:
    python tools/mkdisk.py --src fsroot --src BIN=build/programs --out build/disk.img
    python tools/mkdisk.py --fat 16 --size-mb 16 --out build/disk16.img

默认按 FAT32 打包：MBR 分区表、64 MiB、512 字节簇、32 个保留扇区、
FSInfo 与备份引导扇区齐全。--fat 16 生成老式的 superfloppy（无分区表，
卷从 LBA 0 开始），它同时是内核"两种卷形态都能挂载"的回归样本。

支持:
  * 任意深度的目录树；
  * 长文件名（VFAT LFN），最长 255 个字符，短名别名按 Windows 的规则派生
    （NAME~1.TXT）；
  * 固定时间戳，保证同样输入产生逐字节相同的镜像。

约束（与内核实现保持一致）:
  * 文件名最长 255 个字符，且必须是 ASCII —— VGA 字体没有中文字形；
  * 目录树里不区分大小写，重名会直接报错；
  * 簇数必须落在所选变体的范围内（FAT32 至少要 65525 个簇，这是规范的硬要求）。

不依赖任何第三方库。生成结果可以用 7-Zip 或 Linux 的 mount 独立校验。
"""

import argparse
import os
import struct
import sys

SECTOR_SIZE = 512

# 变体相关的默认几何
FAT16_MIN_CLUSTERS = 4085
FAT16_MAX_CLUSTERS = 65524
FAT32_MIN_CLUSTERS = 65525
FAT32_MAX_CLUSTERS = 0x0FFFFFF5

DEFAULT_SIZE_MB = {16: 16, 32: 64}
DEFAULT_SPC = {16: 4, 32: 1}             # 2048 B/簇 vs 512 B/簇
DEFAULT_RESERVED = {16: 1, 32: 32}       # FAT32 的 1 = FSInfo，6 = 备份引导
DEFAULT_ROOT_ENTRIES = {16: 512, 32: 0}  # FAT32 的根目录是簇链，没有固定区
NUM_FATS = 2
MBR_START_LBA = 2048                     # 1 MiB 对齐

FSINFO_SECTOR = 1
BACKUP_BOOT_SECTOR = 6
BACKUP_FSINFO_SECTOR = 7

FSINFO_LEAD = 0x41615252
FSINFO_STRUCT = 0x61417272
FSINFO_TRAIL = 0xAA550000

MBR_TYPE_FAT16_LBA = 0x0E
MBR_TYPE_FAT32_LBA = 0x0C
# 分区表里的 CHS 字段：几何按 255 磁头 / 63 扇区算，超过 1023 柱面就填上限
MBR_HEADS = 255
MBR_SECTORS = 63
MBR_MAX_CYLINDER = 1023

ATTR_READ_ONLY = 0x01
ATTR_ARCHIVE = 0x20
ATTR_DIRECTORY = 0x10
ATTR_VOLUME_ID = 0x08
ATTR_LFN = 0x0F

# 固定时间戳: 2026-01-01 00:00:00
FAT_DATE = ((2026 - 1980) << 9) | (1 << 5) | 1
VOLUME_ID = 0x5A5A1234

NAME_MAX = 255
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
        self.read_only = False      # 目录是否带只读位（只有 --src NAME=PATH 的目标目录）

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

def validate(name: str):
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
        validate(name)
        short, needs_lfn = make_short(name, taken)
        taken.add(short)

        full = os.path.join(path, name)
        if os.path.isdir(full):
            entry = Entry(name, True)
            entry.children = scan_directory(full)
            # 记下这个目录已经用掉的短名/名字：后面再有 --src 合并进同一目录时
            # 要接着查重（短名是每个目录各自的名字空间）。
            entry.taken = set(child.short for child in entry.children)
            entry.seen = set(child.name.lower() for child in entry.children)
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


def make_dir_node(name=""):
    """卷内目录的构建状态：就是一个 Entry(is_dir)，外加短名占用与名字查重集合。"""
    node = Entry(name, True)
    node.taken = set()
    node.seen = set()
    return node


def scan_into(node, path):
    """把宿主目录 path 的内容合并进卷内目录节点 node（短名在同一目录内查重）。"""
    for entry in scan_directory(path, node.taken):
        key = entry.name.lower()
        if key in node.seen:
            raise ValueError(f"卷内同一目录出现重名项: {entry.name}")
        node.seen.add(key)
        node.children.append(entry)


def ensure_dir(root_node, dest):
    """按 'A/B/C' 在卷内建出（或找到）目录，返回该目录节点。"""
    node = root_node
    for part in dest.split("/"):
        if not part or part in (".", ".."):
            raise ValueError(f"非法的目的目录: {dest!r}")
        validate(part)
        key = part.lower()
        found = None
        for child in node.children:
            if child.is_dir and child.name.lower() == key:
                found = child
                break
        if found is not None:
            node = found
            continue
        if key in node.seen:
            raise ValueError(f"卷内同一目录重名: {part}")
        short, needs_lfn = make_short(part, node.taken)
        node.taken.add(short)
        entry = Entry(part, True)
        entry.short = short
        if needs_lfn or short_text(short) != part:
            entry.lfn = build_lfn(part, short)
        entry.taken = set()
        entry.seen = set()
        node.seen.add(key)
        node.children.append(entry)
        node = entry
    # 目标目录本身带只读位：--src BIN=... 装出来的 BIN 拒绝增删改，
    # 而 fsroot/ 里自带的 DOCS 保持可写（里面的文件依旧是只读的）。
    node.read_only = True
    return node


# ------------------------------------------------------------------ 目录项

def make_dirent(name: bytes, attr: int, cluster: int, size: int) -> bytes:
    """32 字节目录项。簇号写满 32 位：FAT32 的簇号可能超过 65535。"""
    return struct.pack(
        "<11sBBBHHHHHHHI",
        name,
        attr,
        0,                    # NT 保留
        0,                    # 创建时间(十分之一秒)
        0,                    # 创建时间
        FAT_DATE,             # 创建日期
        FAT_DATE,             # 最后访问日期
        (cluster >> 16) & 0xFFFF,   # 起始簇号高 16 位
        0,                    # 修改时间
        FAT_DATE,             # 修改日期
        cluster & 0xFFFF,     # 起始簇号低 16 位
        size,
    )


def entry_bytes(entry: Entry) -> list:
    """一个子项在目录里占用的全部 32 字节条目（LFN 在前，短名在后）

    文件一律打上只读位（0x01）：这些是"系统文件"，内核会拒绝 rm/覆盖。
    目录默认不带只读位，只有 --src NAME=PATH 的目标目录（如 BIN）才带——
    内核拒绝在只读目录里创建/删除/改名条目。
    """
    blocks = list(entry.lfn)
    if entry.is_dir:
        attr = ATTR_DIRECTORY | (ATTR_READ_ONLY if entry.read_only else 0)
    else:
        attr = ATTR_ARCHIVE | ATTR_READ_ONLY
    blocks.append(make_dirent(
        entry.short,
        attr,
        entry.cluster,
        entry.size))
    return blocks


# ------------------------------------------------------------------ 几何

class Geometry:
    """卷几何。fat_sectors 要迭代求解：FAT 自身的大小取决于簇数，
    而簇数又取决于（保留区 + 各份 FAT + 根目录区）之后还剩多少扇区。"""

    def __init__(self, fat_bits, total_sectors, volume_start,
                 sectors_per_cluster, reserved_sectors, num_fats, root_entries):
        self.fat_bits = fat_bits
        self.total_sectors = total_sectors
        self.volume_start = volume_start
        self.sectors_per_cluster = sectors_per_cluster
        self.reserved_sectors = reserved_sectors
        self.num_fats = num_fats
        self.root_entries = root_entries
        self.entry_bytes = 4 if fat_bits == 32 else 2
        self.cluster_bytes = sectors_per_cluster * SECTOR_SIZE
        self.root_dir_sectors = (root_entries * 32 + SECTOR_SIZE - 1) // SECTOR_SIZE

        fat_sectors = 1
        for _ in range(64):
            data_sectors = (total_sectors - reserved_sectors
                            - num_fats * fat_sectors - self.root_dir_sectors)
            if data_sectors <= 0:
                raise ValueError("镜像太小，装不下保留区与 FAT")
            clusters = data_sectors // sectors_per_cluster
            needed = ((clusters + 2) * self.entry_bytes + SECTOR_SIZE - 1) // SECTOR_SIZE
            if needed <= fat_sectors:
                break
            fat_sectors = needed
        else:
            raise RuntimeError("FAT 大小计算未收敛")

        self.fat_sectors = fat_sectors
        self.fat_start = reserved_sectors
        self.root_start = self.fat_start + num_fats * fat_sectors
        self.data_start = self.root_start + self.root_dir_sectors
        self.cluster_count = (total_sectors - self.data_start) // sectors_per_cluster
        self.root_cluster = 2 if fat_bits == 32 else 0

    def check_variant(self):
        if self.fat_bits == 32:
            low, high = FAT32_MIN_CLUSTERS, FAT32_MAX_CLUSTERS
        else:
            low, high = FAT16_MIN_CLUSTERS, FAT16_MAX_CLUSTERS
        if not (low <= self.cluster_count <= high):
            raise ValueError(
                f"簇数 {self.cluster_count} 不在 FAT{self.fat_bits} 范围 "
                f"[{low}, {high}]，请调整镜像大小或簇大小")

    def cluster_offset(self, cluster: int) -> int:
        """簇在镜像里的字节偏移（绝对偏移，已含卷起点）"""
        return (self.volume_start + self.data_start
                + (cluster - 2) * self.sectors_per_cluster) * SECTOR_SIZE


def chs_bytes(lba: int) -> bytes:
    cylinder = lba // (MBR_HEADS * MBR_SECTORS)
    if cylinder > MBR_MAX_CYLINDER:
        return bytes([0xFE, 0xFF, 0xFF])
    head = (lba // MBR_SECTORS) % MBR_HEADS
    sector = lba % MBR_SECTORS + 1
    return bytes([head,
                  (sector & 0x3F) | ((cylinder >> 2) & 0xC0),
                  cylinder & 0xFF])


# ------------------------------------------------------------------ 组镜像

def build_mbr(geometry: Geometry, part_type: int) -> bytes:
    """分区表 + 一小段"不可引导"的引导代码。

    引导代码只有 4 个字节（cli / hlt / jmp $）：这张盘是数据盘，万一 BIOS
    先去引导它，得停在原地，而不是把分区表当成指令执行下去。"""
    mbr = bytearray(SECTOR_SIZE)
    mbr[0:4] = b"\xFA\xF4\xEB\xFD"
    start = geometry.volume_start
    count = geometry.total_sectors
    end = start + count - 1
    struct.pack_into("<B3sB3sII", mbr, 446,
                     0x00,                    # 不标记活动：它不是引导盘
                     chs_bytes(start), part_type, chs_bytes(end),
                     start, count)
    mbr[510:512] = b"\x55\xAA"
    return bytes(mbr)


def build_boot_sector(geometry: Geometry, label: str) -> bytes:
    boot = bytearray(SECTOR_SIZE)
    boot[0:3] = b"\xEB\x58\x90" if geometry.fat_bits == 32 else b"\xEB\x3C\x90"
    boot[3:11] = b"SYSTEMFS"

    total = geometry.total_sectors
    total16 = total if total < 0x10000 else 0
    total32 = 0 if total16 else total
    fat_size16 = 0 if geometry.fat_bits == 32 else geometry.fat_sectors

    struct.pack_into("<HBHBHHBHHHII", boot, 0x0B,
                     SECTOR_SIZE,
                     geometry.sectors_per_cluster,
                     geometry.reserved_sectors,
                     geometry.num_fats,
                     geometry.root_entries,
                     total16, 0xF8, fat_size16,
                     32, 64,
                     geometry.volume_start,      # hidden_sectors
                     total32)

    if geometry.fat_bits == 32:
        struct.pack_into("<IHHIHH", boot, 0x24,
                         geometry.fat_sectors,   # 0x24 BPB_FATSz32
                         0,                      # 0x28 ExtFlags：镜像两份 FAT
                         0,                      # 0x2A FSVer
                         geometry.root_cluster,  # 0x2C BPB_RootClus
                         FSINFO_SECTOR,          # 0x30 BPB_FSInfo
                         BACKUP_BOOT_SECTOR)     # 0x32 BPB_BkBootSec
        struct.pack_into("<BBBI11s8s", boot, 0x40,
                         0x80, 0, 0x29, VOLUME_ID,
                         label.encode("ascii").ljust(11)[:11], b"FAT32   ")
    else:
        struct.pack_into("<BBBI11s8s", boot, 0x24,
                         0x80, 0, 0x29, VOLUME_ID,
                         label.encode("ascii").ljust(11)[:11], b"FAT16   ")

    boot[510:512] = b"\x55\xAA"
    return bytes(boot)


def build_fsinfo(free_count: int, next_free: int) -> bytes:
    fsinfo = bytearray(SECTOR_SIZE)
    struct.pack_into("<I", fsinfo, 0x00, FSINFO_LEAD)
    struct.pack_into("<I", fsinfo, 0x1E4, FSINFO_STRUCT)
    struct.pack_into("<I", fsinfo, 0x1E8, free_count)
    struct.pack_into("<I", fsinfo, 0x1EC, next_free)
    struct.pack_into("<I", fsinfo, 0x1FC, FSINFO_TRAIL)
    return bytes(fsinfo)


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


def build_image(root_entries: list, geometry: Geometry, label: str,
                mbr_enabled: bool, disk_sectors: int) -> bytes:
    geometry.check_variant()
    cluster_bytes = geometry.cluster_bytes
    eoc = 0x0FFFFFFF if geometry.fat_bits == 32 else 0xFFFF

    # ---- 根目录：FAT32 也要占簇，而且必须是第一个簇（BPB_RootClus = 2） ----
    root_slots = 1 + sum(entry.slots for entry in root_entries)   # 1 = 卷标
    if geometry.fat_bits == 32:
        root_clusters = max(1, (root_slots * 32 + cluster_bytes - 1) // cluster_bytes)
        next_cluster = 2 + root_clusters
    else:
        if root_slots > geometry.root_entries:
            raise ValueError(f"根目录项超过 {geometry.root_entries} 个")
        root_clusters = 0
        next_cluster = 2

    # ---- 分配簇：父目录在前，子项紧随其后，因此每个目录/文件都是连续的一段 ----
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

    if next_cluster - 2 > geometry.cluster_count:
        raise ValueError("内容超出镜像容量")

    # ---- FAT ----
    fat = [0] * (geometry.cluster_count + 2)
    fat[0] = 0x0FFFFFF8 if geometry.fat_bits == 32 else 0xFFF8
    fat[1] = eoc

    def link(first: int, count: int):
        for i in range(count):
            cluster = first + i
            fat[cluster] = eoc if i == count - 1 else cluster + 1

    if root_clusters:
        link(geometry.root_cluster, root_clusters)
    for entry in flat:
        link(entry.cluster, entry.cluster_count)

    # ---- 组装 ----
    image = bytearray(disk_sectors * SECTOR_SIZE)

    def write_at(offset: int, payload: bytes):
        image[offset:offset + len(payload)] = payload

    def write_sectors(lba: int, payload: bytes):
        write_at(lba * SECTOR_SIZE, payload)

    if mbr_enabled:
        part_type = MBR_TYPE_FAT32_LBA if geometry.fat_bits == 32 else MBR_TYPE_FAT16_LBA
        write_sectors(0, build_mbr(geometry, part_type))

    boot = build_boot_sector(geometry, label)
    write_sectors(geometry.volume_start, boot)
    if geometry.fat_bits == 32:
        used_clusters = (next_cluster - 2)
        free_count = geometry.cluster_count - used_clusters
        next_free = next_cluster if free_count > 0 else 0xFFFFFFFF
        fsinfo = build_fsinfo(free_count, next_free)
        write_sectors(geometry.volume_start + FSINFO_SECTOR, fsinfo)
        # 备份引导扇区与备份 FSInfo：Windows 的 chkdsk 会读它们
        write_sectors(geometry.volume_start + BACKUP_BOOT_SECTOR, boot)
        write_sectors(geometry.volume_start + BACKUP_FSINFO_SECTOR, fsinfo)

    # ---- 两份 FAT ----
    fat_bytes = bytearray(geometry.fat_sectors * SECTOR_SIZE)
    for index, value in enumerate(fat):
        struct.pack_into("<I" if geometry.fat_bits == 32 else "<H",
                         fat_bytes, index * geometry.entry_bytes, value)
    for copy in range(geometry.num_fats):
        write_sectors(geometry.volume_start + geometry.fat_start
                      + copy * geometry.fat_sectors, bytes(fat_bytes))

    # ---- 根目录 ----
    if geometry.fat_bits == 32:
        payload = bytearray(root_clusters * cluster_bytes)
        offset = 32
        payload[0:32] = make_dirent(label.encode("ascii").ljust(11)[:11],
                                    ATTR_VOLUME_ID, 0, 0)
        for entry in root_entries:
            for block in entry_bytes(entry):
                payload[offset:offset + 32] = block
                offset += 32
        write_at(geometry.cluster_offset(geometry.root_cluster), bytes(payload))
    else:
        root_dir = bytearray(geometry.root_dir_sectors * SECTOR_SIZE)
        root_dir[0:32] = make_dirent(label.encode("ascii").ljust(11)[:11],
                                     ATTR_VOLUME_ID, 0, 0)
        offset = 32
        for entry in root_entries:
            for block in entry_bytes(entry):
                root_dir[offset:offset + 32] = block
                offset += 32
        write_sectors(geometry.volume_start + geometry.root_start, bytes(root_dir))

    # ---- 子目录内容 ----
    for entry in flat:
        if not entry.is_dir:
            continue
        payload = bytearray(entry.cluster_count * cluster_bytes)
        offset = 0
        payload[offset:offset + 32] = make_dirent(b".          ",
                                                  ATTR_DIRECTORY, entry.cluster, 0)
        offset += 32
        payload[offset:offset + 32] = make_dirent(b"..         ", ATTR_DIRECTORY, 0, 0)
        offset += 32
        for child in entry.children:
            for block in entry_bytes(child):
                payload[offset:offset + 32] = block
                offset += 32
        write_at(geometry.cluster_offset(entry.cluster), bytes(payload))

    # ---- 文件数据 ----
    for entry in flat:
        if entry.is_dir:
            continue
        padded = entry.data + b"\x00" * (entry.cluster_count * cluster_bytes - entry.size)
        write_at(geometry.cluster_offset(entry.cluster), padded)

    # ---- 修正子目录里 '..' 指向的父目录簇号 ----
    for entry in flat:
        if not entry.is_dir:
            continue
        parent = find_parent(root_entries, entry)
        if parent is None:
            continue                              # 根目录下的子目录：'..' = 0 已经写过
        base = geometry.cluster_offset(entry.cluster)
        image[base + 32:base + 64] = make_dirent(b"..         ", ATTR_DIRECTORY,
                                                 parent.cluster, 0)

    return bytes(image)


def main() -> int:
    parser = argparse.ArgumentParser(description="生成 FAT16 / FAT32 磁盘镜像")
    parser.add_argument("--src", required=True, action="append",
                        help="源目录，可以给多次；NAME=PATH 表示放到卷内 NAME 目录"
                             "（NAME 可含 /，自动建中间目录），不带 = 则合并进根目录")
    parser.add_argument("--out", required=True, help="输出镜像路径")
    parser.add_argument("--fat", type=int, choices=(16, 32), default=32,
                        help="FAT 变体，默认 32")
    parser.add_argument("--size-mb", type=int, default=0,
                        help="镜像大小(MiB)；默认 FAT16 = 16，FAT32 = 64")
    parser.add_argument("--sectors-per-cluster", type=int, default=0,
                        help="簇大小(扇区)；默认 FAT16 = 4，FAT32 = 1")
    parser.add_argument("--reserved-sectors", type=int, default=0,
                        help="保留扇区数；默认 FAT16 = 1，FAT32 = 32")
    parser.add_argument("--label", default="SYSTEM", help="卷标，默认 SYSTEM")
    parser.add_argument("--mbr", dest="mbr", action="store_true", default=None,
                        help="写 MBR 分区表（FAT32 默认开，FAT16 默认关）")
    parser.add_argument("--no-mbr", dest="mbr", action="store_false",
                        help="不写分区表（superfloppy，卷从 LBA 0 开始）")
    args = parser.parse_args()

    specs = []
    for spec in args.src:
        if "=" in spec:
            dest, root = spec.split("=", 1)
            dest = dest.strip("/")
            if not dest:
                print("error: empty destination in --src NAME=PATH", file=sys.stderr)
                return 1
        else:
            dest, root = None, spec
        if not os.path.isdir(root):
            print(f"error: source directory not found: {root}", file=sys.stderr)
            return 1
        specs.append((dest, root))

    fat_bits = args.fat
    size_mb = args.size_mb or DEFAULT_SIZE_MB[fat_bits]
    spc = args.sectors_per_cluster or DEFAULT_SPC[fat_bits]
    reserved = args.reserved_sectors or DEFAULT_RESERVED[fat_bits]
    root_entries = DEFAULT_ROOT_ENTRIES[fat_bits]
    mbr_enabled = (fat_bits == 32) if args.mbr is None else args.mbr

    try:
        if spc < 1 or spc > 128 or (spc & (spc - 1)) != 0:
            raise ValueError(f"簇大小必须是 1..128 之间的 2 的幂（扇区），收到 {spc}")
        if fat_bits == 32 and reserved < 32:
            raise ValueError("FAT32 的保留扇区至少 32 个（FSInfo 与备份引导要用）")
        if fat_bits == 16 and root_entries == 0:
            raise ValueError("FAT16 必须有固定的根目录区")

        disk_sectors = size_mb * 1024 * 1024 // SECTOR_SIZE
        if mbr_enabled:
            volume_start = MBR_START_LBA
            # 分区必须放得下（至少几十个扇区）；够不够 FAT32 由 check_variant 说
            if volume_start + 64 > disk_sectors:
                raise ValueError(f"{size_mb} MiB 太小，放不下 1 MiB 对齐的分区")
        else:
            volume_start = 0
        volume_sectors = disk_sectors - volume_start

        geometry = Geometry(fat_bits, volume_sectors, volume_start,
                            spc, reserved, NUM_FATS, root_entries)

        # 多个 --src 合并进各自的目的目录（不带 = 就是根目录）；短名查重在
        # 同一个卷内目录里共享，否则同一目录里的同名文件会生成相同的 8.3 别名。
        root_node = make_dir_node()
        for dest, root in specs:
            target = root_node if dest is None else ensure_dir(root_node, dest)
            scan_into(target, root)
        entries = root_node.children
        entries.sort(key=lambda item: item.name.lower())

        image = build_image(entries, geometry, args.label, mbr_enabled, disk_sectors)
    except (ValueError, OSError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "wb") as handle:
        handle.write(image)

    where = f"MBR at LBA {volume_start}" if mbr_enabled else "superfloppy"
    print(f"wrote {args.out} ({len(image) // 1024} KiB, {len(image)} bytes)")
    print(f"  FAT{fat_bits}, {geometry.cluster_count} clusters of "
          f"{geometry.cluster_bytes} bytes, FAT {geometry.fat_sectors} sectors, {where}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
