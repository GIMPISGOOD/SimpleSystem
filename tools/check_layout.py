#!/usr/bin/env python3
"""check_layout.py — 构建期布局断言

这些断言原来散在 build.ps1 里。抽成独立脚本的好处是：不管用 Makefile 还是
PowerShell 构建，走的都是**同一份**检查，不会出现"某个入口少检查了一条"。

三条不变量（对应 README 的"运行时布局"一节）：
  1. .text 的 VMA == 入口符号地址 == boot.asm 里的 KERNEL_BASE
  2. kernel.bin 必须覆盖到最高节区末端（.bss 已按实际长度补零写进镜像）
  3. 内核镜像末端必须留在 0x90000 的引导栈顶之下，否则栈会长进内核数据
程序还有一条：.text 与入口都必须是 0x400000（program_entry 是第一个函数）。

输出刻意只用 ASCII：这些文字要经过 make -> cmd -> 管道，中间任何一层的代码页
不匹配都会变成乱码。中文写在注释和文档里就够了。

子命令:
    kernel  <boot.asm> <kernel.elf> <kernel.bin>
    program <program.elf> <expected-base> [<program.bin>]
    boot    <boot.bin> <kernel.bin> <kernel-base>

退出码: 0 = 全部通过，1 = 断言失败
"""

import os
import re
import subprocess
import sys

KERNEL_STACK_TOP = 0x90000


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


def cmd_kernel(boot_asm, elf, binary):
    base = kernel_base(boot_asm)
    text_vma = check_text_is_entry(elf, base, "kernel")
    if text_vma != base:
        raise LayoutError("kernel: .text at 0x%04X but KERNEL_BASE is 0x%04X"
                          % (text_vma, base))

    sections_end = max(vma + size for _, size, vma in sections(elf))
    actual = os.path.getsize(binary)
    expected = sections_end - text_vma
    if actual != expected:
        raise LayoutError("kernel.bin size mismatch: actual %d, expected %d"
                          " (image does not cover every section)" % (actual, expected))
    print("      kernel.bin %d bytes, covers up to 0x%04X (zero-filled .bss included)"
          % (actual, sections_end))

    if sections_end >= KERNEL_STACK_TOP:
        raise LayoutError("kernel image ends at 0x%04X, past the boot stack top 0x%04X"
                          " (the stack would overwrite kernel data)"
                          % (sections_end, KERNEL_STACK_TOP))


def cmd_program(elf, expected_base, binary=None):
    expected = int(expected_base, 16)
    check_text_is_entry(elf, expected, "program")
    if binary:
        print("      %s %d bytes @ 0x%04X"
              % (os.path.basename(binary), os.path.getsize(binary), expected))


def cmd_boot(boot_bin, kernel_bin, base):
    kernel_base_value = int(base, 16)
    expected = (kernel_base_value - 0x7C00) + os.path.getsize(kernel_bin)
    actual = os.path.getsize(boot_bin)
    if actual != expected:
        raise LayoutError("boot.bin size mismatch: actual %d, expected %d"
                          " (loader + kernel.bin)" % (actual, expected))
    print("      boot.bin %d bytes (loader + kernel.bin)" % actual)


COMMANDS = {
    "kernel": (cmd_kernel, (3,)),
    "program": (cmd_program, (2, 3)),
    "boot": (cmd_boot, (3,)),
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
