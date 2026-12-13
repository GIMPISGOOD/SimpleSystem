# SYSTEM — 一个 x86-32 玩具内核

从裸机引导到带交互式 shell 的 32 位内核：自带 FAT32/FAT16 文件系统驱动（含 MBR
分区表、FSInfo、255 字符长名）、启动时上传的 VGA 8×16 字形（可一键退回 ROM 字形）、
PS/2 键盘驱动、E820 内存布局查询、**每进程的地址空间**（含 guard page 与物理
页框分配器）、**VBE 像素控制台**（1024×768 framebuffer，可退回文本模式）、PIT 100 Hz 定时器、进程表与时间片轮转调度，以及一套"用户段 + TSS +
`int 0x80`"的 ring 3 执行环境。不用任何操作系统、libc 或运行时。

```
[ ok ] GDT + TSS (ring 3 segments)
[ ok ] IDT
[ ok ] int 0x80 (DPL 3)
[ ok ] physical frames (3 MiB pool)
[ ok ] paging + guard pages
[ ok ] vbe: bochs dispi id 0xb0c5, fb base 0xfd000000 (available)
[ ok ] display: framebuffer 1024x768x32, 80x25 cells
[ ok ] 8259A remap
[ ok ] PS/2 keyboard (IRQ1)
[ ok ] PIT 100 Hz (IRQ0)
[ ok ] VGA font (CascadiaMono 14px)
[ ok ] ATA disk
[ ok ] FAT32 filesystem
[ ok ] user program area (E820)
[ ok ] process table (pid 0 = shell)

Type 'help' for a list of commands.

system> info
disk: QEMU HARDDISK
  size: 131072 sectors (65536 KiB)
filesystem: FAT32, label 'SYSTEM'
  cluster size: 512 bytes (1 sectors)
  clusters: 126976
  free: 126915 clusters (63457 KiB)
  capacity: 63488 KiB
system> ls
cat.exe                5234 bytes  [ro]
crash.exe              5234 bytes  [ro]
DOCS                  <DIR>  [ro]
fault.exe              5234 bytes  [ro]
guard.exe              5234 bytes  [ro]
hello.exe              5934 bytes  [ro]
spin.exe               5234 bytes  [ro]
7 entries
system> ls docs
HELLO.TXT             450 bytes  [ro]
NOTES.TXT             1164 bytes  [ro]
README.TXT            1193 bytes  [ro]
a long file name.txt  594 bytes  [ro]
4 entries
system> mkdir work
created directory work
system> rm docs/readme.txt
rm: docs/readme.txt: read-only file
system> cd docs
system> pwd
/docs
system> df
filesystem: FAT32, 512 byte clusters
  clusters: 126976 total, 61 used, 126915 free
  size: 63488 KiB, used 30 KiB, free 63457 KiB
system> font
font: custom 8x16, CascadiaMono 14px
system> fstest big
big: 131072 bytes across 256 clusters, read back byte for byte
system> run hello.exe
Hello from ring 3!
my cs = 0x001b, cpl = 3
...
program exited with status 0
system> run fault.exe
about to write to 0x9000 from ring 3...
[user] page fault: CR2=0x00009000 (protection violation, write, user)
[user] program terminated: Page Fault (#14) at eip=0x00400021
program exited with status -15
```

自检行打印的是**实际挂载到的变体**：同一份内核既可以挂 FAT32 盘，也可以挂老式的
FAT16 superfloppy（`build/disk16.img`），挂到哪种就报哪种。

---

## 构建与运行

依赖：`mingw32-make`、`nasm`、`gcc`（MinGW，需支持 `-m32`）、`ld`、`objcopy`、
`objdump`、`oscdimg`（Windows ADK）、`python` 3.8+、QEMU（可选，用于运行）。

构建规则在 `Makefile` 里（增量编译 + `-MMD` 头文件依赖 + 并行），`build.ps1`
只是它的薄包装：

```powershell
mingw32-make -j8         # 增量构建（也可以直接用 build.ps1）
mingw32-make clean       # 清空 build/
mingw32-make run         # 构建并用 FAT32 盘启动 QEMU
mingw32-make run16       # 构建并用 FAT16 旧盘启动 QEMU

.\build.ps1              # 等价于 mingw32-make -j<N> all
.\build.ps1 -Run         # 构建并启动 QEMU
.\build.ps1 -Clean       # 先清空 build/ 再构建
.\tools\smoke_test.ps1   # 端到端回归测试（需要 QEMU）
.\tools\smoke_test.ps1 -Disk build\disk16.img   # 同一套用例跑旧盘
```

改一个 `.c` 只重编那一个编译单元；改一个 `.h` 会重编所有包含它的单元——
后者靠 `gcc -MMD -MP` 生成的 `.d` 文件，不是靠时间戳猜的。全量构建约 2 秒
（数据盘不增量，两套盘各生成一次）。

产物全部在 `build/` 下：

| 文件 | 内容 |
|------|------|
| `system.iso` | 可引导光盘（El Torito，内含内核） |
| `disk.img` | 数据盘：**FAT32 + MBR**，64 MiB，512 字节簇，`run` 默认用它 |
| `disk16.img` | 数据盘：**FAT16 superfloppy**，16 MiB，2048 字节簇，旧格式的回归样本 |

手工启动：

```powershell
qemu-system-i386 -cdrom build\system.iso `
                 -drive file=build\disk.img,format=raw,if=ide,index=0 `
                 -boot order=d -m 128
```

`-boot order=d` 是必需的：数据盘上也有合法的 0x55AA 签名（FAT32 那张还带分区表），
不指定顺序时 BIOS 可能先去尝试引导硬盘。

### 在 VMware 里运行

VMware 不能直接加载 raw 镜像，需要先转成 VMDK：

```powershell
& "C:\Program Files\qemu\qemu-img.exe" convert -f raw -O vmdk build\disk.img build\disk.vmdk
```

然后在虚拟机设置里：

1. 关闭虚拟机；
2. **删掉建虚拟机时自动创建的那块空白硬盘**；
3. 添加 → 硬盘 → 使用现有虚拟磁盘 → 选 `build\disk.vmdk`；
4. 控制器类型选 **IDE**，位置放 **主设备 (master)**；
5. 光驱保持挂着 `build\system.iso`。

启动后应当看到两项都是 `[ ok ]`：

```
[ ok ] ATA disk
[ ok ] FAT32 filesystem
```

如果只有 `[ ok ] ATA disk` 而 `[fail] filesystem`，说明虚拟机里接的是空白虚拟盘
而不是 `disk.vmdk`——内核能 IDENTIFY 到设备，但读不到合法的 MBR/BPB。

> 重新构建时报"无法覆盖 system.iso"，是虚拟机还挂着这个 ISO。先在虚拟机里弹出光盘
> 或关机，再运行构建。

---

## 目录结构

```
Makefile           构建规则：增量编译、头文件依赖、并行、断言
boot/
  boot.asm          两阶段引导器：E820 收集、boot_info、A20、最小 GDT、进保护模式
  entry.asm         C 入口桩，_start 固定在镜像首字节 0x9000
kernel/
  main.c            初始化顺序与启动自检
  shell.c           命令行核心：命令表 + 分发 + 行编辑（上下键历史）+ 路径/分页工具
  shell_internal.h  shell 各文件之间的内部契约（命令原型与共享尺寸）
  shell_fs.c        文件系统命令：ls/cat/write/rm/mkdir/rmdir/mv/cd/pwd/df
  shell_proc.c      进程命令：run/spawn/ps/kill/reap
  shell_info.c      信息命令：mem/paging/info/font/echo/clear/reboot
  selftest.c        fstest：大文件、255 字符名字、满盘三组文件系统自检
  loader.c          PE32 加载器：读盘 + 按节区读进 0x400000（解析在 lib/pe.c）
  syscall.c         int 0x80 分发与实现（exit/write/open/read/close/brk/fwrite）
  proc_internal.h   进程层内部契约：PCB 结构、当前进程指针、copy_text
  proc_file.c       每进程的文件表（open/read/close）与堆（SYS_BRK）
  lib/
    string.c         memset/memcpy/strlen 等最小实现
    path.c           相对路径折叠（纯函数，主机侧有单元测试）
    pe.c             PE32 头解析与校验（纯函数，主机侧有单元测试）
  include/          各模块头文件（内核对外契约都在这里）
  arch/
    gdt.c           完整 GDT + TSS：用户段、esp0、无 I/O 位图
    gdt.asm         装载 GDT（含远跳转重载 cs）与 ltr
    switch.asm       switch_to（换内核栈）+ proc_bootstrap（新进程第一次进 ring 3）
    isr.asm          48 个异常/IRQ 桩 + int 0x80 桩，统一栈帧
    idt.c            IDT 安装（含 DPL3 门）、中断分发、异常处理
    pic.c            8259A 重映射与屏蔽控制
  mm/
    frame.c          物理页框分配器（位图，1–4 MiB / 768 个页框）
    paging.c         页目录与页表、每进程地址空间、恒等映射、区间检查、报告
    fault.c          #PF：打印 CR2 与错误码，用户态杀程序 / 内核态停机
    paging_test.c    26 条页表自检（内核地图 + 造一个用户空间验完再销毁）
  time.c             PIT 100 Hz 节拍，每一拍交给 proc_tick
  proc.c             进程表、轮转调度、spawn/kill/退出与回收
  drivers/
    console.c        VGA 文本控制台（128 行滚屏回看）+ kprintf
    font.c           把 8x16 字形上传到 VGA 字符发生器（plane 2），可回退
    font_8x16.c      由 tools/mkfont.py 生成的 95 个可打印 ASCII 字形
    keyboard.c       PS/2 键盘 IRQ1，扫描码集 1 → ASCII
    ata.c            ATA PIO，28 位 LBA
  fs/
    fs_internal.h   FAT 层内部契约：卷几何、BPB/MBR/FSInfo 结构、跨文件函数
    mount.c         MBR 分区表与 BPB 解析、几何校验、FAT16/32 变体判定
    table.c         FAT 表读写（2/4 字节项）、簇分配与释放、链遍历、FSInfo
    dir.c           目录遍历、槽位预约（含扩簇）、查找、删除
    name.c          8.3 短名派生、LFN 编解码与校验和（最长 20 个条目）
    api.c           路径解析 + 对外接口（list/stat/read/write/delete/mkdir/rmdir）
  lib/
    string.c         memset/memcpy/strlen 等最小实现
userlib/             用户侧运行时：每个程序都会链上
  crt0.asm           入口桩：argc/argv -> main -> sys_exit
  ctype.c            字符分类与大小写（纯函数，主机侧有单测）
  stdlib.c           数字解析、abs、qsort、bsearch（纯函数）
  printf.c           printf/puts/putchar，底层是 sys_write
  string.c           memset/memcpy/strcmp/strlen/strcpy
  malloc.c           基于 SYS_BRK 的 bump 分配器
  init.c             空的 __main（MinGW 的 GCC 会给 main 插 call __main）
programs/
  hello.c            ring 3 示例：打印、算数、拒绝非法指针、sys_exit
  crash.c            故意触发 #GP，验证"只杀程序不杀内核"
  fault.c            故意写内核地址 0x9000，验证分页挡住 ring 3（#PF）
  guard.c            故意把 esp 挪到用户栈 guard 页，验证栈溢出会被抓住
  spin.c             死循环，验证时间片会把程序掐掉而不是挂死整机
  cat.c              读文件：fopen/fgets/fclose 打印 docs/readme.txt
  cp.c               流式复制：4 KiB 一块 read → pwrite（与文件大小无关）
  wc.c               数行/词/字节（fread + ftell 的端到端例子）
  grep.c             按行过滤：读文件、strstr 匹配、打印命中的行
  sort.c             把 argv 里的数字排序（atoi + qsort 的端到端例子）
tools/
  mkdisk.py         把 fsroot/ 打包成 FAT16 / FAT32 镜像（--fat 16|32）
  mkfont.py         把 TTF 或 PSF2 光栅化成 8x16 字形表（生成 kernel/drivers/font_8x16.c）
  mkiso.py          调 oscdimg 打包 ISO（ISO 被虚拟机占用时给可读的提示）
  check_layout.py   构建期断言：链接地址、镜像覆盖、栈顶、页表对齐、PE 结构、分区表自洽
  unit_test.c       主机侧单元测试（路径折叠 / PE 头解析 / LFN 编码），不进 QEMU
  check_ascii.py    检查会被打印的字符串是否为 ASCII
  smoke_test.ps1    QEMU 端到端回归测试（自己探测盘是 FAT16 还是 FAT32）
fsroot/             数据盘内容：DOCS/ 放文档，根目录放示例程序
docs/
  ROADMAP.md        各阶段的实现方案与路线图（阶段 0--6 已实施）
```

