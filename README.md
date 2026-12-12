# SYSTEM — 一个 x86-32 玩具内核

从裸机引导到带交互式 shell 的 32 位内核：自带 FAT16 文件系统驱动、PS/2 键盘驱动，
以及一套 E820 内存布局查询。不用任何操作系统、libc 或运行时。

```
[ ok ] IDT
[ ok ] 8259A remap
[ ok ] PS/2 keyboard (IRQ1)
[ ok ] ATA disk
[ ok ] FAT16 filesystem

Type 'help' for a list of commands.

system> ls
DOCS          <DIR>
HELLO.TXT     450 bytes
README.TXT    600 bytes
3 entries
```

---

## 构建与运行

依赖：`nasm`、`gcc`（MinGW，需支持 `-m32`）、`ld`、`objcopy`、`objdump`、
`oscdimg`（Windows ADK）、`python` 3.8+、QEMU（可选，用于运行）。

```powershell
.\build.ps1              # 构建 ISO + 数据盘
.\build.ps1 -Run         # 构建并启动 QEMU
.\build.ps1 -Clean       # 先清空 build/ 再构建
.\tools\smoke_test.ps1   # 端到端回归测试（需要 QEMU）
```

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
boot/
  boot.asm          两阶段引导器：E820 收集、boot_info、A20、GDT、进保护模式
  entry.asm         C 入口桩，_start 固定在镜像首字节 0x9000
kernel/
  main.c            初始化顺序与启动自检
  shell.c           命令行：命令表 + 分发 + 行编辑
  include/          各模块头文件（内核对外契约都在这里）
  arch/
    isr.asm         48 个中断/异常入口桩，统一栈帧
    idt.c           IDT 安装与中断分发、异常恐慌
    pic.c           8259A 重映射与屏蔽控制
  drivers/
    console.c       VGA 文本控制台 + kprintf
    keyboard.c      PS/2 键盘 IRQ1，扫描码集 1 → ASCII
    ata.c           ATA PIO，28 位 LBA
  fs/
    fat16.c         FAT16 只读：BPB、目录遍历、簇链、路径解析
  lib/
    string.c        memset/memcpy/strlen 等最小实现
tools/
  mkdisk.py         把 fsroot/ 打包成 FAT16 镜像
  check_ascii.py    检查会被打印的字符串是否为 ASCII
  smoke_test.ps1    QEMU 端到端回归测试
fsroot/             数据盘里的文件（改这里，重新构建即可）
```

---

## 命令

| 命令 | 说明 |
|------|------|
| `help` | 列出所有命令 |
| `ls [路径]` | 列出目录内容，如 `ls`、`ls docs` |
| `cat <文件>` | 打印文件内容，如 `cat docs/notes.txt` |
| `write <文件> [文本...]` | 创建或覆盖文件，如 `write notes.txt hello` |
| `rm <文件>...` | 删除文件，可以一次删多个 |
| `run <文件.bin>` | 加载并执行一个平铺二进制程序 |
| `mem` | 打印 E820 内存表（64 位地址） |
| `info` | 磁盘型号、容量、FAT16 参数 |
| `clear` | 清屏 |
| `reboot` | 重启机器 |

路径查找忽略大小写，`cat README.TXT` 与 `cat readme.txt` 等价。
长文件名带空格时用双引号包起来：

```
system> cat "a long file name.txt"
system> write "my report.txt" hello
```

---

---

## 程序加载（M0）

`run hello.bin` 会把文件读进 0x400000 然后调用它——这是内核第一次执行
"不属于自己"的代码。

```
system> run hello.bin
Hello from a loaded program!
I am a flat binary read from the FAT16 disk,
loaded at 0x400000 and called by the kernel.

sum of squares 1..10 = 385
checksum("hello") = 99162322
done, returning to the kernel
program exited with status 0
```

程序与内核之间的契约只有 `kernel/include/program.h` 里的一个结构体：

```c
typedef struct {
    uint32_t magic;                    /* PROGRAM_API_MAGIC */
    void (*write)(const char *text);   /* 输出到控制台 */
} program_api_t;

