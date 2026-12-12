# SYSTEM — 一个 x86-32 玩具内核

从裸机引导到带交互式 shell 的 32 位内核：自带 FAT16 文件系统驱动、PS/2 键盘驱动、
E820 内存布局查询，以及一套"用户段 + TSS + `int 0x80`"的 ring 3 执行环境。
不用任何操作系统、libc 或运行时。

```
[ ok ] GDT + TSS (ring 3 segments)
[ ok ] IDT
[ ok ] int 0x80 (DPL 3)
[ ok ] 8259A remap
[ ok ] PS/2 keyboard (IRQ1)
[ ok ] ATA disk
[ ok ] FAT16 filesystem
[ ok ] user program area (E820)

Type 'help' for a list of commands.

system> ls
DOCS                  <DIR>  [ro]
crash.bin             12300 bytes  [ro]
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
system> run hello.bin
Hello from ring 3!
my cs = 0x001b, cpl = 3
...
program exited with status 0
```

---

## 构建与运行

依赖：`mingw32-make`、`nasm`、`gcc`（MinGW，需支持 `-m32`）、`ld`、`objcopy`、
`objdump`、`oscdimg`（Windows ADK）、`python` 3.8+、QEMU（可选，用于运行）。

构建规则在 `Makefile` 里（增量编译 + `-MMD` 头文件依赖 + 并行），`build.ps1`
只是它的薄包装：

```powershell
mingw32-make -j8         # 增量构建（也可以直接用 build.ps1）
mingw32-make clean       # 清空 build/
mingw32-make run         # 构建并启动 QEMU

.\build.ps1              # 等价于 mingw32-make -j<N> all
.\build.ps1 -Run         # 构建并启动 QEMU
.\build.ps1 -Clean       # 先清空 build/ 再构建
.\tools\smoke_test.ps1   # 端到端回归测试（需要 QEMU）
```

改一个 `.c` 只重编那一个编译单元；改一个 `.h` 会重编所有包含它的单元——
后者靠 `gcc -MMD -MP` 生成的 `.d` 文件，不是靠时间戳猜的。全量构建约 1.4 秒。

产物全部在 `build/` 下：`system.iso`（可引导光盘）、`disk.img`（FAT16 数据盘）。
手工启动：

```powershell
qemu-system-i386 -cdrom build\system.iso `
                 -drive file=build\disk.img,format=raw,if=ide,index=0 `
                 -boot order=d -m 128
```