---

## 命令

| 命令 | 说明 |
|------|------|
| `help [命令]` | 列出所有命令；`help ls` 给出单条命令的用法与提示 |
| `ls [路径]` | 列出目录内容，每页 20 条；只读项标 `[ro]` |
| `cd [目录]` / `pwd` | 切换 / 打印当前目录；`cd` 不带参数回到 `/`，支持 `.` 与 `..` |
| `cat <文件>` | 打印文件内容，每页 22 行（超过一页时提示 `-- more --`） |
| `write <文件> [文本...]` | 创建或覆盖文件，如 `write notes.txt hello` |
| `rm <文件>...` | 删除文件，可以一次删多个 |
| `mkdir <目录>` | 新建目录，父目录必须已存在 |
| `rmdir <目录>` | 删除空目录（非空会被拒） |
| `mv <旧> <新>` | 同卷改名：只重写目录项，数据一个字节都不搬 |
| `tick <行数>` | 每 ~30 ms 打一行（慢速输出源：试滚屏回看用） |
| `df` | 容量与占用：总簇数 / 已用 / 空闲 |
| `echo [文本...]` | 打印参数，便于一眼看出分词结果 |
| `run <文件.exe> [参数…]` | 前台运行一个 PE32 程序（1 秒 CPU 预算），参数会变成 `argv` |
| `spawn <文件.exe>` | 后台运行，没有 CPU 预算，和 shell 一起被轮转 |
| `ps` | 列出进程：pid、状态、CPU 节拍、退出码、页框数、名字 |
| `kill <pid>` | 终止一个进程，退出码 `-101` |
| `reap` | 回收已退出的进程（不阻塞；阻塞式等待只在 `run` 内部） |
| `mem` | 打印 E820 内存表（64 位地址） |
| `paging` | 打印页表实况（CR3/CR0、每段连续映射）并跑 24 条自检 |
| `info` | 磁盘型号、容量、FAT 变体、簇大小、空闲簇、物理页框用量 |
| `font [rom\|custom]` | 切换 8×16 字形；`font rom` 退回 VGA ROM 字形 |
| `fstest [big\|names\|many\|fill]` | 文件系统自检（见下面的"测试"一节） |
| `clear` | 清屏 |
| `reboot` | 重启机器 |

`ls` 与 `cat` 都是**分页**而不是截断：超过一屏时输出 `-- more --`，空格继续、
`q` 退出。这两个命令以前分别是"只列 32 项"和"只读 2047 字节"，都是静默丢数据。
提示只在**确实还有内容**时出现：`cat` 用 `fs_stat` 拿到文件大小来判断，`ls` 多取
一项来判断——正好一页的文件或目录不会要求多按一次键（那个多余的按键会待在键盘
队列里，把下一条命令的头几个字符吃掉）。

随盘文件（文档和示例程序）都带 FAT 只读位：`rm` 和 `write` 会回答
`read-only file`。它们是 `mkdisk.py` 从 `fsroot/` 生成的，要改就改仓库再重新构建。

路径查找忽略大小写，`cat DOCS/README.TXT` 与 `cat docs/readme.txt` 等价。
长文件名最长 255 个字符，带空格时用双引号包起来：

```
system> cat "docs/a long file name.txt"
system> write "my report.txt" hello
```

---

## 文件系统：FAT32 与两种卷形态

同一份实现同时支持 FAT32 和 FAT16，**变体是一组参数，不是两套代码**：目录项
格式、LFN 编码、路径解析在两种变体下逐字节相同，只有四处不一样。

| 差异 | FAT16 | FAT32 |
|------|-------|-------|
| 变体判据 | 簇数 4085 – 65524 | 簇数 ≥ 65525 |
| FAT 表项 | 2 字节 | 4 字节的**低 28 位**（高 4 位是保留位，写入时必须保留） |
| 根目录 | 固定区域（512 项） | 一条普通簇链，首簇记在 `BPB_RootClus` |
| 空闲统计 | 现扫 FAT | FSInfo 扇区（挂载时校验，写盘时同步维护） |

判据是**簇数**，不是 BPB 里的 `"FAT32   "` 字符串，也不是分区类型码——字符串
是格式化工具自己写的，簇数区间才是 FAT 规范里唯一的硬判据（Windows 与 7-Zip
也这么判）。顺序也很重要：先按簇数定变体，再读 FAT32 的扩展字段。FAT16 卷上
0x24 之后是引导代码，当 BPB 读会拿到随机的 `fat_size32` / `root_cluster`。

### 盘上的布局

`build/disk.img`（默认，`make run` 用它）是 64 MiB：

| 位置 | 内容 |
|------|------|
| LBA 0 | MBR：`cli; hlt; jmp $` 的引导代码（这是数据盘，引导它应当原地停住）+ 一个 0x0C 分区项 |
| LBA 2048 | 分区起点（1 MiB 对齐），卷从这里开始，BPB 的 hidden 字段也是 2048 |
| 保留区 32 扇区 | 引导扇区、FSInfo（扇区 1）、备份引导扇区（6）、备份 FSInfo（7） |
| FAT1 / FAT2 | 各 1008 扇区（504 KiB），两份同步写 |
| 数据区 | 126,976 个 512 字节簇 |

64 MiB 配 512 字节簇不是随便挑的：FAT32 要求卷内至少 **65,525 个簇**，16 MiB
无论怎么切都到不了这个数；512 字节簇则让小文件不浪费空间。代价是"每 128 KiB
数据要穿过 256 个簇"——这正是 `fstest big` 要压的那条路。

`build/disk16.img` 是保留的旧格式样本：16 MiB、superfloppy（卷从 LBA 0 开始）、
2048 字节簇、固定根目录区。它证明"没有分区表的卷"和"固定根目录"这两条路径没有
因为 FAT32 的加入而退化，也是免费的回滚路径。

### 文件名最长 255 个字符

名字超过 8.3、含小写或空格时才生成 LFN 目录项；255 个字符 = 最多 20 个 LFN
条目 + 1 个短名条目 = **21 个连续槽位**。512 字节的簇只有 16 个槽，所以
"放不下就扩一个簇"是不够的——一次扩容后仍可能塞不下，得连着扩两次。
`dir_reserve_run()` 就是干这个的，见下面的设计决定。

上限只写在两个常量里（`FS_NAME_MAX` 与 `LFN_MAX_ENTRIES`），其余代码按长度算。
`fstest names` 同时验证边界的两个方向：255 个字符能建、能 stat、能列出、能删，
256 个字符必须报 `invalid name`（而不是悄悄截断成 255 个字符写进去）。

---

## 字体：启动时换掉那 4 KiB 字形

改观感最省的做法不是上帧缓冲，而是换字形：VGA 文本模式的字形不在显存（`0xB8000`）
里，而在"字符发生器"的 plane 2——一块 RAM。开机时按下面的顺序把它换成自己的：

1. 备份 ROM 字形（可随时写回去，`font rom` 一句话回退）；
2. 把 Sequencer / Graphics Controller 切成"只访问 plane 2"，CPU 从 `0xA0000` 就能读写；
3. 写 4 KiB，再把寄存器**原样还原**（先读出来存好，不写死"标准值"）。

因为文本模式是扫描时实时查字形表，切换后整屏——包括已经画好的文字——会立刻按新
字形重画。这同时是"寄存器都还原对了"的最好证据。

### 生成：`tools/mkfont.py`

[kernel/drivers/font_8x16.c](kernel/drivers/font_8x16.c) 是**生成好并提交**的源文件，
不是构建产物：

```
python tools/mkfont.py --ttf C:\Windows\Fonts\CascadiaMono.ttf   # 默认参数
mingw32-make font                                               # 同上，走 make
python tools/mkfont.py --psf2 assets/fonts/terminus-8x16.psf2   # 换位图字体
```

不让构建时生成的理由：它依赖开发机上有没有那套字体文件。放进构建，换台机器就编
不过、或者编出不同的字节——"同样的源码"就不再等于"同样的镜像"了。生成器留在仓
库里，所以随时可复现，也能换成别的字体（`--psf2` 那条路径连 Pillow 都不需要）。
生成器自己会挡住两类失败：某个可打印字符**整格空白**（字形丢了）或**整格全亮**
（阈值调错，变成方块）。

许可：默认字形来自 Cascadia Mono（SIL OFL-1.1），生成的文件头里写明了来源与生成
命令；要公开发布镜像时把那份许可一起附上。想完全避开这个问题就换 Terminus
（同样 OFL）或任何 8×16 PSF2。

