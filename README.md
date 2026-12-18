# SYSTEM — 一个 x86-32 玩具内核

`玩具内核` · `x86-32` · `freestanding C + NASM` · `BIOS 引导`

> 内核侧 freestanding、不链任何 libc；用户程序侧有自带的 `userlib/` 最小库（见 [10-userlib.md](docs/design/10-userlib.md)）。

从裸机引导到带交互式 shell 的 32 位内核：自己的 FAT16/FAT32 驱动（MBR、FSInfo、
255 字符长名）、启动时上传的 8×16 字形、PS/2 键盘、E820、每进程地址空间与按需分页、
VMA/匿名 mmap/COW、引用计数文件对象与 fd/目录/cwd、PIT 100 Hz 时间片、VBE 像素控制台（可退回文本模式）、PE32 加载器、RTC 与真实
FAT 时间戳，以及一套 "用户段 + TSS + `int 0x80`" 的 ring 3 运行环境。不用任何
操作系统或运行时（用户程序链的是仓库自带的 `userlib/`，不是主机 libc）。

> **支持边界**：一级支持只有 **QEMU `-M pc -vga std`**（默认机型/显卡）。真实硬件、
> UEFI、其它虚拟机不在承诺范围内。

## 30 秒跑起来

Windows + MinGW-w64（`gcc`/`ld`/`objcopy`/`objdump`）+ NASM + `mingw32-make` +
Python 3.8+ + QEMU；打包 ISO 还需要 Windows ADK 的 `oscdimg`。

```powershell
mingw32-make -j8         # 增量构建（也可以直接用 build.ps1）
mingw32-make run         # 构建并用 FAT32 盘启动 QEMU
mingw32-make run16       # 构建并用 FAT16 旧盘启动 QEMU
mingw32-make clean       # 清空 build/（永远不要加 -j）

.\build.ps1              # 等价于 mingw32-make -j<N> all
.\build.ps1 -Run         # 构建并启动 QEMU
.\build.ps1 -Clean       # 先清空 build/ 再构建
.\tools\smoke_test.ps1   # 端到端回归（需要 QEMU）
```

产物在 `build/`：`system.iso`（El Torito 引导盘）、`disk.img`（FAT32 + MBR，64 MiB，
`run` 默认）、`disk16.img`（FAT16 superfloppy，16 MiB，旧格式回归样本）。构建规则
在 `Makefile`（增量编译 + `-MMD` 头依赖）：改一个 `.c` 只重编一个单元，改 `.h`
会重编所有包含它的单元。

手工启动时 `-boot order=d` 是必需的：数据盘上也有合法的 `0x55AA`，不指定顺序
BIOS 可能先引导硬盘。

```powershell
qemu-system-i386 -cdrom build\system.iso `
                 -drive file=build\disk.img,format=raw,if=ide,index=0 `
                 -boot order=d -m 128
```

VMware 需要先把 raw 盘转成 VMDK：
`qemu-img.exe convert -f raw -O vmdk build\disk.img build\disk.vmdk`，然后挂
`system.iso` + `disk.vmdk`（控制器 **IDE**、主设备），并删掉新建虚拟机自带的空白盘。
若启动只报 `[ ok ] ATA disk` 而 `[fail] filesystem`，说明挂的是空白盘而不是
`disk.vmdk`；重新构建时报"无法覆盖 system.iso"，是虚拟机还挂着这个 ISO。

## 兼容性