`-boot order=d` 是必需的：数据盘上也有合法的 0x55AA 引导签名，不指定顺序
时 BIOS 可能先去尝试引导硬盘。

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
[ ok ] FAT16 filesystem
```

如果只有 `[ ok ] ATA disk` 而 `[fail] FAT16 filesystem`，说明虚拟机里接的是空白虚拟盘
而不是 `disk.vmdk`——内核能 IDENTIFY 到设备，但读不到合法的 FAT16 BPB。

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
    fs_internal.h   FAT 层内部契约：卷几何、目录项结构、跨文件函数
    mount.c         BPB 解析、几何校验、变体判定（FAT16/32 的入口）
    table.c         FAT 表读写、簇分配与释放、链遍历
    dir.c           目录遍历、槽位读写、查找、扩簇、删除
    name.c          8.3 短名派生、LFN 编解码与校验和
    api.c           路径解析 + 对外接口（list/stat/read/write/delete）
  lib/
    string.c         memset/memcpy/strlen 等最小实现
programs/
  hello.c            ring 3 示例：打印、算数、拒绝非法指针、sys_exit
  crash.c            故意触发 #GP，验证"只杀程序不杀内核"
tools/
  mkdisk.py         把 fsroot/ 打包成 FAT16 镜像
  mkiso.py          调 oscdimg 打包 ISO（ISO 被虚拟机占用时给可读的提示）
  check_layout.py   构建期布局断言（链接地址、镜像覆盖、栈顶、入口位置）
  check_ascii.py    检查会被打印的字符串是否为 ASCII
  smoke_test.ps1    QEMU 端到端回归测试
fsroot/             数据盘内容：DOCS/ 放文档，根目录放示例程序
docs/
  ROADMAP.md        M1.5--M5 的实现方案与路线图（计划，未实施）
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
| `info` | 磁盘型号、容量、FAT16 参数 |
| `clear` | 清屏 |
| `reboot` | 重启机器 |

随盘文件（文档和示例程序）都带 FAT 只读位：`rm` 和 `write` 会回答
`read-only file`。它们是 `mkdisk.py` 从 `fsroot/` 生成的，要改就改仓库再重新构建。

路径查找忽略大小写，`cat DOCS/README.TXT` 与 `cat docs/readme.txt` 等价。
长文件名带空格时用双引号包起来：

```
system> cat "docs/a long file name.txt"
system> write "my report.txt" hello
```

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

`build.ps1` 会断言内核镜像末端（含 `.bss`）留在 `0x90000` 之下，保证这两块栈不会
互相踩到。

`0x9000` 这个地址由三处约定共同保证，`build.ps1` 会逐一断言：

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
`build.ps1` 会断言 `kernel.bin` 覆盖到了最高节区末端，防止这条约定被破坏。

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

**防误删靠属性，不靠目录**。随盘文档和示例程序都带 FAT 只读位（0x01），`rm` 和
`write` 直接拒绝。把文档放进 `DOCS/` 只是让根目录干净，真正挡住手滑的是属性——
而且它是标准 FAT 语义，Windows 资源管理器显示成"只读"，7-Zip 也认得。
代价是系统内部解不开这个保护（没有 `chmod`），要改就改 `fsroot/` 重新构建，这对
"随盘文档"正好是想要的行为。

**文件系统按职责分文件，不按行数**。`fs_internal.h` 是唯一的内部分契约，六个文件
各管一件事：卷几何（`mount.c`）、FAT 表（`table.c`）、目录结构与槽位（`dir.c`）、
名字编码（`name.c`）、路径解析与对外接口（`api.c`）。这样加 FAT32 时只动前两个，
把名字上限从 63 提到 255 时只动 `name.c`——而不是在一千多行里找位置。

**长名是派生的，不是权威的**。名字超过 8.3、含小写或空格时才生成 LFN 目录项，
短名由 `make_short_name()` 按 Windows 的 `NAME~1.TXT` 规则派生并查重。
读取时用 LFN 里的校验和比对短名，校验不过就退回短名——这样即使遇到别的系统
写的、LFN 损坏的镜像，也仍然能按短名访问文件。

---

## 范围（有意不做的部分）

| 不做 | 原因 |
|------|------|
| 建目录 / 改名 / 截断 | 只做了"建文件、覆盖、删除"三件事 |
| 崩溃一致性 | 写到一半掉电可能留下孤儿簇，没有日志或双写 |
| 超过 63 字符的长名 | 内核按 63 字符截断显示 |
| 分页 / 内存隔离 | M2 的事：现在 ring 3 仍能直接读写内核内存 |
| 多任务 / 抢占 | M3 的事：没有定时器，程序死循环会卡住整个系统 |
| 程序读写文件 | 只有 `exit` 和 `write` 两个系统调用，文件相关调用留给 M4 |
| 定时器 IRQ | 除 IRQ1 外全部屏蔽，shell 不需要 tick |
| 64 位 | 按要求保持 32 位 |

---

## 测试

`tools\smoke_test.ps1` 无头启动 QEMU，通过 monitor 的 `sendkey` 真实敲入命令，
然后直接读 `0xB8000` 显存校验屏幕文字（不依赖截图）。共 35 项：文件系统读写、
只读属性、目录增删、长文件名、ring 3 与系统调用。

```
[ 1/35] PASS  boot          包含 'FAT16 filesystem'
[ 2/35] PASS  help          包含 'list all commands'
...
[10/35] PASS  ls_ro         包含 '[ro]'
[11/35] PASS  rm_ro         包含 'read-only file'
[12/35] PASS  write_ro      包含 'read-only file'
[13/35] PASS  rmdir_file    包含 'not a directory'
[14/35] PASS  mkdir         包含 'created directory work'
[15/35] PASS  mkdir_dup     包含 'already exists'
[16/35] PASS  write_dir     包含 'wrote 3 bytes to work/a.txt'
[17/35] PASS  rmdir_full    包含 'directory not empty'
[18/35] PASS  rm_in_dir     包含 'removed work/a.txt'
[19/35] PASS  rmdir         包含 'removed directory work'
...
[26/35] PASS  run           包含 'Hello from ring 3!'
[27/35] PASS  run_ring3     包含 'cs = 0x001b'
...
```

`run_ring3` 校验程序自己读出的 `cs`，`alive` 在崩溃之后接着执行 `ls`——这两条
一起证明了"确实进了用户态"和"用户态崩溃没有带走内核"。

写测试会改动数据盘，所以每次都先把 `build/disk.img` 复制一份再跑，保证测试可重复、
仓库里的镜像不被污染。

生成的 `disk.img` 也可以用 7-Zip 独立校验，确认 FAT16 结构本身合法：

```
7z l build\disk.img
Type = FAT           File System = FAT16
Label = SYSTEM       Cluster Size = 2048
```

---

## 路线图

M1 已经完成（ring 3 + `int 0x80`）。后续 M1.5--M5 的完整方案——包括 FAT32 与分区表、
文件名上限、只读属性与 `mkdir`、字体、命令补齐，以及分页（M2）、定时器与抢占（M3）、
进程（M4）、ELF32 与 libc（M5）——写在 [docs/ROADMAP.md](docs/ROADMAP.md)：
每个阶段都带设计、改动文件、验收标准和风险。