### 两个只有动手做才会发现的坑

**1. 字符发生器按 32 字节一个字符寻址。** 地址 = `字符码 * 32 + 行号`，所以 plane 2
是 8 KiB；8×16 的字体只占每个槽的前 16 字节。把 4 KiB 按 16 字节步长直接拷进去，
屏幕上每个字符都会显示"前一个字符的后半截 + 自己的前半截"——文本全花（第一次截
屏就是这样）。`font.c` 读写时都按 32 字节步长展开/收紧。

**2. 垂直方向必须按基线对齐。** 用"每个字形的墨迹框顶部"对齐看着没问题（大写字
母确实顶在上边），但 `.` `,` `_` 的墨迹本来就在底部，会被推到单元格顶部——
`HELLO.TXT` 里的点会飘到中间。改成按基线摆（Pillow 的 `anchor="ls"`）、只对水平
方向做墨迹居中之后才对。

---

## 用户态与系统调用（M1）

`run hello.exe` 现在真的把程序扔进 ring 3：内核装好带 DPL=3 段的 GDT 和 TSS，
用 `iret` 切特权级，程序的所有输出都必须经过 `int 0x80`。

```
system> run hello.exe
Hello from ring 3!
my cs = 0x001b, cpl = 3

Every line here went through int 0x80: no direct access
to the VGA buffer, the disk, or any I/O port.

sum of squares 1..10 = 385
payload
sys_write() returned 8 bytes
write to kernel memory rejected: yes
calling sys_exit(0)
program exited with status 0
```

`cs = 0x001b` 的低两位就是 CPL，3 表示这段代码确实跑在用户态——这个数字是
程序自己用 `mov %cs` 读出来打印的，不是内核替它说的。

### 系统调用 ABI

参数全走寄存器（照 Linux i386 的习惯），返回值放 `eax`：

| 调用 | 号 | ebx | ecx | 返回 |
|------|----|-----|-----|------|
| `SYS_EXIT` | 1 | 退出码 | — | 不返回 |
| `SYS_WRITE` | 2 | 缓冲区 | 长度 | 写入的字节数 |

错误统一为负数：`SYS_ERR_INVALID = -1`（未知调用号）、`SYS_ERR_FAULT = -2`
（缓冲区越界），用户程序判断 `< 0` 即可。内核不会直接相信用户指针：缓冲区必须
整个落在程序自己的地址范围里（镜像窗口 `0x400000` 起 512 KiB，或用户栈
`0x7F0000`~`0x800000`），否则拒绝——`write to kernel memory rejected: yes`
那一行就是拿内核地址 `0x9000` 试出来的。

程序侧不需要任何库，`kernel/include/syscall.h` 里的两个 `static inline` 包装
各自只有一条 `int $0x80`：

```c
sys_write("Hello from ring 3!\n", 20);   /* 一条 int 0x80，没有 printf */
sys_exit(0);
```

### 程序侧的约束

1. PE32 可执行文件，`ImageBase` 必须是 `0x400000`（构建脚本会断言）；入口由 PE 的
   `AddressOfEntryPoint` 决定，内核不再信"文件第一个字节"；
2. 入口签名是 `void program_entry(void)`，并且**不能 return**：用户栈上没有返回
   地址，`ret` 只会跳到垃圾地址。结束程序只能调用 `sys_exit()`；
3. 系统调用有 `exit` / `write` / `open` / `read` / `close`；没有 libc、没有堆；
4. `.bss` 由 PE 的 `VirtualSize > SizeOfRawData` 表达，内核加载时补零。

### 用户态出错会怎样

`run crash.exe` 在 ring 3 执行 `cli`（特权指令，IOPL=0 时不允许），CPU 抛 `#GP`：

```
system> run crash.exe
about to execute 'cli' in ring 3...
[user] program terminated: General Protection (#13) at eip=0x00400012
program exited with status -14
system> ls
```

内核只终止这一个程序，shell 继续可用：异常处理看到 `cs` 的 CPL=3，就把当前进程
标成僵尸（退出码 `-(向量号 + 1)`）再切到别的进程——M4 之前是"把栈恢复到 `program_run`
的调用点"，现在走的是进程表。

**这个阶段（M1）的边界**：`#GP` 挡的是"特权指令"，不是"内存"。M1 没有分页，
ring 3 的指针仍然指向与内核同一份物理内存——只是因为"程序不去写"，`0x9000`
才没有被改掉。内存隔离是下一节（M2）的事；程序死循环会卡住整机则留到 M3。

---

## 分页与内存隔离（M2）

M2 把"信任程序"换成"不信任程序"。页目录 + 两张页表放在 `.bss` 里，搭好之后
一次都不改（没有按需分页、没有换出、没有堆），`CR0.PG` 一开，整张地图就生效：

| 虚拟地址 | 页数 | 权限 | 用途 |
|----------|------|------|------|
| `0x00000000`–`0x00084000` | 132 | 内核 rw | 内核镜像、`boot_info`、E820 表、引导器 |
| `0x00084000`–`0x00085000` | 1 | **不映射** | 内核栈 guard |
| `0x00085000`–`0x00400000` | 891 | 内核 rw | 内核栈（44 KiB）、VGA `0xB8000`、字形平面 `0xA0000`、**物理页框池**（1–4 MiB） |
| `0x00400000`–`0x00480000` | 每进程 | **用户 rw** | 程序镜像窗口（只映射文件真正占用的页） |
| `0x007F0000`–`0x00800000` | 16 / 进程 | **用户 rw** | 用户栈（栈顶 `0x800000`） |
| `0x007EF000`–`0x007F0000` | 1 | **不映射** | 用户栈 guard |
| 其余 | — | 无页表项 | 访问即 `#PF` |

映射是**恒等**的（虚拟地址 == 物理地址）：没有物理页分配器，"把某页映射到别处"
这件事本身没有意义。恒等映射的好处是打开 `CR0.PG` 的前后逐字节等价——除了权限，
什么都没变——风险最小。

M4b 之后页表是**每进程一份**的：页目录的 0 号项（内核区）在所有人那里都指向同一张
内核页表，1 号项（`0x400000`–`0x7FFFFF`）指向各自的用户页表——程序窗口与用户栈
恰好同属这一个 4 MiB 项，所以每个进程只需要一张用户页表。这条"省一张页表"的巧合
被写成了编译期断言：哪天上限一改就会编不过，而不是静默映射到别处。

pid 0（内核线程）的地址空间里**没有**用户窗口——`0x400000` 在它那里是空的。
`paging` 命令的头部就是证据，也是自检的第一条断言。

### ring 3 写内核地址会怎样

`run fault.exe` 往 `0x9000` 写一个字节：

```
system> run fault.exe
about to write to 0x9000 from ring 3...
[user] page fault: CR2=0x00009000 (protection violation, write, user)
[user] program terminated: Page Fault (#14) at eip=0x00400021
program exited with status -15
system> ls
```

三个信息拼起来就是全部诊断：**CR2** 是出错的线性地址（它只在寄存器里，不在栈帧
里），括号里三位是错误码——页存在但权限不够（`protection violation`）还是压根不存在
（`page not present`）、读还是写、内核态还是用户态。同样是"程序死了"，原因完全不同：

```
system> run guard.exe
about to set esp below the user stack...
[user] page fault: CR2=0x007ef000 (page not present, write, user)
[user] program terminated: Page Fault (#14) at eip=0x0040001a
program exited with status -15
```

`guard.exe` 把 `esp` 挪到 `0x7EF000`（用户栈下面那一页，故意不映射）再写。这就是
"栈溢出"的终点：真实的溢出一帧一帧压下去，第一页越界就撞在这里，而不是静默改写
别的内存。

内核自己踩到未映射地址则是另一种收场——没有"杀掉内核再继续"这回事：

```
[kernel] page fault: CR2=0x00100000 (page not present, write, supervisor)
 *** SYSTEM HALTED ***
 Exception 14: Page Fault
   error=0x00000002  eip=0x0000e0a7  cs=0x0008  eflags=0x00010046
 System halted.
```

这条是用一次性补丁验过的（往 `0x100000` 写一个 dword），补丁没有留在仓库里。

### 系统调用入口也换成了页表检查

`SYS_WRITE` 不再相信"地址落在某个范围内"这种约定，而是逐页查页表项的 P/U/W：

```c
/* M1：范围检查，只是约定 */
if (address >= PROGRAM_BASE && end <= PROGRAM_BASE + PROGRAM_MAX_BYTES) ...
/* M2：问页表本人 */
return paging_user_range_ok(address, length, /* need_write = */ 0);
```

所以 `hello.exe` 里那句 `write to kernel memory rejected: yes` 现在是同一个地址的
两层保护：程序根本写不进去（`#PF`），系统调用也不肯替它读。

### `paging` 命令：证明它真的按以为的那样映射

分页最难的从来不是写出来，而是**证明**。屏幕上看不出区别——漏映射一页和映射错一页
都要等到某个程序踩上去才暴露，而那时现场已经没了。所以有一条 `paging` 命令：

```
system> paging
paging: CR3=0x00020000  CR0=0x80010011  (PG=1, WP=1)
  0x00000000-0x00084000  supervisor rw     132 pages
  0x00084000-0x00085000  not mapped          1 page
  0x00085000-0x00100000  supervisor rw     123 pages
  0x00100000-0x00400000  not mapped        768 pages
  0x00400000-0x00480000  user rw           128 pages
  0x00480000-0x007f0000  not mapped        880 pages
  0x007f0000-0x00800000  user rw            16 pages
  above 0x00800000: no page tables at all
paging checks: 24 passed, 0 failed
```

上半段是从页表里**扫出来**的（不是把上面那张表抄一遍），所以它和实际生效的映射
不可能不一致。下半段是 24 条自检：3 条状态（`CR0.PG`、`CR3` 对齐、软件标志）、
13 条按地址的探针（每段的第一页/最后一页/紧挨着的下一页、两处 guard、1 MiB 以上）、
8 条区间检查（整个窗口可写、跨页缓冲区、内核地址必须被拒、`0xFFFFFFF0 + 0x20`
不能因为回绕而被当成合法区间……）。

### 两个只有动手才会发现的坑

**1. 页地址不能和字节地址比大小。** `paging_user_range_ok()` 的循环原本是
`if (page >= address + length - 1) return 1;`——左边是页起始地址，右边是字节地址。
区间正好终止在映射区最后一行时，循环会多走一页：`0x400000 + 512 KiB` 的最后一步去查
`0x480000`，那页不存在，于是"整个程序窗口可写"被拒。症状极其隐蔽：`hello.exe` 的
静态字符串照常打印（下一页恰好也在映射里），但 `write_uint()` 用栈上的
`char buffer[12]` 就静默丢字符——屏幕上出现 `my cs = , cpl =`。
修法是把两端都换算成页起始地址；而**这个 bug 是 `paging` 的自检抓到的**，"整段窗口
可写"和"跨页缓冲区"两条探针就是为它留的。