| 维度 | 支持 | 不支持 / 边界 |
|------|------|----------------|
| 引导 | BIOS，El Torito 光盘 + MBR 数据盘 | UEFI |
| CPU | 32 位 i386 起，ring 0/3 | SSE、MMX、PAE（`-mno-sse -mno-mmx`） |
| 中断/时钟 | 8259A + PIT 100 Hz（IRQ0/IRQ1） | APIC、SMP、其余 14 条 IRQ |
| 存储 | ATA PIO，28 位 LBA，IDE 主设备 | AHCI、NVMe、USB |
| 输入 | PS/2 键盘（扫描码集 1） | 鼠标、USB HID |
| 显示 | VGA 文本模式；QEMU dispi 1024×768×32 | 真实硬件 VBE、其它显卡 |
| 文件系统 | FAT16 / FAT32，单卷，读/写/目录 | FAT12、exFAT、多卷 |
| 可执行格式 | PE32，`ImageBase` 固定 `0x400000` | 重定位、ELF |
| 用户内存 | 每进程 `0x400000`–`0x80000000`：VMA、匿名 `mmap`、`mprotect`/`munmap`、COW 页 | file-backed/共享映射、`fork` |
| 文件接口 | 引用计数文件对象、每进程 16 个 fd（`dup/dup2/fcntl/stat/fstat`）、`O_DIRECTORY`/`getdents`、`chdir/getcwd` | 旁路权限/`chmod`/`chown`（28b）、socket/tty |
| 主机工具链 | Windows + MinGW-w64 + NASM + mingw32-make + Python 3 | Linux/macOS 未验证（脚本依赖 MinGW/oscdimg） |

## 架构一页

```text
BIOS ── El Torito / MBR
  │
  ▼
stage1 (0x7C00) ──► stage2 (0x7E00)：E820、A20、最小 GDT
  │
  ▼
保护模式 ──► kernel @ 0x9000
              ├─ GDT/TSS(ring 3)、IDT/8259A、PIT 100 Hz
              ├─ FAT16/32（ATA PIO）+ VGA/像素控制台
              ├─ 页表：内核 0–4 MiB 恒等 + 每进程用户区（VMA/按需分页/COW）
              └─ 进程表 + 轮转 ──► ring 3 程序（int 0x80）
```

```text
0x00000–0x83FFF   内核镜像/引导信息（含 .bss；字符网格镜像 g_display_mirror）
0x84000           内核栈 guard 页
0x85000–0x90000   内核栈 44 KiB
0x400000–0x480000 程序镜像（每进程，≤512 KiB）
0x480000–0x7FFEF000 堆 + 匿名 mmap 区（每进程 VMA，按需映射）
0x7FFEF000–0x7FFF0000 用户栈 guard
0x7FFF0000–0x80000000 用户栈 64 KiB
0xF0000000–0xF0400000 高内存窗口（1024 槽）
```

更细的地址、页框池与高内存约束见 `AGENTS.md` §4，以及
[分页](docs/design/04-paging.md)、[大内存](docs/design/09-memory-window.md)。

## 目录结构

```text
Makefile / build.ps1     构建规则与薄包装
boot/                    两阶段引导：E820、A20、保护模式
kernel/
  core/                  启动、PE32 加载、int 0x80、时间、管道
  proc/                  进程表、调度、fd 与文件调用
  shell/                 命令表、内置命令、PATH 解析
  test/                  selftest、paging/display 自检
  arch/                  GDT/TSS、IDT、8259A、上下文切换
  mm/                    页框池、页表、#PF
  fs/                    mount/table/dir/name/api（FAT16/32）
  drivers/               console/font/keyboard/ata/display/vbe
  lib/                   string/path/pe
userlib/                 crt0 + libc（string/ctype/stdlib/stdio/time/math/signal/alloc/mmap、sys/stat、标准头、setjmp/assert、64 位运行时辅助）
programs/                hello/crash/fault/guard/spin/more/cp/wc/grep/sort/ask/ed/libctest/mmaptest/fdtest
tools/                   mkdisk/mkfont/mkiso/check_layout/unit_test/smoke_test
fsroot/                  数据盘内容（DOCS/）；程序镜像由构建装进只读的 /BIN
docs/                    ROADMAP.md（索引）、roadmap/、design/、screenshots/
```

## 命令