int program_entry(const program_api_t *api);   /* 入口，return 即退出 */
```

约束（构建脚本会断言，不满足直接报错）：

1. 平铺二进制，入口必须落在镜像偏移 0，即 0x400000；
2. 入口符号固定为 `program_entry`，且是源文件里第一个定义的函数
   （编译加 `-fno-toplevel-reorder` 固定顺序）；
3. `.bss` 同样用 `objcopy` 物化进镜像。

**这个阶段的已知限制**：程序跑在 ring 0、和内核共享地址空间。它写坏内存或者
死循环，内核会一起挂掉。这不是疏忽，是 M0 的定位——先验证"能加载、能执行"，
隔离和系统调用留给 M1。

---

## 运行时布局

```
0x00400   BIOS 数据区
0x04000   boot_info     引导器写给内核的交接信息（见 include/boot_info.h）
0x05000   E820 表       最多 64 条，每条 24 字节
0x07C00   stage1        引导扇区
0x07E00   stage2        GDT + 进入保护模式
0x09000   kernel        内核镜像（.text 起点，16 字节对齐）
0x90000   栈顶          ESP 初始值，向下生长
0xB8000   VGA 文本缓冲
```

`0x9000` 这个地址由三处约定共同保证，`build.ps1` 会逐一断言：

1. `boot/boot.asm` 里 `KERNEL_BASE equ 0x9000`，并把引导器补齐到 `KERNEL_BASE - 0x7C00`；
2. 链接用 `--image-base=0x8000`——PE 的首个节区落在 `base + 0x1000`，所以 `.text` 恰好是 `0x9000`；
   写成 `0x9000` 会让 `.text` 跑到 `0xA000`，所有绝对地址整体偏移 `0x1000`；
3. `kernel/arch/entry.o` 必须排在所有目标文件之前，`_start` 才会落在镜像首字节。

---

## 几个刻意的设计决定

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

**写盘先改 FAT、再写目录项**。创建一个文件的顺序是：分配簇并串链 → 写数据扇区 →
写 LFN 条目 → 最后写短名条目。短名条目是提交点，前面任何一步失败都不会留下
"有目录项但数据没写"的文件。每个 FAT 扇区都是"读-改-写"，并且同步所有 FAT 副本。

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
| 多任务 / 用户态 / 分页 | 当前阶段不需要，加了会把重点淹没 |
| 定时器 IRQ | 除 IRQ1 外全部屏蔽，shell 不需要 tick |
| 64 位 | 按要求保持 32 位 |

---

## 测试

`tools\smoke_test.ps1` 无头启动 QEMU，通过 monitor 的 `sendkey` 真实敲入命令，
然后直接读 `0xB8000` 显存校验屏幕文字（不依赖截图）：

```
[ 1/17] PASS  boot          包含 'FAT16 filesystem'
[ 2/17] PASS  help          包含 'list all commands'
...
[ 8/17] PASS  lfn           包含 'a long file name.txt'
[ 9/17] PASS  cat_lfn       包含 'bye for now'
[10/17] PASS  write         包含 'wrote'
[11/17] PASS  cat_new       包含 'hello smoke'
[12/17] PASS  write_sub     包含 'wrote'
[13/17] PASS  cat_sub       包含 'in a subdir'
[14/17] PASS  rm            包含 'removed'
[15/17] PASS  rm_gone       包含 'no such file'
...
```

写测试会改动数据盘，所以每次都先把 `build/disk.img` 复制一份再跑，保证测试可重复、
仓库里的镜像不被污染。

生成的 `disk.img` 也可以用 7-Zip 独立校验，确认 FAT16 结构本身合法：

```
7z l build\disk.img
Type = FAT           File System = FAT16
Label = SYSTEM       Cluster Size = 2048
```