**2. 内核栈 guard 只能防"静默改内存"，不能恢复。** 32 位保护模式没有 IST：栈指针
已经掉进 guard 页时，压中断帧本身会再触发一次异常（#DF）。它把"栈长进内核数据"的
静默故障变成一次可见的异常，这已经比 M1 好，但别指望它能打印出漂亮现场。
真正的解法是每进程独立内核栈 + 更大的预留（M4）。

页目录与页表的**对齐**也值得一提：`CR3` 的低 12 位是标志位，装一张错位的表只会
表现为开机即三重故障，没有任何现场可查。所以这条不放在运行期，而是放进构建期断言
（`check_layout.py`）：镜像末端不得越过 guard 页、三个页表符号必须 4 KiB 对齐且互不
重叠。两条都用"故意破坏"验过——把 `aligned(4096)` 改成 16 会得到
`user_table is at 0x1D010, not 4096-byte aligned`。

---

## 定时器与时间片（M3）

M3 只解决一件事：**死循环的用户程序不再挂死整机**。

![时间片用完，程序被终止](docs/screenshots/06-cpu-budget.png)

```
system> run spin.exe
spinning forever in ring 3 (no syscalls)...
[user] cpu budget exceeded (100 ticks), terminating pid 1
program exited with status -100 (cpu budget exhausted)
system> _
```

PIT 通道 0 的输入是 1.193182 MHz，除以 11932 得到 100 Hz；它的输出直接接在
8259A 的 IRQ0 上。M3 时的做法是"进入 ring 3 记一个 deadline，到点就 `user_exit`
杀掉"。M4 加了进程表之后，同一个节拍改为：累计这个进程的 CPU 时间、轮转时间片；
前台程序累计到 100 拍（1 秒）就终止（退出码 `-100`），后台程序没有预算。

两个从 M3 留下来的取舍：

**1. 只统计 ring 3 里的节拍。** 中断打断内核时（程序正在 `int 0x80` 里）直接跳过，
所以永远不会在系统调用中途把内核的调用栈剪掉。代价是"一直在做系统调用的程序"
能活得比 1 秒长——但它每次都在主动交还控制权，本来也不会挂死系统。

**2. 到点必须在换栈之前发 EOI。** 计时器处理函数只做标记（`proc_tick`），真正的
切换在 `isr_dispatch()` 的 `pic_irq_ack()` 之后（`proc_resched`）。顺序反了或者
漏了，IRQ0 就一直压在"服务中"状态——而且故障是**静默的**：键盘（IRQ1）照样能用，
只有时间不再前进。M3 时是"在 `user_exit()` 之前自己发一次"，M4 改成"先 EOI 再切"，
效果相同但不需要重复发 EOI。

这一阶段本身**不做**上下文切换：M3 的时间片只会"杀掉"，不会"切到下一个"。
轮转是下一节（M4）的事。

自检仍然走"看得见"的路子：`time_init()` 写完之后会把通道 0 的计数器**读回来**
（先锁存再读两字节），值必须落在 `1..11932`，否则自检行变红——这和字形上传那里
"寄存器还原对了才算成功"是同一个思路。

另外，启动自检的顺序里 timer 排在 `sti` 之前：中断此刻还是关的，所以"挂上 IRQ0"
与"时间开始走"是两件事，前者在初始化里验证，后者由 `run spin.exe` 端到端验证。

---

## 进程与调度（M4）

M4 把"用户程序 = 一次嵌套函数调用"换成真正的进程表：

| pid | 是什么 | 内核栈 |
|-----|--------|--------|
| 0 | 内核线程，就是 shell 自己（永不进 ring 3） | 引导栈 `0x90000`，44 KiB |
| 1–7 | 用户进程，各一份 | 4 KiB，静态数组在 `.bss` |

调度的全部机制是一个函数：

```c
switch_to(&old->esp, new->esp);   /* 只换内核栈指针 */
```

为什么只换 `esp` 就够：用户程序在 ring 3 被中断时，CPU 已经把 `eip/cs/eflags/
esp/ss` 压在**它自己的**内核栈上（`TSS.esp0` 指过去），`isr_common` 又压了
`pushad`。那一段栈就是完整现场。切走时把 `esp` 存进 PCB；切回来时换回去，
代码接着从 `switch_to` 里出来，一路 `ret` 到 `popad` / `iretd`——现场自己就恢复了，
不需要手工搬运任何寄存器。`switch_to` 额外保存 `eflags` 与被调用者保存寄存器
（`ebx/esi/edi/ebp`），`eax/ecx/edx` 由 C 编译器负责。

新进程第一次执行走另一条路：`proc_spawn()` 在它的内核栈上手工摆出一个
"刚被 `switch_to` 切进来"的布局，`ret` 落到 `proc_bootstrap`，那里换上用户数据段
再 `iretd`——见 `kernel/arch/switch.asm` 顶部的栈布局图。

```
system> spawn spin.exe
spawned pid 1 in the background
system> spinning forever in ring 3 (no syscalls)...
spawn spin.exe
spawned pid 2 in the background
system> spinning forever in ring 3 (no syscalls)...
ps
  pid state    ticks status  name
    0 running      0      -  shell
    1 ready      190      -  spin.exe
    2 ready       30      -  spin.exe
processes: 3 alive, 0 exited
system> _
```

这张表本身就是证据：两个死循环都还活着（`ready`，被时间片切下来），shell 仍然
能拿到 CPU 敲命令，`ticks` 说明 CPU 确实被分给了它们。

### 切走的三种情形

| 情形 | 谁触发 | current 变成 |
|------|--------|--------------|
| 时间片用完 | IRQ0 每 10 拍（100 ms） | READY，轮转给下一个 |
| 主动阻塞 | pid 0 等键盘 / 等子进程退出 | BLOCKED，被叫醒后从 `switch_to` 返回接着跑 |
| 进程结束 | `sys_exit` / `#GP` / `#PF` / CPU 预算 / `kill` | EXITED（僵尸），留到 `reap` 回收 |

节奏是两级：**轮转时间片 100 ms**（多进程时能看出交错），**前台 CPU 预算 1 秒**
（`run` 的程序超了就终止，退出码 `-100`；后台 `spawn` 没有预算，靠 `kill` 收掉）。
预算是**累计** CPU 时间，不会被"切出去又切回来"重置——否则两个死循环互相轮转就
永远死不了。

### 空闲即让出

整个系统只有一个"空闲点"：`keyboard_getc()` 里那个等按键的循环。它在 `hlt` 之前
调 `proc_idle()`——有可运行的用户进程就把 CPU 借给它，按键到了再轮转回来。所以
"shell 在等输入"和"后台程序在跑"可以同时成立，不需要额外的 idle 线程。

### 一个必须说清楚的限制

**没有阻塞式 `wait` 命令。** 没有 Ctrl+C，阻塞式 `wait` 会被一个死循环子进程
永久卡住、连 `kill` 都敲不进去。所以命令叫 `reap`（非阻塞回收），阻塞等待只发生在
`run` 内部——它自己知道在等哪个 pid。

---

## 每进程地址空间与文件调用（M4b）

M4 的进程表有一个明显的窟窿：所有进程共用 `0x400000` 那 512 KiB 窗口，两个不同的
程序不能同时活着——第二个 `spawn` 会被拒绝。M4b 把它补上：页表变成每进程一份，
程序窗口和用户栈都从**物理页框池**里现分配。

![两个不同程序同时活着，各自的页框数](docs/screenshots/08-two-programs.png)

```
system> ps
  pid state    ticks status frames name
    0 running      0      -      0 shell
    1 ready      210      -     22 spin.exe
    2 exited       5      0     22 cat.exe
processes: 2 alive, 1 exited
system> kill 1
killed pid 1
system> reap
reaped 2 processes
system> info
...
memory: 0 of 768 frames used (0 KiB of 3072 KiB pool)
```

`spin.exe` 在跑、`cat.exe` 已经退出（status 0），两个**不同**的程序同时在进程表里；
每个占 22 个页框（4 页镜像 + 16 页栈 + 页目录 + 用户页表）；`reap` 之后页框回到 0
——回收路径没有漏。

### 页框池

`kernel/mm/frame.c`：位图，768 个 4 KiB 页框，范围 **1–4 MiB**。两头都是硬约束：
下面是内核镜像、`boot_info`、VGA 和内核栈；上面 4 MiB 是恒等映射窗口的尽头
（页目录 0 号项只覆盖 0–4 MiB）。想用更多物理内存得先有一个"高空窗口"把 4 MiB
以上的页临时映射进来，这个规模不值得。

池子的范围用 E820 核对过：只有 BIOS 说"可用"的那一段才会进来，不假设
"1 MiB 以上都是 RAM"。页框的物理地址等于虚拟地址，所以内核可以直接 `memset`
一个刚分配的页框——这是恒等映射省下来的那一步。

### 建一个进程

```
paging_create_user_space(image_bytes)   页目录 + 用户页表 + ceil(image/4K) 页镜像 + 16 页栈
paging_activate(child_directory)        切 CR3
program_load(path)                      fs_read 写进 0x400000 —— 落在子进程自己的页框里
paging_activate(kernel_directory)       切回来
```

第三行是关键：`fs_read` 的目标地址是 `0x400000`，只有**切了 CR3** 之后它才指向
子进程的页框。内核区在所有地址空间里都映射着，所以切换期间内核照常运行、中断也
照常处理。

调度时同样要换：`sched_activate()` 里跟着 `TSS.esp0` 一起 `paging_activate`。
回收时 `paging_destroy_user_space()` 遍历用户页表把页框全还回去，最后还页表和页目录。

一个副作用是**程序变严了**：窗口里现在只映射文件真正占用的页，跑到自己镜像之外
立刻 `#PF`，而不是像以前那样静静读到零。

### 文件系统调用

新增三个调用，每个进程有自己的文件表（4 个 fd）：

| 调用 | 号 | ebx | ecx | edx | 返回 |
|------|----|-----|-----|-----|------|
| `SYS_OPEN` | 3 | 路径指针 | flags（bit0 = 写） | — | fd，或负错误码 |
| `SYS_READ` | 4 | fd | 缓冲区 | 长度 | 读到的字节数，0 = EOF |
| `SYS_CLOSE` | 5 | fd | — | — | 0 |
| `SYS_BRK` | 6 | 新堆末尾（0 = 查询） | — | — | 新的堆末尾 |
| `SYS_FWRITE` | 7 | 路径指针 | 数据 | 长度 | 0，或负错误码 |
| `SYS_PWRITE` | 8 | fd | 数据 | 长度 | 写入字节数，或负错误码 |