| 命令 | 说明 |
|------|------|
| `help [命令]` | 列出所有命令；`help ls` 给出单条用法 |
| `ls [路径]` | 列目录，每页 20 条；只读项标 `[ro]` |
| `cd [目录]` / `pwd` | 切换 / 打印当前目录；`cd` 不带参数回到 `/` |
| `cat <文件>` | 打印文件，每页 22 行；超过一页提示 `-- more --` |
| `write <文件> [文本...]` | 创建或覆盖文件 |
| `rm <文件>...` | 删除文件，可一次删多个 |
| `mkdir <目录>` | 新建目录，父目录必须已存在 |
| `rmdir <目录>` | 删除空目录（非空会被拒） |
| `mv <旧> <新>` | 同卷改名：只重写目录项，不搬数据 |
| `tick <行数>` | 每 ~30 ms 打一行（慢速输出源，试滚屏用） |
| `df` | 容量与占用：总簇数 / 已用 / 空闲 |
| `echo [文本...]` | 打印参数，便于看出分词结果 |
| `run <程序> [参数…]` | 前台运行 PE32 程序（1 秒 CPU 预算），参数变成 `argv`；可用路径或裸名（按 PATH 查找）；`run a.exe \| b.exe` 接管道（`\|` 是 Shift+`\`，两侧要有空格） |
| `spawn <程序>` | 后台运行，没有 CPU 预算，和 shell 一起轮转；同样支持裸名与 PATH |
| `path [目录;目录…]` | 打印或设置程序搜索路径，默认 `/BIN`；每项必须是已存在的绝对路径目录 |
| `ps` | 列出进程：pid、状态、节拍、退出码、页框数、名字 |
| `kill <pid>` | 终止进程，退出码 `-101` |
| `reap` | 非阻塞回收已退出的进程 |
| `mem` | 打印 E820 内存表（64 位地址） |
| `paging` | 打印页表实况并跑分页自检 |
| `info` | 磁盘型号、容量、FAT 变体、簇大小、空闲簇、等待期间被服务的节拍、页框用量 |
| `font [rom\|custom]` | 切换 8×16 字形；`font rom` 退回 VGA ROM 字形 |
| `fstest [big\|names\|many\|fill]` | 文件系统自检（`leak <n>` / `unleak` 是给 `fsck` 造错用的） |
| `fsck` | 卷一致性检查（只读）：FAT 副本、目录树、簇链、孤儿簇与 FSInfo |
| `cls` | 清屏 |
| `reboot` | 重启机器 |

提示符会显示当前路径（如 `system:/docs> `），颜色与旧提示符一致。

`ls` 与 `cat` 都是**分页**而不是截断；提示只在确实还有内容时出现（`cat` 用
`fs_stat` 判大小，`ls` 多取一项，正好一页时不会要求多按一次键）。随盘文件带
FAT 只读位，`rm`/`write` 会回答 `read-only file`。路径查找忽略大小写，长文件名
最长 255 个字符，带空格时用双引号包起来。

程序放在只读目录 `/BIN` 里，根目录只保留 `DOCS/` 与 `BIN/`：目录本身带 FAT 只读位，
在它下面 `write`/`mkdir`/`mv`/`rm` 都会被拒绝并回答 `directory is read-only`。
`hello` 与 `run hello.exe` 等价——内置命令优先，其次是 PATH（默认 `/BIN`）里的程序；
命令名与路径都不区分大小写。

`ed <文件>` 是 `/BIN/ed.exe` 提供的简单行编辑器（全部走 userlib 的 `FILE*`
和键盘输入）：`a` 追加行、`i <n>` 在第 n 行前插入、`d <n>` 删除第 n 行、
`s <n> <文本>` 替换第 n 行，文本块用单独一行 `.` 结束；`l` 查看带行号内容、
`w` 写回、`q` 退出（有修改时需先写，`q!` 丢弃）、`h` 帮助。最多 128 行，
每行最多 159 个 ASCII 字符；文件不存在时从空缓冲区新建。

用户侧 libc 在 `userlib/`（不用 libm/libgcc）：string/ctype/stdlib/stdio（`FILE*`、`fseek`、`stdin`、`tmpfile`）/time（UTC，无时区）/math（x87，float 子集）/signal（同步 `raise`）、匿名 `mmap/munmap/mprotect`（`<sys/mman.h>`），标准头 `<stdio.h>` 等与伞头 `userlib.h` 并存；`errno` 是标准正数（内核仍返回负码，包装层转一次），另有 `setjmp/longjmp`、`assert` 与 64 位运行时辅助（不用 libgcc）。`malloc` 小块走 `SYS_BRK` 堆，`>=128 KiB` 走匿名 `mmap`（头 16 字节、魔数 `0x4D4D4150`）。文件/目录层经 `<syscall.h>` 的 fd 包装（`open/dup/dup2/fcntl/getdents/chdir/getcwd` 等），`<sys/stat.h>` 提供 `stat/fstat`；fd 指向内核引用计数的文件对象（普通文件/目录共用，管道保留独立槽位）。没有线程、`fork`/`exec`、file-backed/共享映射、socket、异步信号；`tmpfile` 不会自动删除，`time_t` 32 位（2038 后 `time()` 失败）；细节见 [10-userlib.md](docs/design/10-userlib.md)。

## 文档索引

- [01-filesystem-fat.md](docs/design/01-filesystem-fat.md) — FAT16/32 双变体、盘布局、255 字符名；改 `kernel/fs/` 时读。
- [02-font.md](docs/design/02-font.md) — 启动时换字形、`mkfont.py`、字符发生器两个坑；改字形或看启动流程时读。
- [03-user-mode-syscalls.md](docs/design/03-user-mode-syscalls.md) — ring 3、`int 0x80` ABI、M1 边界；加系统调用时读。
- [04-paging.md](docs/design/04-paging.md) — 页表、guard page、`paging` 自检、运行时布局；改映射时读。
- [05-scheduler.md](docs/design/05-scheduler.md) — PIT 100 Hz、时间片、EOI 顺序；改每拍策略时读。
- [06-processes.md](docs/design/06-processes.md) — 进程表、上下文切换、每进程地址空间与文件调用；改调度/进程时读。
- [07-pe32.md](docs/design/07-pe32.md) — PE32 加载器、`argv`/`SYS_BRK`、错误码分段；改加载器或程序 ABI 时读。
- [08-terminal.md](docs/design/08-terminal.md) — 滚屏回看、命令历史、`mv` 改名；改 console/shell 时读。
- [09-memory-window.md](docs/design/09-memory-window.md) — 高内存窗口、页框池、按需分页；碰 4 MiB 以上的页框时读。
- [10-userlib.md](docs/design/10-userlib.md) — 用户侧 libc 分层、文件流、stdio/time/math/signal；写用户程序或 `userlib/` 时读。
- [11-display.md](docs/design/11-display.md) — 文本/像素两套显示后端、LFB 基址；改显示时读。
- [12-decisions.md](docs/design/12-decisions.md) — 刻意的设计决定与非目标；想知道"为什么不那样做"时读。
- [13-testing.md](docs/design/13-testing.md) — 冒烟测试、`fstest`、`paging` 自检、7-Zip 校验；加用例或判断跑哪一档时读。
- [docs/ROADMAP.md](docs/ROADMAP.md) — 路线图索引；阶段 0–28a 的记录按主题拆在 [docs/roadmap/](docs/roadmap/)（查历史计划、实现结果和踩过的坑）。
- [AGENTS.md](AGENTS.md) — agent 入口：命令、内存表、约定、坑、改哪里；动手前先读。

## 截图

所有"看得见"的验证都在 [docs/screenshots/](docs/screenshots/) 里，一张一个主题：

| 文件 | 内容 |
|------|------|
| `01-font-custom.png` | 启动时上传的 Cascadia Mono 8×16 字形 |
| `02-font-rom.png` | `font rom` 退回 VGA ROM 字形（可回退） |
| `03-paging-report.png` | `paging`：内核区 0–4 MiB、guard 页、pid 0 没有用户窗口、26 条自检 |
| `04-user-page-fault.png` | ring 3 写内核地址 → `#PF`，CR2/错误码/退出码 -15 |
| `05-kernel-page-fault.png` | 内核态 `#PF` → 打印现场并停机（一次性补丁验的） |
| `06-cpu-budget.png` | `run spin.exe` 1 秒 CPU 预算用完被终止（-100） |
| `07-scheduler-ps.png` | 两个后台进程 + shell 的轮转（`ps` 的 ticks） |
| `08-two-programs.png` | 每进程地址空间：两个**不同**程序同时活着，页框各 22 |
| `09-argv-malloc.png` | `run hello.exe alpha beta`：argc/argv、malloc 96 KiB 校验、页框归零 |
| `10-scrollback.png` | PageUp 回看 256 行历史（状态条 + 隐藏光标） |
| `11-mv-cp.png` | `mv` 改名 + `run cp.exe` 复制（程序侧写文件） |
| `12-stream-copy.png` | `cp` 流式复制 2.9 KiB 文件 + `grep` 命中/未命中（退出码 0/1） |
| `13-high-memory.png` | M7：`info` 显示 32480 个页框 / 127 MiB 池，`paging` 26 项自检全过 |
| `20-fsck.png` | G1a：`fsck` 报干净 → `fstest leak 2` → 报 2 个孤儿簇 → `fstest unleak` → 又干净 |
| `21-disk-wait-ticks.png` | G1b：`fstest big` 之后 `info` 的 `disk i/o` 从 0 变成 7 拍 |
| `14-sticky-scroll.png` | 回看中被 `tick` 的输出追着打：视图不动，状态条 `(+153 new)` |
| `15-line-scroll.png` | PageUp + 两次 Shift+Up = 25 行（逐行滚动） |
| `16-demand-paging.png` | B2：`cat.exe` 只占 7 个页框（之前 22 个），`info` 显示 9/32480 |
| `17-file-streams.png` | `cat` 用 `fgets` 重写后的输出 + `wc` 的错误路径（strerror） |
| `18-vbe-probe.png` | F1a：启动自检报出 dispi 的 ID 与 LFB 基址 |
| `19-framebuffer-console.png` | F1b：1024×768 像素控制台（同样的 shell 与程序输出） |
| `20-framebuffer-scrollback.png` | F1c：像素模式下的回看状态条（满宽反色） |
| `22-bin-layout.png` | `/BIN` 布局：根只有 DOCS 与 BIN，`path` 默认 `/BIN` |
| `23-path-exec.png` | 裸名执行 `hello`；只读目录拒绝写/建/删/改名；`ECHO` 大小写无关 |
| `24-libc-complete.png` | 阶段 25：`libctest` 自检全部 ok、`atexit` 运行、退出码 42 |

