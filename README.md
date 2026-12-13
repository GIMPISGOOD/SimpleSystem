# SYSTEM — 一个 x86-32 玩具内核

从裸机引导到带交互式 shell 的 32 位内核：自带 FAT32/FAT16 文件系统驱动（含 MBR
分区表、FSInfo、255 字符长名）、PS/2 键盘驱动、E820 内存布局查询，以及一套
"用户段 + TSS + `int 0x80`"的 ring 3 执行环境。不用任何操作系统、libc 或运行时。

```
[ ok ] GDT + TSS (ring 3 segments)
[ ok ] IDT
[ ok ] int 0x80 (DPL 3)
[ ok ] 8259A remap
[ ok ] PS/2 keyboard (IRQ1)
[ ok ] ATA disk
[ ok ] FAT32 filesystem
[ ok ] user program area (E820)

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
crash.bin             12300 bytes  [ro]
DOCS                  <DIR>  [ro]
hello.bin             12344 bytes  [ro]
3 entries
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
system> fstest big
big: 131072 bytes across 256 clusters, read back byte for byte
system> run hello.bin
Hello from ring 3!
my cs = 0x001b, cpl = 3
...
program exited with status 0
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
  shell.c           命令行：命令表 + 分发 + 行编辑
  selftest.c        fstest：大文件、255 字符名字、满盘三组文件系统自检
  loader.c          把平铺二进制读进 0x400000，然后切到 ring 3
  syscall.c         int 0x80 分发与实现（exit / write）
  include/          各模块头文件（内核对外契约都在这里）
  arch/
    gdt.c           完整 GDT + TSS：用户段、esp0、无 I/O 位图
    gdt.asm         装载 GDT（含远跳转重载 cs）与 ltr
    usermode.asm     user_enter/user_exit：ring 0 <-> ring 3 与栈/eflags 恢复
    isr.asm          48 个异常/IRQ 桩 + int 0x80 桩，统一栈帧
    idt.c            IDT 安装（含 DPL3 门）、中断分发、异常处理
    pic.c            8259A 重映射与屏蔽控制
  drivers/
    console.c        VGA 文本控制台 + kprintf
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
programs/
  hello.c            ring 3 示例：打印、算数、拒绝非法指针、sys_exit
  crash.c            故意触发 #GP，验证"只杀程序不杀内核"
tools/
  mkdisk.py         把 fsroot/ 打包成 FAT16 / FAT32 镜像（--fat 16|32）
  mkiso.py          调 oscdimg 打包 ISO（ISO 被虚拟机占用时给可读的提示）
  check_layout.py   构建期断言：链接地址、镜像覆盖、栈顶、分区表与 BPB 自洽
  check_ascii.py    检查会被打印的字符串是否为 ASCII
  smoke_test.ps1    QEMU 端到端回归测试（自己探测盘是 FAT16 还是 FAT32）
fsroot/             数据盘内容：DOCS/ 放文档，根目录放示例程序
docs/
  ROADMAP.md        各阶段的实现方案与路线图（阶段 0--3 已实施）
```

---

## 命令

| 命令 | 说明 |
|------|------|
| `help` | 列出所有命令 |
| `ls [路径]` | 列出目录内容，如 `ls`、`ls docs`；只读项标 `[ro]` |
| `cat <文件>` | 打印文件内容，如 `cat docs/notes.txt` |
| `write <文件> [文本...]` | 创建或覆盖文件，如 `write notes.txt hello` |
| `rm <文件>...` | 删除文件，可以一次删多个 |
| `mkdir <目录>` | 新建目录，父目录必须已存在 |
| `rmdir <目录>` | 删除空目录（非空会被拒） |
| `run <文件.bin>` | 在 ring 3 运行一个平铺二进制程序 |
| `mem` | 打印 E820 内存表（64 位地址） |
| `info` | 磁盘型号、容量、FAT 变体、簇大小、空闲簇 |
| `fstest [big\|names\|fill]` | 文件系统自检（见下面的"测试"一节） |
| `clear` | 清屏 |
| `reboot` | 重启机器 |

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

## 用户态与系统调用（M1）

`run hello.bin` 现在真的把程序扔进 ring 3：内核装好带 DPL=3 段的 GDT 和 TSS，
用 `iret` 切特权级，程序的所有输出都必须经过 `int 0x80`。

```
system> run hello.bin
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

1. 平铺二进制，入口符号固定为 `program_entry`，且必须是源文件里第一个定义的
   函数（编译加 `-fno-toplevel-reorder`，构建脚本断言它落在 `0x400000`）；
2. 签名是 `void program_entry(void)`，并且**不能 return**：用户栈上没有返回地址，
   `ret` 只会跳到垃圾地址。结束程序只能调用 `sys_exit()`；
3. 只有 `sys_exit` / `sys_write` 两个调用，没有 libc、没有文件系统、没有堆；
4. `.bss` 同样用 `objcopy` 物化进镜像。

### 用户态出错会怎样

`run crash.bin` 在 ring 3 执行 `cli`（特权指令，IOPL=0 时不允许），CPU 抛 `#GP`：