内核不缓存文件内容：fd 里只有路径、偏移和大小，每次 `SYS_READ` 走 `fs_read_at()`。
`SYS_READ` 是内核**写**用户内存，所以缓冲区检查要 `need_write = 1`——比 `SYS_WRITE`
（只读）更严。路径字符串也逐字符查页表，必须在内核缓冲装满前遇到 `\0`。

`programs/cat.c` 是第一个真正读文件的程序，也正是 M4 欠下的那条验收。

### paging 自检变成 26 条

M4b 之后有两种地址空间要验：pid 0 的内核地图（0–4 MiB + guard、没有用户窗口），
以及**现造一个用户空间**再逐条探针（镜像页、镜像之后、栈、guard），最后销毁并断言
页框一个不少地回来。后一半顺带把 `frame_alloc`/`paging_destroy_user_space` 也测了。

---

## 程序格式：PE32（M5a-1）

用户程序现在直接是 **PE32 可执行文件**（MinGW 的 `ld` 本来就在产这个），不再用
`objcopy -O binary` 压成平铺二进制。换掉的理由不是"标准更好看"，而是压扁会丢掉
加载器真正需要的信息：入口在哪、哪些字节是 bss、各节区该落在哪个地址。

加载器（`kernel/loader.c`）只认这一种格式，并且逐项校验：

| 检查 | 不通过时 |
|------|----------|
| `MZ` / `PE\0\0` / machine `0x14c` / 可选头魔数 `0x10B` | `not a PE image` |
| `ImageBase == 0x400000` | 同上（不做重定位，装到别处所有绝对地址都错） |
| `SizeOfImage <= 512 KiB` | 同上 |
| 每个节区的 `RawPtr+RawSize` 在文件内、`VA+VirtualSize` 在镜像内 | 同上 |
| `AddressOfEntryPoint` 落在一个 CODE 节区里 | 构建期就断（`check_layout.py`） |

加载方式：整个 `SizeOfImage` 先清零 → 逐节区 `fs_read_at(RawPtr, ImageBase+VA,
min(RawSize, VirtualSize))`，剩下的（`VirtualSize - RawSize`）保持零——这就是 bss，
不再需要 `objcopy` 去物化。

三件顺带的事：

1. **`run` 有格式校验了。** 以前只看文件大小，ROADMAP §1.3 里实测过：把
   `hello.bin` 覆盖成 3 字节 `hi\n` 再 `run`，CPU 在残留内存里跑飞、整机卡死。
   现在 `write bad.exe hi` 之后 `run bad.exe` 只会得到 `not a PE image`。
2. **入口显式化**：`program_entry` 不再必须是源文件里第一个函数——入口由
   `AddressOfEntryPoint` 给出（`proc_spawn` 把它填进 iret 帧的 eip）。
3. **体积减半**：`hello.exe` 5934 字节（原 `hello.bin` 12344），其余 5234 字节。
   省掉的是压扁时为了 4 KiB 对齐而补的零。

### 程序侧运行环境（M5a-2）

`userlib/` 是每个程序都会链上的最小运行时：

| 文件 | 内容 |
|------|------|
| `crt0.asm` | 入口桩：从栈上取 `argc/argv` → 调 `main` → `sys_exit(返回值)` |
| `printf.c` | `%d %u %x %c %s %p %%` + 0 填充宽度，底层只有 `sys_write` |
| `string.c` | `memset/memcpy/memcmp/strlen/strcmp/strncmp/strcpy` |
| `malloc.c` | 基于 `SYS_BRK` 的 bump 分配器，`free()` 是空操作 |
| `init.c` | 空的 `__main`：PE 目标的 GCC 会在 `main` 开头插 `call __main`，不链运行时就得自己给 |

于是程序写普通的 C 就够：

```
system> run hello.exe alpha beta
Hello from ring 3!
my cs = 0x001b, cpl = 3
argc = 3
  argv[0] = hello.exe
  argv[1] = alpha
  argv[2] = beta
...
malloc: 98304 bytes at 0x00480000, verify ok
returning 0 from main
program exited with status 0
```

内核那边补了两块：

- **argv 摆到用户栈**：`proc_spawn()` 在子进程的地址空间里写 `[argc][argv…][NULL]`
  和一串字符串。字符串必须放在**指针数组之上**——放到下面会被程序自己的第一个
  栈帧踩掉，第一版实现里 `argv` 全是空串。
- **`SYS_BRK`**：把堆末尾往上推，顺带从页框池分配并映射新页。堆从 `0x480000`
  开始（镜像窗口之后、用户栈之前），上限 512 KiB；`malloc` 就建在它上面。

---

### 错误码分段

内核的错误码按模块分区间，互不重叠：

| 区间 | 来源 | 例 |
|------|------|----|
| `-101`..`-110` | 文件系统（`fat16.h`） | `-101` 没找到、`-107` 只读、`-108` 已存在 |
| `-201`..`-203` | 系统调用（`syscall.h`） | `-201` 不认识的调用号、`-202` 缓冲区地址非法、`-203` fd 用完了 |
| `-301`..`-304` | 进程（`proc.h`） | `-301` 进程表满、`-302` 页框不够、`-304` fd 用完了 |
| `-401` | 程序加载（`loader.h`） | 不是能加载的 PE32 |

以前这些码是各模块各自从 `-1` 开始数的：`-1` 同时是"文件没找到""不认识的系统
调用号""进程表满"，`strerror()` 只能猜。分段之后 `userlib/errors.h` 的镜像与
`strerror()` 都是一对一翻译，`tools/unit_test.c` 还会逐条对拍内核头文件。

---

## 终端体验与文件改名（M6a）

### 滚屏回看 + 命令历史

以前屏幕上的内容是"最后 25 行，滚出去就没了"，现在两头都补上：

| 按键 | 作用 |
|------|------|
| **PageUp / PageDown** | 往回 / 往前翻一屏（23 行），最多 256 行；翻回去时第 25 行是反色状态条（`-- scrollback: 17 lines back, PgDn to return --`），光标隐藏 |
| **Shift+上 / Shift+下** | 往回 / 往前**滚一行**（方向键不带 Shift 时是命令历史） |
| **Home / End** | 跳到历史最开头 / 直接回实时视图 |
| **上 / 下** | 翻命令历史（最近 8 条，重复命令不记）；往上翻时会先把手头半行存着，按回来还在 |

回看期间**新的输出不会抢屏**：视图原地不动，状态条上会追加 `(+N new)`；敲任意字符（或 End）才回到实时视图。

实现上 console 分了两层：`shadow[25][80]` 是屏幕上那 25 行的影子，`history[128][80]`
是滚出去的行。回看 = 把 history 的尾巴和 shadow 的开头拼成 25 行拷进显存——不用
重打任何东西，也不用改上层。任何新输出都会自动跳回实时视图。

### `mv`：改名不搬数据

`fs_rename(old, new)` 只在目录里重写条目：读出旧条目的簇链/大小/属性，在目标目录
挂一个新条目指向同一条链，再把旧条目标记删除。顺序是**先挂新的、再摘旧的**——
反过来的话，挂新条目失败就会丢掉文件（数据还在但没人引用）。

为此把 `dir_delete_entry()` 拆成两步：`dir_unlink_entry()` 只摘目录项（改名用，
簇链所有权已经转给新条目），`dir_delete_entry()` 在它之上再释放簇链。

限制：只支持**文件**（目录改名要同时改子目录里的 `..`）；目标是目录、或者源是
只读文件时拒绝。

### `cp`：程序侧写文件

新增 `SYS_FWRITE(path, buf, len)`（整文件覆盖写），于是用户程序能存东西了。
`programs/cp.c` 是第一个例子：读源文件进 `malloc` 出来的缓冲，再一次性写出去，
上限 256 KiB（堆一共 512 KiB，而且 `malloc` 是 bump 分配器）。

```
system> run cp.exe b.txt c.txt
cp: b.txt -> c.txt (9 bytes)
program exited with status 0
```

---

---

## 大内存：高内存窗口与页框池（M7）

M7 之前页框池只有 768 个（3 MiB），`PROC_MAX` 8，堆上限 512 KiB——因为内核只
恒等映射了 0–4 MiB，而且 4–8 MiB 那 4 MiB 是每进程的程序窗口，不能拿来做恒等映射。

### 池子扩到 E820 的全部（≤256 MiB）

`frame_init()` 不再"找一段 1–4 MiB"，而是遍历 E820、把**所有** 1 MiB 以上的
可用段都收进池（跳过 0xA0000 图形区、PCI 空洞这类保留段）。两张位图分别表示
"这段属于可用内存"和"已经分配出去"——分开才能让 `frame_free()` 区分"还给池子"
和"这地址根本不存在"。QEMU 默认 128 MiB 下：**32480 个页框**。

### 高内存窗口

4 MiB 以上的页框没有恒等映射，于是开了一个 4 MiB 的窗口：

```
0xF0000000 + slot*4096  ←→  任意物理页框（slot 0..1023）
```

`paging_window_map(slot, frame)` 改一项 PTE + `invlpg`，`paging_window_unmap()`
抹掉。窗口的页表在内核 `.bss` 里（4 KiB，1024 项），**所有地址空间共用**——
用户进程的页目录建的时候会把这一项一起拷过去。

用法只有两句：

```c
uint32_t *page = paging_window_map(0, frame);
memset(page, 0, PAGE_BYTES);
paging_window_unmap(0);
```

### 一条不能越过的界线

**页目录/页表必须从低池拿**（`frame_alloc_low()`，只扫 1–4 MiB）。原因很实在：
内核是直接拿页框号当指针写 PTE 的（`pt[index] = frame | flags`），页表要是住在
4 MiB 以上，这句就 #PF 了。数据页（程序镜像、用户栈、堆）可以住在任何地方，
因为它们只通过窗口或用户映射访问。

所以 `paging` 的自检里加了一条：**先占住低池，直到拿到一个 4 MiB 以上的页框**，
然后在窗口里写图案、解除映射、再映射回来读——这是"内核真的用上了高内存"的唯一
直接证据。

### 顺带的三个上限

| 项 | 之前 | 现在 |
|----|------|------|
| 页框池 | 768（3 MiB） | 32480（127 MiB，上限 256 MiB） |
| 进程槽 | 8 | 16 |
| 每进程堆 | 512 KiB | 3.4 MiB（`0x7E0000`，用户栈 guard 之下） |

---

---

