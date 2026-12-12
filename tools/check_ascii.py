#!/usr/bin/env python3
"""check_ascii.py — 检查内核里会被打印的字符串是否都是 ASCII

VGA 文本模式只有 8x16 的 ASCII/CP437 字形，没有中文字符。如果 kprintf 的
格式串里出现中文，UTF-8 字节会被原样写进显存，显示成一串乱码。

这个检查只针对字符串字面量，注释里的中文完全允许（也确实是这么写的），
所以必须先剥掉注释再扫描，否则会误报。

用法:
    python tools/check_ascii.py kernel programs
退出码: 0 = 干净, 1 = 发现问题
"""

import pathlib
import re
import sys

STRING_WITH_NON_ASCII = re.compile(r'"[^"\n]*[^\x00-\x7f][^"\n]*"')


def strip_comments(source: str) -> str:
    """把 // 和 /* */ 注释替换成空白，但保留字符串字面量原样

    保留换行符，这样报告出来的行号和源文件一致。
    """
    out = []
    i = 0
    n = len(source)

    while i < n:
        ch = source[i]

        if ch == "/" and i + 1 < n and source[i + 1] == "/":
            while i < n and source[i] != "\n":
                i += 1
        elif ch == "/" and i + 1 < n and source[i + 1] == "*":
            i += 2
            while i + 1 < n and not (source[i] == "*" and source[i + 1] == "/"):
                if source[i] == "\n":
                    out.append("\n")
                i += 1
            i += 2
        elif ch in "\"'":
            quote = ch
            out.append(ch)
            i += 1
            while i < n and source[i] != quote:
                if source[i] == "\\" and i + 1 < n:
                    out.append(source[i])
                    i += 1
                if source[i] == "\n":
                    out.append("\n")
                out.append(source[i])
                i += 1
            if i < n:
                out.append(source[i])
                i += 1
        else:
            out.append(ch)
            i += 1

    return "".join(out)


def main() -> int:
    if len(sys.argv) < 2:
        print("usage: check_ascii.py <source-dir>...", file=sys.stderr)
        return 2

    roots = [pathlib.Path(argument) for argument in sys.argv[1:]]
    for root in roots:
        if not root.is_dir():
            print(f"error: no such directory: {root}", file=sys.stderr)
            return 2

    problems = 0
    files = []
    for root in roots:
        files += sorted(list(root.rglob("*.c")) + list(root.rglob("*.h")))

    for path in files:
        source = path.read_text(encoding="utf-8", errors="replace")
        stripped = strip_comments(source)
        for line_no, line in enumerate(stripped.splitlines(), start=1):
            for match in STRING_WITH_NON_ASCII.finditer(line):
                print(f"{path}:{line_no}: {match.group(0)}")
                problems += 1

    if problems:
        print(f"\n{problems} non-ASCII string literal(s) found. "
              f"The VGA font has no CJK glyphs; use ASCII.", file=sys.stderr)
        return 1

    print(f"OK: {len(files)} files, all string literals are ASCII")
    return 0


if __name__ == "__main__":
    sys.exit(main())