```
system> run crash.bin
about to execute 'cli' in ring 3...
[user] program terminated: General Protection (#13) at eip=0x00400012
program exited with status -14
system> ls
```

内核只终止这一个程序，shell 继续可用：异常处理看到 `cs` 的 CPL=3，就把栈直接
恢复到 `program_run` 的调用点，退出码是 `-(向量号 + 1)`。

**这个阶段的已知限制**：没有分页，ring 3 仍然能读写内核内存、直接跳到内核代码里
执行。M1 买到的是**特权隔离**（不能关中断、不能碰端口、只能通过系统调用请求服务），
不是内存隔离；程序死循环也仍然会卡住整个机器。前者是 M2（分页）要解决的，后者是
M3（定时器 + 抢占）要解决的。

---

## 运行时布局

```
0x00400   BIOS 数据区
0x04000   boot_info     引导器写给内核的交接信息（见 include/boot_info.h）
0x05000   E820 表       最多 64 条，每条 24 字节
0x07C00   stage1        引导扇区
0x07E00   stage2        最小 GDT + 进入保护模式
0x09000   kernel        内核镜像（.text 起点），含 GDT/TSS、IDT 和用户态入口栈
0x90000   内核栈顶      ESP 初始值，向下生长
0xB8000   VGA 文本缓冲
0x400000  程序镜像      run 加载的平铺二进制，最大 512 KiB
0x7F0000  用户栈        64 KiB，栈顶 0x800000，向下生长
```

为什么内核有两块栈：`0x90000` 是 `_start` 拿到的引导栈，shell 的整条调用链都压在
它下面；TSS 的 `esp0` 指向 `.bss` 里另一块 16 KiB 的栈，用户态被中断或执行
`int 0x80` 时 CPU 从 `esp0` 开始压栈。两块不能是同一处——否则压进去的栈帧会正好
覆盖 shell 里挂起的调用帧，程序退出后回到的就是一个被写烂的现场。

`tools/check_layout.py` 会断言内核镜像末端（含 `.bss`）留在 `0x90000` 之下，保证这两块栈不会
互相踩到。

`0x9000` 这个地址由三处约定共同保证，`check_layout.py` 会逐一断言：

1. `boot/boot.asm` 里 `KERNEL_BASE equ 0x9000`，并把引导器补齐到 `KERNEL_BASE - 0x7C00`；
2. 链接用 `--image-base=0x8000`——PE 的首个节区落在 `base + 0x1000`，所以 `.text` 恰好是 `0x9000`；
   写成 `0x9000` 会让 `.text` 跑到 `0xA000`，所有绝对地址整体偏移 `0x1000`；
3. `kernel/arch/entry.o` 必须排在所有目标文件之前，`_start` 才会落在镜像首字节。

---

## 几个刻意的设计决定

**构建声明只有一个来源**。所有规则都在 `Makefile` 里，`build.ps1` 只负责找到
`mingw32-make` 并把 `-Clean`/`-Run` 转过去——两套构建脚本迟早会分叉（改了一边忘
了另一边）。四条布局断言住在 `tools/check_layout.py`，make 和 PowerShell 调的是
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

**用户程序就是一次嵌套调用**。没有调度器，`user_enter()` 用 `iret` 掉进 ring 3，
`sys_exit` 把 `esp` 恢复到 `user_enter` 的调用点再 `ret`，于是 `program_run()`
看到的就是一个普通函数调用，返回值就是退出码。这条路上有两个必须手工维护的细节：

- **`eflags` 要自己恢复**：`int 0x80` 用的是中断门，CPU 进来时清掉 IF，平时靠
  `iret` 恢复，但 `user_exit` 直接 `ret` 回去、不经过 `iret`。一开始没恢复，
  结果第一个程序退出后内核就在关中断状态下跑，键盘彻底不响应（屏幕上什么都正常，
  只有输入没了）。
- **被调用者保存寄存器要备份**：`ebx/esi/edi/ebp` 在 C 调用约定里由被调用者保存，
  而用户程序可以随便踩它们。

**用户态异常只杀程序**。异常处理先看 `cs` 的低两位：CPL=3 就打印一行诊断、把栈
恢复到调用点、退出码设为 `-(向量号 + 1)`；CPL=0 才打印完整现场并停机。这样一个
有 bug 的程序不会顺手带走整个系统。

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

---

## 范围（有意不做的部分）