## 按需分页（B2）

栈和堆以前是**创建时一次性映射**的：16 个栈页、每次 `brk` 把新页全分配掉。
结果是 `spawn` 一个只压了几层栈帧的程序也要占满 64 KiB 栈 + 堆的每一页。

现在改成**只预留、碰到才给**：

- 预留的 PTE 只有软件位 `PAGE_SOFT_RESERVED`（bit 9）和 USER，没有 PRESENT。
- `#PF` 先问 `paging_fault_in()`：这是不是一页合法的预留区？是就分配页框、
  经窗口清零、把 PTE 改成 `present|rw|user`，然后**让那条指令重跑**。
- 不是预留区（野指针、越界）照旧终止程序；内核态踩到别处照旧停机。

```
ps
  pid state    ticks status frames name
    0 running      0     -      0 shell
    1 exited       7     0      8 cat.exe      <- 8 个页框，之前是 22
```

### 为了让这条成立，改了两处结构

1. **异常处理函数现在返回 int**：`isr_dispatch` 以前处理完异常一律"用户态杀程序 /
   内核态停机"，处理器没有机会说"我修好了"。现在 `page_fault` 返回 1，派发器
   直接 `return`，iret 回去重跑那条指令。
2. **区间检查要看原始 PTE**：`paging_user_range_ok()` 依赖 `paging_lookup()`，
   而它对"不存在"的页直接返回 0——预留页会被一刀切判死。加了 `raw_entry()`
   （不要求 PRESENT），预留页按"合法、内核碰它时会先兑现"处理。

### 一个必须处理的情况

`sys_read` 会把文件数据**直接写进用户缓冲**，而那页可能用户还没碰过（`malloc`
只预留）。所以内核态也会遇到预留页的 `#PF`——`paging_fault_in()` 因此不区分
CPL，只要地址是预留区就兑现。预留位只存在于用户窗口的 PTE 上，内核别处的
`#PF` 仍然 panic，不会被这条掩盖。

---

## 用户侧 libc（M6c 第一批）

`userlib/` 不是"随便几个字符串函数"，而是按**能不能在主机上测**分层的。
格式化核心（`format.c`）是个纯函数：它只认一个"输出回调"，`printf` 传的是
"攒够一块就 sys_write"，`snprintf` 传的是"塞进定长数组并按标准截断"。

| 文件 | 内容 | 主机侧单测 |
|------|------|------------|
| `string.c` | `memset/memcpy/memcmp`、`strlen/strnlen`、`strcmp/strncmp/strcasecmp/strncasecmp`、`strcpy/strncpy/strcat/strncat`、`strchr/strrchr/strstr`、`strtok` | ✅ |
| `ctype.c` | `isdigit/isspace/isalpha/isalnum/isupper/islower/isprint/isxdigit/ispunct`、`toupper/tolower` | ✅ |
| `stdlib.c` | `atoi/atol/strtol/strtoul`（含 `0x`/八进制前缀）、`abs/labs`、`qsort`（Lomuto + 小数组插入排序）、`bsearch` | ✅ |
| `format.c` | 格式化核心（`%d %i %u %x %c %s %p %%`、`l` 修饰、宽度/`0`/`-`），`vsnprintf/snprintf/sprintf` | ✅ |
| `printf.c` | `printf/puts/putchar`：把格式化核心接到 `SYS_WRITE` 上（512 字节一块，流式不截断） | ❌ 要 QEMU |
| `errors.c` | `errno`、`strerror()`（内核负错误码 → 一句话） | ✅ |
| `file.c` | 带缓冲的文件流：`fopen/fclose/fgets/fputs/fgetc/fputc/fread/fwrite/fflush/ftell/feof/ferror`、`stdout/stderr` | ❌ 要系统调用 |
| `process.c` | `exit()`、`abort()`（134） | ❌ 要 `SYS_EXIT` |
| `limits.h` / `stddef.h` | 数值边界、`offsetof`、把 `types.h` 转出来 | ✅ |
| `alloc.c` | 区域分配器：首次适配 + 切分 + 相邻合并 + 重复释放检测 | ✅ |
| `malloc.c` | 把 `alloc.c` 接到 `SYS_BRK` 上（按 32 KiB 扩堆）、`strdup` | ❌ 要 `SYS_BRK` |

前三个文件刻意不 include `syscall.h`——它们是纯函数，`tools/unit_test.c` 直接链接
进去测（现在一共 132 条断言）。这条界线也是写新函数的规矩：**能用纯函数写的就别碰
系统调用**，否则只能靠几分钟一轮的端到端回归。

### 程序体积

libc 是整份静态链接进每个 PE 的。开 `-ffunction-sections` + `--gc-sections` 之后
只保留真正用到的函数：`cat.exe` 8.7 KiB、`hello.exe` 11.7 KiB、`grep.exe` 9.8 KiB
——比不开裁剪时小 5 KiB 左右。

---

---

## 流式文件写入（M6b）

### 增量写：`fs_write_at()`

以前写文件只有两条路：`write` 命令（≤511 字节）和 `SYS_FWRITE`（整个文件一次性
塞进去）。现在有了按偏移写：

```
fs_create(path)                          新建，或清空（释放簇链、大小归零）
fs_write_at(path, offset, data, length)  offset 必须 <= 当前大小
```

`offset == 大小` 就是追加，`offset < 大小` 就是覆盖，两者都不需要在中间挖洞——
FAT 没有 sparse，中间的空洞得真的分配簇写零，所以这里直接拒绝（返回
`FS_ERR_BAD_NAME`），而不是悄悄写出一堆零。需要时会一路扩簇并更新目录项里的大小。

底层是扇区粒度的读-改-写：一次调用可以跨扇区、跨簇，`write_in_cluster()`
负责拆分。

### fd 的读写位

`SYS_OPEN` 的 `flags` 现在有意义了：**bit0 = 写**。写模式打开时会先
`fs_create()` 把目标清空——这样"写程序"永远从空文件开始，不会读到上一次留下的
尾巴。写模式打开的文件才能 `SYS_PWRITE`，只读打开的会返回负错误码（不是静默失败）。

`SYS_PWRITE(fd, buf, len)` 按 fd 记录的位置写，写完把位置和大小一起往前推。

### 两个程序

| 程序 | 做什么 |
|------|--------|
| `run cp.exe <src> <dst>` | 4 KiB 一块地流式复制；**不再受堆大小限制**，只受磁盘空间限制 |
| `run grep.exe <pattern> <file>` | 按行过滤，打印命中的行（退出码 0 = 有命中）；行缓冲 256 字节 |

```
system> run cp.exe docs/notes.txt copy.txt
cp: docs/notes.txt -> copy.txt (2889 bytes)
program exited with status 0
system> run grep.exe identity copy.txt
  * identity mapped: virtual == physical for the kernel region
grep: 1 line matched
```

还有一个只有断言才看得出来的细节：**写模式必须真的截断**。否则 `cp` 一个更小的
文件到旧文件上，旧内容的尾巴还在——`trunc_cp`/`trunc_size` 两条用例就是盯这个的
（300 字节的文件被 3 字节覆盖后，`ls` 必须是 `3 bytes`）。

---

## 运行时布局

```
0x00400   BIOS 数据区
0x04000   boot_info     引导器写给内核的交接信息（见 include/boot_info.h）
0x05000   E820 表       最多 64 条，每条 24 字节
0x07C00   stage1        引导扇区
0x07E00   stage2        最小 GDT + 进入保护模式
0x09000   kernel        内核镜像（.text 起点），含 GDT/TSS、IDT、页表和用户态入口栈
0x1E000   user_table    用户页表（映射 0x400000--0x7FFFFF），见 `paging`
0x1F000   kernel_table  内核页表（映射 0--1 MiB，0x84000 一页除外）
0x20000   page_directory 页目录（CR3 指向它，只有 0 号和 1 号项非零）
0x84000   内核栈 guard  —— 不映射
0x90000   内核栈顶      ESP 初始值，向下生长（可用 44 KiB）
0xB8000   VGA 文本缓冲
0x400000  程序镜像      run 加载的 PE32 镜像，最大 512 KiB
0x7EF000  用户栈 guard  —— 不映射
0x7F0000  用户栈        64 KiB，栈顶 0x800000，向下生长
```

镜像末端（含 `.bss`）目前是 `0x46824`，离第一个 guard 页还有 240 KiB 余量。

为什么内核有两块栈：`0x90000` 是 `_start` 拿到的引导栈，shell 的整条调用链都压在
它下面；TSS 的 `esp0` 指向 `.bss` 里另一块 16 KiB 的栈，用户态被中断或执行
`int 0x80` 时 CPU 从 `esp0` 开始压栈。两块不能是同一处——否则压进去的栈帧会正好
覆盖 shell 里挂起的调用帧，程序退出后回到的就是一个被写烂的现场。

`tools/check_layout.py` 会断言内核镜像末端留在 **guard 页 `0x84000`** 之下（以前是
`0x90000`；有了 guard 页之后那条线往前挪了一页，否则镜像本身会长进不映射的区域），
并且断言页目录与两张页表 4 KiB 对齐、互不重叠。

`0x9000` 这个地址由三处约定共同保证，`check_layout.py` 会逐一断言：

1. `boot/boot.asm` 里 `KERNEL_BASE equ 0x9000`，并把引导器补齐到 `KERNEL_BASE - 0x7C00`；
2. 链接用 `--image-base=0x8000`——PE 的首个节区落在 `base + 0x1000`，所以 `.text` 恰好是 `0x9000`；
   写成 `0x9000` 会让 `.text` 跑到 `0xA000`，所有绝对地址整体偏移 `0x1000`；
3. `kernel/arch/entry.o` 必须排在所有目标文件之前，`_start` 才会落在镜像首字节。

---

## 几个刻意的设计决定

**构建声明只有一个来源**。所有规则都在 `Makefile` 里，`build.ps1` 只负责找到
`mingw32-make` 并把 `-Clean`/`-Run` 转过去——两套构建脚本迟早会分叉（改了一边忘
了另一边）。布局断言住在 `tools/check_layout.py`，make 和 PowerShell 调的是
同一份。数据盘不做增量：`fsroot/` 里有带空格的文件名，make 的 `$(wildcard)` 会被
空格切碎，而重建整个盘只要 0.08 秒，用 `FORCE` 更简单也更可靠。

**`.bss` 物化进镜像**。内核没有清零 `.bss` 的代码（PE 镜像也没有加载器来做这件事），
所以构建时用 `objcopy --set-section-flags .bss=alloc,load,contents` 把 `.bss`
按实际长度补零写进 `kernel.bin`。加载到内存后它就是清零状态，代价是镜像大 3.7 KiB。
`check_layout.py` 会断言 `kernel.bin` 覆盖到了最高节区末端，防止这条约定被破坏。