复现它们用 `build/shot.ps1`（gitignored 的临时工具）：启动 QEMU、`sendkey` 敲命令、
`screendump` 出图，再转成 PNG。

## 测试

`tools\smoke_test.ps1` 无头启动 QEMU，通过 monitor 的 `sendkey` 真敲命令，再读
字符网格镜像校验屏幕文字（不依赖截图）。两套盘同一份用例，当前 **194 项**；`-Mode text|vbe` 让同一份矩阵在文本与像素两种显示后端下各跑一遍。
主机侧 `mingw32-make unit` 是 **277 条**纯函数断言，不到一秒，每次构建都跑。

```powershell
.\tools\smoke_test.ps1                          # 全量（约 6 分钟）
.\tools\smoke_test.ps1 -Fast                    # 跳过开机横幅与满盘（约 5 分钟）
.\tools\smoke_test.ps1 -Only "run,run_ring3"    # 只跑受影响用例（十几秒）
.\tools\smoke_test.ps1 -Disk build\disk16.img   # 同一套用例跑 FAT16 旧盘
```

`run_spin_kill` 是唯一能直接证明 PIT 真在走的端到端断言；`paging_fail` 断言
`, 0 failed` 而不是条数，加探针不用改脚本。用例拆分、`fstest` 与 7-Zip 校验的
细节见 [13-testing.md](docs/design/13-testing.md)。
