#!/usr/bin/env python3
"""mkiso.py — 用 oscdimg 打包 El Torito 引导 ISO

为什么单独成脚本而不写在 Makefile 里：虚拟机常常还挂着上一次的 ISO，这时文件
是只读打开的，删不掉也改不了名。这里重试几次，失败就给一句能看懂的提示，
而不是把 oscdimg 的原始报错甩给用户。

用法: python tools/mkiso.py <boot.bin> <iso 目录> <输出的 iso>
"""

import os
import shutil
import subprocess
import sys
import time

RETRIES = 5
RETRY_DELAY = 0.8


def remove_with_retry(path):
    for _ in range(RETRIES):
        try:
            os.remove(path)
            return True
        except FileNotFoundError:
            return True
        except PermissionError:
            time.sleep(RETRY_DELAY)
    return False


def main(argv):
    if len(argv) != 4:
        print(__doc__, file=sys.stderr)
        return 2

    boot_bin, iso_dir, iso_path = argv[1], argv[2], argv[3]
    os.makedirs(iso_dir, exist_ok=True)

    # 引导镜像同时放进 ISO 目录：目录不该是空的，布局也与之前保持一致
    staged_boot = os.path.join(iso_dir, "boot.bin")
    shutil.copyfile(boot_bin, staged_boot)

    if not remove_with_retry(iso_path):
        print(f"\n无法覆盖 {iso_path}\n"
              f"        该文件正被其他程序占用——通常是因为虚拟机还挂着这个 ISO。"
              f"请先在虚拟机里弹出光盘或关机，然后重新构建。", file=sys.stderr)
        return 1

    result = subprocess.run(["oscdimg", f"-b{staged_boot}", "-e", iso_dir, iso_path])
    if result.returncode != 0:
        print(f"oscdimg 失败 (exit {result.returncode})", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