**内核字符串必须是 ASCII**。VGA 文本模式没有中文字形，UTF-8 字节写进显存只会变成乱码。
`tools/check_ascii.py` 在构建第一步扫描所有字符串字面量（先剥掉注释，所以注释里的中文不受影响）。

**引导器不负责显示**。stage1/stage2 只打印两行进度的信息，E820 表交给内核的 `mem` 命令显示。
控制台逻辑只存在一份，不会出现"引导器和内核各有一套滚动代码"的重复。

**中断处理只做最少的事**。IRQ1 处理器只取出扫描码、翻译成字符、塞进环形缓冲，
不碰控制台，避免在中断上下文里产生重入。shell 主循环用 `hlt` 睡眠等待。

**"线程"就是一份内核栈**。M1–M3 用"嵌套函数调用"跑程序（`user_enter` 用 iret
掉进 ring 3，`sys_exit` 把 esp 拔回调用点），那个模型只能有一个程序。M4 之后
每个进程有自己的 4 KiB 内核栈，切换只是 `switch_to(&old->esp, new->esp)`；
ring 3 的现场本来就在那块栈上，不需要搬运寄存器。这条路上踩过的两个坑没有消失，
只是搬进了 `switch_to`：

- **`eflags` 必须跟着上下文走**。`int 0x80` 是中断门，CPU 进来时清 IF；直接 `ret`
  回用户态的写法（M1）会让内核从此关着中断跑。现在 `switch_to` 保存/恢复 `eflags`，
  恢复路径各自收尾（用户进程靠 `iretd`，pid 0 靠 `sti`）。
- **被调用者保存寄存器要进上下文**：`ebx/esi/edi/ebp` 在 C 调用约定里由被调用者
  保存，而用户程序可以随便踩它们。

**EOI 必须在换栈之前发**。计时器处理函数只做标记（`proc_tick`），真正的切换在
`isr_dispatch()` 的 `pic_irq_ack()` **之后**（`proc_resched`）。顺序反了或者漏了，
IRQ0 会一直压在"服务中"，而且故障是静默的：键盘照常可用，只有时间不再前进。

**用户态异常只杀程序**。异常处理先看 `cs` 的低两位：CPL=3 就打印一行诊断、
把当前进程标成僵尸（退出码 `-(向量号 + 1)`）再切到别的进程；CPL=0 才打印完整
现场并停机。这样一个有 bug 的程序不会顺手带走整个系统，也不会挡住 shell。

**TSS 只在必要的地方用**。没有硬件任务切换（不 `ljmp` 到 TSS 选择子），TSS 只提供
`ss0/esp0` 和"没有 I/O 位图"两件事——后者让 ring 3 的 `in`/`out` 一律 `#GP`，
用户程序想碰硬件只能走系统调用。

**写盘先改 FAT、再写目录项**。创建一个文件的顺序是：分配簇并串链 → 写数据扇区 →
写 LFN 条目 → 最后写短名条目。短名条目是提交点，前面任何一步失败都不会留下
"有目录项但数据没写"的文件。每个 FAT 扇区都是"读-改-写"，并且同步所有 FAT 副本。

**新条目必须紧接在最后一个有效条目之后**。目录里第一个 `0x00` 就是结束标记，
遍历到它就停——所以不能绕过中间那段 `0x00` 去用更靠后的槽位。这不是理论问题，
是实测出来的：512 字节簇里只剩 12 个空槽、要放一个 21 条的 LFN 序列时，先扩簇
再从新簇开头写，前面 12 个槽位留着 `0x00` 没动，于是目录项"藏"在结束标记后面，
`ls` 和 `cat` 全都看不见它（文件确实在盘上，7-Zip 也看得见）。`dir_reserve_run()`
现在的做法是：只有空槽一直延伸到目录末尾（或目录整个满了）才扩簇，并且仍然从
那段空槽的起点开始写。

**一页 FAT 写回缓存**。分配簇是"读一页 FAT、改一项、写两份"，如果每个簇都做一遍，
写 128 KiB 就要 1536 次扇区操作。`table.c` 缓存**一页** FAT 扇区（FAT32 的表有
504 KiB，整表装不进静态缓冲），配上 FSInfo 里的 `next_free` 作分配起点，连续分配
几乎总命中同一页；`fat_sync()` 在每个对外接口的出口把脏页与 FSInfo 落一次盘。
`fstest fill` 填满 64 MiB 的盘从"几分钟"变成"十几秒"，而磁盘上的结果一模一样
（空闲簇数、7-Zip 的 Free Space 都能对上）。

**变体只在一处分叉**。`g_fat.is_fat32` 决定表项宽度、根目录形态和 EOC 判定，
其余全部共用；`volume_start` 把"卷从哪里开始"变成一个字段，于是 superfloppy 和
分区卷走同一条代码路径。这也是为什么"加 FAT32"没有变成"第二份文件系统"。

**超出一屏就分页，不截断**。`ls` 与 `cat` 以前各有一次静默丢数据：`ls` 只列 32
项、`cat` 只读 2047 字节，多出来的部分连提示都没有。现在的做法是"一页 + `-- more --`
+ 空格继续"：`fs_list()` 多了 `skip` 参数（分页取下一页），新增 `fs_read_at()`
按偏移读（不再需要把整个文件塞进固定缓冲）。分页提示会被退格擦掉，所以它不占屏
幕行数，也不会在日志里留下"半个提示"。

**`cd` 住在 shell 里，不在文件系统里**。`current_dir` 是 shell 的一个静态字符串，
所有命令先把它和参数拼成绝对路径（顺便折叠 `.` 和 `..`）再交给 `fs_*` 层。
cwd 是"进程"的属性，等 M4 有进程表时它才应该搬到 PCB 里去；现在放进 FS 层只会
让"文件系统"多背一个它不该有的概念。

**防误删靠属性，不靠目录**。随盘文档和示例程序都带 FAT 只读位（0x01），`rm` 和
`write` 直接拒绝。把文档放进 `DOCS/` 只是让根目录干净，真正挡住手滑的是属性——
而且它是标准 FAT 语义，Windows 资源管理器显示成"只读"，7-Zip 也认得。
代价是系统内部解不开这个保护（没有 `chmod`），要改就改 `fsroot/` 重新构建，这对
"随盘文档"正好是想要的行为。

**文件系统按职责分文件，不按行数**。`fs_internal.h` 是唯一的内部契约，五个文件
各管一件事：卷几何与变体（`mount.c`）、FAT 表（`table.c`）、目录结构与槽位
（`dir.c`）、名字编码（`name.c`）、路径解析与对外接口（`api.c`）。加 FAT32 时只
动了前两个加 `dir.c` 的根目录分支，名字上限从 63 提到 255 时只动了两个常量——
而不是在一千多行里找位置。

**长名是派生的，不是权威的**。名字超过 8.3、含小写或空格时才生成 LFN 目录项，
短名由 `make_short_name()` 按 Windows 的 `NAME~1.TXT` 规则派生并查重。
读取时用 LFN 里的校验和比对短名，校验不过就退回短名——这样即使遇到别的系统
写的、LFN 损坏的镜像，也仍然能按短名访问文件。

**分页是恒等映射，而且一次都不改**。没有物理页分配器，"映射到别处"没有意义；
恒等映射让打开 `CR0.PG` 前后逐字节等价，风险最小。页表搭一次用到底，所以
`invlpg` 都不需要——`mov cr3` 自己就把 TLB 冲干净了。按需映射留给 M4：
有了每进程地址空间，才谈得上"分配一个新页再填进去"。

**内核区只映射到 1 MiB**。多映射一段看起来无害，代价是内核里写错指针（比如
`0x200000`）变成"悄悄改掉某块没人用的物理内存"，要等到很久以后才炸。只映射真正
用到的 1 MiB，错误立刻变成一条带 `CR2` 的 `#PF`。这条同样适用于用户程序：
`0x480000` 以上没有页表项，越界就是越界，不会"恰好还能用"。

**guard 页比"大一点的内存"便宜得多**。内核栈下面一页不映射，栈就只剩 44 KiB 可用；
换来的是栈溢出从"静默覆盖内核数据"变成一条可见异常。代价（shell 与 `fstest` 的
大缓冲必须放 `.bss`）是明账：`pattern_buffer` 那 128 KiB 从来就在 `.bss` 里。

**页表的对齐放在构建期断言里**。`CR3` 错位只会表现为开机即三重故障，运行期没有
任何现场可查；而 `nm` 一眼就能看出符号是不是 4 KiB 对齐。能用构建期抓住的东西
不要留给运行期，这条和"分区偏移算错"是同一类问题。

**先"杀"再"调度"**。M3 只做超时终止，不碰上下文切换。这不是偷懒：能挂死的只有
"用户程序不交还控制权"这一件事，把它杀掉就已经消灭了整类问题；而上下文切换必须
和进程表、每进程内核栈、调度策略一起做，单独上马只会变成一堆补丁。

---

## 范围（有意不做的部分）

| 不做 | 原因 |
|------|------|
| 改名 / 截断 / 复制 | 只做了"建文件、覆盖、删除、建目录、删目录"这几件事 |
| 崩溃一致性 | 写到一半掉电可能留下孤儿簇，没有日志或双写 |
| FAT12 / exFAT / 多卷 | 变体只有 FAT16 与 FAT32 两种；`g_fat` 是单卷的 |
| 校验 FAT 非法字符（`* ? : < > \|`） | 这些名字 Windows 建不出来；真要互操作再补 |
| 按需分页 / 换出 / 堆 | 页框是创建进程时一次性分配的，没有 `SYS_BRK`/`malloc` |
| 文件写入 / 目录操作 | 只有 `open`/`read`/`close`，写文件仍只能走 shell 的 `write` |
| 程序读写文件 | 只有 `exit` 和 `write` 两个系统调用；`SYS_READ`/`open` 跟着 libc（M5） |
| 优先级与公平性 | 纯轮转，没有优先级、没有 sleep、没有 CPU 占用统计以外的策略 |
| 64 位 | 按要求保持 32 位 |

---

## 测试

`tools\smoke_test.ps1` 无头启动 QEMU，通过 monitor 的 `sendkey` 真实敲入命令，
然后直接读 `0xB8000` 显存校验屏幕文字（不依赖截图）。共 136 项：文件系统读写、
只读属性、目录增删、长文件名、ring 3 与系统调用、两种 `#PF`、CPU 预算终止、
页表自检、进程表与后台程序、程序读文件、字形切换、`cd`/`pwd`/`df`、`help <cmd>`、
`ls`/`cat` 分页、大文件、255 字符名、满盘。