| 不做 | 原因 |
|------|------|
| 改名 / 截断 / 复制 | 只做了"建文件、覆盖、删除、建目录、删目录"这几件事 |
| 崩溃一致性 | 写到一半掉电可能留下孤儿簇，没有日志或双写 |
| FAT12 / exFAT / 多卷 | 变体只有 FAT16 与 FAT32 两种；`g_fat` 是单卷的 |
| 分页 / 内存隔离 | M2 的事：现在 ring 3 仍能直接读写内核内存 |
| 多任务 / 抢占 | M3 的事：没有定时器，程序死循环会卡住整个系统 |
| 程序读写文件 | 只有 `exit` 和 `write` 两个系统调用，文件相关调用留给 M4 |
| 定时器 IRQ | 除 IRQ1 外全部屏蔽，shell 不需要 tick |
| 64 位 | 按要求保持 32 位 |

---

## 测试

`tools\smoke_test.ps1` 无头启动 QEMU，通过 monitor 的 `sendkey` 真实敲入命令，
然后直接读 `0xB8000` 显存校验屏幕文字（不依赖截图）。共 43 项：文件系统读写、
只读属性、目录增删、长文件名、ring 3 与系统调用、大文件、255 字符名、满盘。

脚本会**先自己解析镜像的分区表与 BPB**，判断这是 FAT32 还是 FAT16 盘，再据此
决定"自检行该报 FAT32 还是 FAT16"，所以同一份用例可以跑两套盘：

```powershell
.\tools\smoke_test.ps1                      # FAT32 + MBR，43 项
.\tools\smoke_test.ps1 -Disk build\disk16.img  # FAT16 superfloppy，43 项
```

```
测试盘: disk.img  FAT32, 126976 个簇 × 512 字节, 卷起点 LBA 2048
[ 1/43] PASS  boot           包含 'FAT32 filesystem'
[ 2/43] PASS  help           包含 'list all commands'
...
[10/43] PASS  ls_ro          包含 '[ro]'
[11/43] PASS  rm_ro          包含 'read-only file'
[12/43] PASS  write_ro       包含 'read-only file'
[13/43] PASS  rmdir_file     包含 'not a directory'
[14/43] PASS  mkdir          包含 'created directory work'
...
[26/43] PASS  run            包含 'Hello from ring 3!'
[27/43] PASS  run_ring3      包含 'cs = 0x001b'
...
[38/43] PASS  fstest_big     包含 'read back byte for byte'
[39/43] PASS  fstest_names   包含 '255 chars created'
[40/43] PASS  fstest_256     包含 '256 chars rejected'
[42/43] PASS  fstest_fill    包含 'free clusters back to'
[43/43] PASS  after_fill     包含 'DOCS'
```

`run_ring3` 校验程序自己读出的 `cs`，`alive` 在崩溃之后接着执行 `ls`——这两条
一起证明了"确实进了用户态"和"用户态崩溃没有带走内核"。

### 三组自检：`fstest`

有三件事用 shell 的 `write` 表达不了（它一次只写 511 字节的文本），但它们正是
FAT32 阶段最需要证明的路径，所以做成了内核里的诊断命令：

| 子命令 | 检查什么 | 通过时打印 |
|--------|----------|------------|
| `fstest big` | 一次写 128 KiB 再逐字节读回（512 字节簇下跨 256 个簇），校验链分配、按链写、按链读、`stat` 的大小、删除 | `big: 131072 bytes across 256 clusters, read back byte for byte` |
| `fstest names` | 255 字符名能建/stat/列出/删；256 字符必须报 `invalid name` | `names: 255 chars created, stat, listed and deleted; 256 chars rejected` |
| `fstest fill` | 把盘写到满（必须返回"空间不足"），再把文件与目录全部删掉，**空闲簇数必须回到原值** | `fill: 495 files of 128 KiB, full, then free clusters back to 126915` |

`fill` 是所有失败的照妖镜：簇链释放漏了一个、FSInfo 计数错了一位、目录扩簇没收
回来，最后的空闲簇数就对不上。它要写满 64 MiB（约 495 个文件），在 QEMU 里十几秒，
`fstest` 不带参数时不会跑它（只跑 big + names）。

写测试会改动数据盘，所以每次都先把镜像复制一份再跑，保证测试可重复、仓库里的
镜像不被污染。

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

---

## 路线图

M1 已经完成（ring 3 + `int 0x80`），阶段 0–3（构建增量化、文件系统结构重构、
文件系统能力、FAT32 + MBR）也都已完成。后续阶段——字体、命令补齐，以及分页（M2）、
定时器与抢占（M3）、进程（M4）、ELF32 与 libc（M5）——写在
[docs/ROADMAP.md](docs/ROADMAP.md)：每个阶段都带设计、改动文件、验收标准和风险。