还有一层**主机侧单元测试**（`make unit`，不到一秒，每次构建都跑）：路径折叠、
PE 头解析与各类畸形输入、LFN 校验和与编码往返、用户侧 libc 的字符串/字符分类/
数字解析/排序/格式化输出/错误码镜像/分配器合并，共 132 条断言。它们覆盖的是"算错了
不会崩、只会悄悄错"的纯函数——端到端回归几分钟一轮，不适合拿来试边界。

脚本会**先自己解析镜像的分区表与 BPB**，判断这是 FAT32 还是 FAT16 盘，再据此
决定"自检行该报 FAT32 还是 FAT16"，所以同一份用例可以跑两套盘：

```powershell
.\tools\smoke_test.ps1                         # FAT32 + MBR，136 项
.\tools\smoke_test.ps1 -Disk build\disk16.img  # FAT16 superfloppy，136 项
```

```
测试盘: disk.img  FAT32, 126976 个簇 × 512 字节, 卷起点 LBA 2048
[ 1/93] PASS  boot           包含 'FAT32 filesystem'
[ 2/93] PASS  boot_font      包含 'VGA font ('
[ 3/93] PASS  boot_paging    包含 'paging + guard pages'
[ 4/93] PASS  boot_pit       包含 'PIT 100 Hz'
[ 5/93] PASS  boot_proc      包含 'process table (pid 0 = shell)'
[ 6/93] PASS  help           包含 'list all commands'
...
[21/93] PASS  ls_more        包含 '-- more --'
[22/93] PASS  ls_page2       包含 '25 entries'
[32/93] PASS  font_rom       包含 'font: VGA ROM 8x16'
...
[59/93] PASS  run_pf_cr2     包含 'CR2=0x00009000'
[63/93] PASS  run_guard_exit 包含 'program exited with status -15'
[64/93] PASS  run_spin_kill  包含 'cpu budget exceeded'
[65/93] PASS  run_spin_status 包含 'program exited with status -100'
...
[75/93] PASS  spawn1         包含 'spawned pid 1 in the background'
[76/93] PASS  spawn2         包含 'spawned pid 2 in the background'
[77/93] PASS  ps_two         包含 'processes: 3 alive, 0 exited'
[78/93] PASS  busy           包含 'another program is loaded'
[83/93] PASS  reap_two       包含 'reaped 2 processes'
[86/93] PASS  paging_fail    包含 ', 0 failed'
...
[92/93] PASS  fstest_fill    包含 'free clusters back to'
[93/93] PASS  after_fill     包含 'DOCS'
```

`run_ring3` 校验程序自己读出的 `cs`，`alive` 在三次"程序死掉"（`#GP`、两种 `#PF`、
时间片）之后接着执行 `ls`——这几条一起证明了"确实进了用户态"、"用户态出错没有
带走内核"、"死循环也不会挂死整机"。

`run_spin_kill` 是**唯一一条能证明 PIT 真在走的端到端断言**：`spin.exe` 从头到尾
不做系统调用，唯一的出路是 IRQ0 把它掐掉；如果定时器没工作，这一条会一直等到
5 秒超时才失败。

分页的用例刻意拆成两条：`ls_more`/`cat_more` 只断言 `-- more --` 出现（此时 shell
停在提示上，屏幕不再变化，抓屏是确定的），下一条只发送一个空格、断言"继续之后才能
看到的文字"（`25 entries` / 最后一页的内容）。这样即使分页坏成"一次性全打印"，
第一条也会失败，而不是被第二条悄悄放过。

`paging_fail` 断言的是 `, 0 failed` 而不是 `24 passed`：以后往探针表里加条目不用
回来改回归脚本。两种 `#PF` 各断言三件事（`CR2` 的值、错误码的解读、退出码 `-15`），
因为"程序死了"和"程序因为什么死了"是两件事。

`pwd` 的三个用例把期望写成"换行 + 路径 + 两个空格"（例如 `'\n/a/b  '`），因为显存
抓出来是 80 列定宽的，只有这样才能把 `/a` 与屏幕上残留的 `/a/b` 区分开。

### 自检：`fstest`

有三件事用 shell 的 `write` 表达不了（它一次只写 511 字节的文本），但它们正是
FAT32 阶段最需要证明的路径，所以做成了内核里的诊断命令：

| 子命令 | 检查什么 | 通过时打印 |
|--------|----------|------------|
| `fstest big` | 一次写 128 KiB 再逐字节读回（512 字节簇下跨 256 个簇），校验链分配、按链写、按链读、`stat` 的大小、删除 | `big: 131072 bytes across 256 clusters, read back byte for byte` |
| `fstest names` | 255 字符名能建/stat/列出/删；256 字符必须报 `invalid name` | `names: 255 chars created, stat, listed and deleted; 256 chars rejected` |
| `fstest many` | 建一个 25 个文件的目录给 `ls` 分页用（`fstest many clean` 删掉） | `many: created 25 files in many (ls it to see paging)` |
| `fstest fill` | 把盘写到满（必须返回"空间不足"），再把文件与目录全部删掉，**空闲簇数必须回到原值** | `fill: 495 files of 128 KiB, full, then free clusters back to 126915` |

`fill` 是所有失败的照妖镜：簇链释放漏了一个、FSInfo 计数错了一位、目录扩簇没收
回来，最后的空闲簇数就对不上。它要写满 64 MiB（约 495 个文件），在 QEMU 里十几秒，
`fstest` 不带参数时不会跑它（只跑 big + names）。

写测试会改动数据盘，所以每次都先把镜像复制一份再跑，保证测试可重复、仓库里的
镜像不被污染。

### 自检：`paging`

分页没有"看得见"的行为，所以它自带一张断言表（`kernel/mm/paging_test.c`）：
13 条按地址的探针 + 8 条区间检查 + 3 条状态检查，共 24 条，全过时只打一行。

| 检查什么 | 例子 |
|----------|------|
| 该在的页在不在、权限对不对 | 程序窗口第一页/最后一页必须是 `user rw`；内核镜像那页必须 **不是** user |
| 该没有的页是不是真的没有 | 两处 guard 页、`0x480000`（窗口之外）、`0x100000`（1 MiB 以上）|
| 区间检查的边界答案 | 整个 512 KiB 窗口可写；跨页缓冲区可读；内核地址必须被拒；`0xFFFFFFF0 + 0x20` 不能因为回绕被当成合法区间 |

这 24 条不是装饰：`paging_user_range_ok()` 里"页地址与字节地址比大小"那个 bug
就是被"整个窗口可写"这条抓出来的（见"分页与内存隔离"一节），症状表现为
`hello.exe` 打印 `my cs = , cpl =`——少了个数字。

### 用 7-Zip 独立校验

生成的镜像可以用 7-Zip（或 Linux 的 `mount`）独立校验，确认结构本身合法：

```
7z l build\disk.img
Type = MBR
Path = 0.fat            File System = FAT32-LBA   Offset = 1048576
Type = FAT              File System = FAT32
Cluster Size = 512      Label = SYSTEM

7z l build\disk16.img
Type = FAT              File System = FAT16
Cluster Size = 2048     Label = SYSTEM
```

构建时还会自动跑一遍 `check_layout.py disk`：解析镜像自己的分区表与 BPB，断言
`hidden_sectors == 分区起点`、簇数区间与分区类型码一致、FAT 足够大装下所有簇、
两份 FAT 内容相同、FAT[0] 的介质字节与 BPB 一致、FSInfo 的三个签名与
`free_count`/`next_free` 合法、备份引导扇区与主引导扇区逐字节相同。分区偏移算错
是"所有 LBA 一起错"的故障，在构建期抓住比在 QEMU 里猜便宜得多。

## 显示后端（F1b）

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
- **字符网格镜像放在 0x80000**，两种后端都写。VBE 图形模式下 0xB8000 不再是普通
  内存（`pmemsave 0xb8000` 读回全 0），回归脚本靠这份镜像读屏，所以 143 项用例
  在两种后端下都能跑，不用改脚本的断言。

现在的局限（F1c/F1d 解决）：像素模式**还没有光标**、回看状态条没有反色高亮、
滚屏是整屏重画而不是按行搬移。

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
| `10-scrollback.png` | PageUp 回看 128 行（状态条 + 隐藏光标） |
| `11-mv-cp.png` | `mv` 改名 + `run cp.exe` 复制（程序侧写文件） |
| `12-stream-copy.png` | `cp` 流式复制 2.9 KiB 文件 + `grep` 命中/未命中（退出码 0/1） |
| `13-high-memory.png` | M7：`info` 显示 32480 个页框 / 127 MiB 池，`paging` 26 项自检全过 |
| `14-sticky-scroll.png` | 回看中被 `tick` 的输出追着打：视图不动，状态条 `(+153 new)` |
| `15-line-scroll.png` | PageUp + 两次 Shift+Up = 25 行（逐行滚动） |
| `16-demand-paging.png` | B2：`cat.exe` 只占 7 个页框（之前 22 个），`info` 显示 9/32480 |
| `17-file-streams.png` | `cat` 用 `fgets` 重写后的输出 + `wc` 的错误路径（strerror） |
| `18-vbe-probe.png` | F1a：启动自检报出 dispi 的 ID 与 LFB 基址 |
| `19-framebuffer-console.png` | F1b：1024×768 像素控制台（同样的 shell 与程序输出） |

复现它们用 `build/shot.ps1`（gitignored 的临时工具）：启动 QEMU、`sendkey` 敲命令、
`screendump` 出图，再转成 PNG。

---

## 路线图

阶段 0–9 **全部完成**：构建增量化、文件系统结构重构、只读属性与目录、FAT32 + MBR、
字体、命令补齐与分页、**分页与内存隔离（M2）**、**PIT 定时器与时间片（M3）**、
**进程表与轮转调度（M4）**、**每进程地址空间与文件调用（M4b）**、
**PE32 加载器与程序侧运行环境（M5）**。

M5 没有走 ELF：这个环境的工具链（MinGW `ld`）只产 PE，硬上 ELF 要为一条用不上的
互操作性付出交叉工具链的代价。改成**直接加载 PE32**——它本来就是我们的链接产物，
只是之前被 `objcopy -O binary` 压扁了。程序侧则补了 `crt0`、`argv`、
`printf`/`string` 用户库和 `SYS_BRK`/`malloc`，现在写普通的 `int main(...)` 就行。

接下来的方向（未排期）：锁与并发（现在只有单核 `cli` 临界区）、`SYS_BRK` 之外的
按需分页与换出、文件的写/seek、以及 VBE 帧缓冲。

