# 下一大版本规划：V2（阶段 26–43）

> 状态：**阶段 26–27 已完成（2026-12-18）**；阶段 28 起仍在规划中，尚未开始实施。
> 决定记录日期：2026-12-17。
> 本文件是阶段 26 起步的依据；实施时每个阶段仍按惯例在对应路线图文件补
> “实现结果”和踩过的坑，不把计划当成已经完成的事实。

## 决策摘要

用户已经对下面这些方向拍板；后续阶段设计不再重复询问：

| 主题 | 决定 | 对规划的影响 |
|------|------|--------------|
| 平台与格式 | **固定 x86-32 / PE32**，不迁 ELF | 动态加载也只做 PE32：补重定位、导入表和用户态动态链接器，不引入 ELF 加载路径 |
| V2 范围 | **全部一起做**：核心用户环境 + PCI/网络 + 动态共享库 | 核心之外再加 PCI/网络和 PE32 动态加载；阶段数比最初的核心 11 阶段多 |
| 国际化 | **locale/宽字符/UTF-8/时区全部延后** | 与“全部一起做”冲突时以这条具体决定为准：V2 仍是 ASCII 控制台、UTC 时间；TZ 数据和宽字符以后单独做 |
| PCI | **完整 PCI 核心子系统**：配置空间枚举、BAR/IO/MMIO 资源分配、IRQ 路由、驱动注册 | VBE 迁入 PCI 层并服务新网卡；不含热插拔、PCIe 高级特性、MSI（这些未选） |
| 网卡 | **e1000（QEMU 常用型号）** | 测试脚本显式指定 `model=e1000`；先跑通一块卡，驱动接口留给以后型号 |
| 网络 | **IPv4 TCP/UDP + socket + DNS** | loopback、ARP、IPv4、ICMP、UDP、TCP、socket、select/poll、DNS 解析器，至少一个网络应用 |
| 动态加载 | **PE32 动态加载：共享 userlib + dlopen** | 必须补 PE32 重定位/导入、用户态动态链接器、file-backed mmap |
| errno 与兼容 | **标准正 errno + `userlib.h` 兼容层** | 内核仍返回负数错误码；标准 libc 包装层按 POSIX 设置正 errno 并返回 -1；保留旧头别名和 `gets` 等旧接口，逐步迁移调用者与测试 |
| 内存接口 | 核心先做**匿名 mmap + 扩展用户地址空间**（原选项的“堆上限修复”） | 匿名 mmap/COW 进核心；不能只把 3.4 MiB 固定堆窗口的上限改大；file-backed mmap 和页缓存随动态加载阶段补齐，不能省 |
| 线程 | **内核 clone/TLS/futex + pthread 子集** | 内核线程原语先行；pthread 子集和线程安全 libc 在后一个阶段 |
| 终端与作业控制 | **Ctrl+C/Ctrl+Z + jobs/fg/bg + termios** | 需要进程组/会话、控制终端语义和行规程；文本/VBE 两种后端共用 |
| 文件权限 | **方案 A：FAT32 旁路权限元数据** | 用隐藏元数据文件保存 mode/uid/gid/属性位，键用父目录簇号 + 8.3 短名；FAT 只读位与旁路权限统一检查，`stat/chmod/chown` 持久化；`fsck` 校验；不引入新文件系统或 VFS 多后端 |
| 终端体验 | **V2 内补齐基础 ANSI/颜色和常用交互** | 输出的 ANSI 16 色、清行清屏、`isatty`/窗口尺寸放阶段 30；tty 行编辑、Ctrl 快捷键、历史/补全、内部剪贴板与键盘选择粘贴放阶段 34；不承诺 256 色/truecolor、UTF-8、宿主剪贴板 |
| 命令命名 | **旧命令不改名；新命令优先经典短名** | 只改用户可见名称，Unix 语义/路径/参数/ABI/libc 不变；不引入 DOS 盘符、反斜杠路径、`/` 开关或批处理；别名默认不加 |

明确不在 V2 内：ELF、i18n/timezone（locale/宽字符/UTF-8/TZ/中文控制台字体）、
256 色/truecolor、宿主剪贴板（需要 QEMU guest agent/SPICE/VMware Tools 等
客户机通道）、PCI 热插拔/PCIe/MSI、以及未列在决定里的高级硬件特性。完整
VT100/备用屏、PS/2 鼠标与全屏程序的终端增强可作为阶段 34 之后的可选小阶段，
不阻塞 V2 主线。阶段实施时如果发现必须引入其中一项，先回到用户确认，不要
偷偷扩展范围。

## 当前基线（写计划时的事实）

- 阶段 0–25 已完成；当前构建零警告，主机单测 186 checks；最近的功能回归全过。
- 内核是 freestanding x86-32，无内核堆，内核栈每线程/进程 4 KiB，用户栈 64 KiB，
  程序镜像上限 512 KiB；内核静态数据离 guard 只剩约 12 KiB（以
  `build/layout.json` 的 `kernel_headroom` 为准）。
- 当前硬限制：`PROC_MAX=16`、每进程 fd 只有 4 个、`PROC_MAX_ARGS=8`、内核栈
  4 KiB；用户地址空间只有 `0x00400000`–`0x00800000` 这 4 MiB 窗口（页目录 1 号
  项一张用户页表），堆是窗口内的 `0x00480000`–`0x007E0000`（约 3.4 MiB，且
  `userlib/malloc.c` 的 `HEAP_LIMIT` 还错误地停在 512 KiB）。这是当前限制，
  **不是 V2 的目标上限**；物理页框池覆盖 E820 可用内存、上限 256 MiB（回归用
  QEMU `-m 128`，约 127 MiB 可用）。无 fork/exec/线程/异步信号/网络/socket。
- 文件流只有 4 个静态 `FILE` 槽；无公开 fd 层、目录操作 API、stat/chmod/chdir；
  `SYS_READ_IN` 目前同时承担键盘读取、回显和退格（`length==1` 回显，批量读不回显），
  还没有 tty/termios/作业控制概念。
- 用户侧 errno 是负数内核码别名；`time_t` 是 32 位；没有动态链接，userlib 整份
  静态链接进每个 PE；没有 libgcc，64 位整数除法等需要补运行时辅助函数。
- 字符网格镜像是普通 `.bss` 符号 `g_display_mirror`；测试从
  `build/layout.json` 取地址，不能写死地址。内核静态 `.bss` 增长受 guard 和
  `check_layout.py` 断言约束。

## FAT32 与 Unix 权限边界

- FAT32 目录项只有属性位：只读 `0x01`、隐藏 `0x02`、系统 `0x04`、卷标 `0x08`、
  目录 `0x10`、归档 `0x20`。它没有 owner/group/other 的 rwx 位，不能持久保存
  Unix `chmod` 模式（只能切换只读位），也没有 setuid/setgid/sticky、ACL、
  标准符号链接、硬链接/`nlink`、inode 语义、纳秒/UTC 时间或大小写敏感名字。
- 当前内核真正识别并执行的只有 `FS_ATTR_READONLY (0x01)`：写只读文件返回
  `FS_ERR_ACCESS`，在只读父目录里创建/删除/改名返回 `FS_ERR_READONLY_DIR`，
  `ls` 标 `[ro]`；`FS_ATTR_DIR` 和 `FS_ATTR_VOLUME` 用于目录和卷标。
  `fs_entry_t` 只有 name/size/attr，没有 Unix mode/uid/gid。
- 用户已选择 **方案 A：在 FAT32 上旁路保存 Unix 权限**，不引入新的文件系统，
  也不做 VFS 多后端。在卷根目录放一个隐藏元数据文件（建议使用 8.3 短名并打
  隐藏/系统属性，目录扫描跳过），按“父目录簇号 + 8.3 短名”（必要时加路径键）
  记录 mode/uid/gid/属性标志。每条记录约 32–64 字节；当前约 20 个目录项只占
  1–2 KiB（至少占 1 个簇），1000 个文件约 32–64 KiB。具体文件名、记录格式和
  字段布局在阶段 28 定稿并写入设计文档。
- 一致性风险：FAT 没有事务，创建/删除/改名/覆盖写要同时更新目录项和元数据；
  必须规定提交顺序（先写数据/目录项还是先写元数据）、失败恢复和孤儿清理，并
  扩展 `fsck` 检查元数据重复/缺失/孤儿/簇号复用。元数据模块自身的读写不能
  递归走普通路径操作和目录扫描。外部工具（Windows/7-Zip）不识别旁路文件，
  在外部修改/删除/改名文件后元数据可能失效或变孤儿，需要 fsck 清理；换盘或
  复制文件时权限不会自动跟随，这一点要写入用户文档。
- 权限语义：`stat/fstat` 从元数据读 mode/uid/gid；`chmod/chown/umask` 以及
  打开/读写/执行的权限检查接入 VFS；FAT 只读位与 mode 的只读语义统一，只读
  文件/只读目录仍返回 `FS_ERR_ACCESS`/`FS_ERR_READONLY_DIR`。进程凭证和特权
  模型（单用户/粗粒度管理员或 uid/gid）在阶段 28 设计，至少保证数据可持久化、
  校验可测试；不承诺 ACL、硬链接、符号链接、inode/nlink 或完整 setuid 语义。
  如果以后要完整的 Unix 权限文件系统（方案 B），那属于新的文件系统/VFS 项目，
  不在 V2 内。

## 终端体验与 ANSI 约定

- 现状：字符单元是 u16（低字节字符、高字节 fg/bg 16 色），`console_set_color()`
  和文本/framebuffer 后端已有 16 色属性，shadow/history 也保存属性；但
  `console_putc()` 只处理 `\n/\r/\b/\t`，没有 ESC/CSI/ANSI 解析，用户程序
  输出转义序列会原样显示。shell 行编辑只有退格和上下历史（8 条、仅内存），
  左右/Home/End/Delete 未用于编辑，没有 Tab 补全；没有剪贴板、鼠标、tty
  line discipline、Ctrl+D/Ctrl+C/Ctrl+Z；`stdout` 行缓冲且没有 `isatty`/
  窗口尺寸语义。
- 阶段 30（输出侧，早做）：在 console/tty 输出路径加 ANSI 子集——16 色 SGR
  （30–37/40–47/90–97/100–107、0、1/22、39/49、7/27）、清行 `ESC[K`、清屏
  `ESC[2J`、基础光标显示/隐藏；`\r` 覆盖写配 `ESC[K` 支持进度条；`\a` 响铃。
  解析状态要跨多次 `console_putc()` 保持，和 `console_set_color()` 共享/同步
  属性状态并在提示符/清屏时 reset；属性随字符进入 shadow/history，状态条和
  回看不被用户程序颜色污染。补 `isatty`、`TIOCGWINSZ`（80x25 或后端尺寸）、
  `TERM/NO_COLOR` 和 stdout 的缓冲/tty 策略。此阶段只做 16 色和常用控制，
  不做 256 色/truecolor、UTF-8 或完整 VT100。
- 阶段 34（输入侧与终端体验）：keyboard/tty 跟踪 Ctrl/Shift 等修饰键，方向键
  等改用终端 ANSI 序列；tty 行规程实现 canonical/raw、回显、退格、EOF、行
  编辑与 termios 子集；Ctrl+C/Ctrl+Z 与作业控制一起；补 Ctrl+D/L/R/A/E/U/K/W、
  shell 行编辑（左右/Home/End/Delete/历史搜索）、Tab 补全、更长的持久历史；
  内部剪贴板 + 回看区键盘选择 + 通过 tty 输入队列粘贴（先纯文本）。阶段 34
  开始前先定 Home/End 在“行编辑”和“回看”之间的键位分配，以及 raw 模式下的
  粘贴语义。
- 可选增强（阶段 34 之后，不阻塞 V2 主线）：备用屏幕、完整光标寻址/保存恢复
  等 VT100 子集、PS/2 鼠标驱动/滚轮/鼠标选择、全屏程序支持。宿主剪贴板需要
  QEMU guest agent/SPICE/VMware Tools 等客户机通道，不在 V2 承诺范围内。
- 测试：颜色/属性读取 `g_display_mirror` 的 cell 高字节，同时在文本后端按真实
  VGA 内存（`pmemsave 0xb8000 4000`）核对；默认输出保持纯文本，不能因 ANSI
  解析改变旧用例按字符读到的内容；改 `display.c`/`console.c` 时文本和 VBE
  两种后端都要跑。

## 命令命名约定（经典短名）

- 既有命令不改名：`ls`、`cat`、`cp`、`rm`、`mv`、`mkdir`、`rmdir`、`pwd`、
  `more`、`grep`、`sort` 等保持原名；不做大规模重命名，也不默认增加重复别名
  （避免 help 和文档出现两套名称）。只有像 `clear` 改成 `cls` 这种刚加入、
  影响面很小的命令，才允许直接改名。未来作业控制的 `jobs/fg/bg` 本来就沿用
  Unix 名称，不需要为“经典命名”而改掉。
- 未来新增的用户可见命令，在不影响语义清晰度的前提下优先取经典短名：
  `cls`（已采用）、`edit`、`attrib`/`perm`（配合旁路权限）、`set`、
  `ipconfig`、`ping`、`netstat`、`nslookup`、`ver`、`vol` 等。容易与 Unix
  语义冲突的名字不要强用（例如文件查找不要用 `find` 去指代 DOS 的文本搜索）。
- 只改名称，不改模型：路径仍用 `/`，参数/管道/重定向、系统调用、libc、ABI、
  FAT32 和 PE32 都保持 Unix 风格；不引入 DOS 盘符、反斜杠路径、`/w` 这类
  `/` 开关（会与绝对路径冲突）、批处理或 DOS 内存模型。

## 阶段总览（18 个阶段）

按“先地基、再用户环境、再并发、再设备/网络、最后动态加载”排列。阶段号是
顺序编号，一个阶段可以拆成多个可独立构建/验证的小步；不要求每个小步单独提交。

| 阶段 | 主题 | 关键产出 | 主要依赖 |
|------|------|----------|----------|
| 26 | ABI 与运行库基座 | 标准头、正 errno 兼容层、setjmp/longjmp、编译器辅助函数 | 现有阶段 25 |
| 27 | VMA、匿名 mmap、COW 与用户地址空间 | VMA、COW 页、匿名映射、`mprotect`/`munmap`、多用户页表、取消 3.4 MiB 固定堆窗口 | 26 |
| 28 | 文件对象、fd、目录与旁路权限 | 引用计数文件对象、可扩展 fd、dup/fcntl、stat/chdir、目录 API、等待队列、旁路权限元数据、chmod/chown、fsck 校验 | 27 |
| 29 | fork/exec/wait 与环境变量 | `fork`、`execve`、`waitpid`、退出状态、`envp` | 27、28 |
| 30 | stdio、终端输出与文件/目录 libc 重写 | 标准 FILE/stdio、fd 层、目录 API、错误处理统一、ANSI 16 色/基础控制、isatty/窗口尺寸 | 28、26 |
| 31 | printf/scanf/strtod 与数学补全 | 浮点格式化、解析族、缺失数学函数与分类/fenv | 26（可与 30/32 并行） |
| 32 | 64 位时间、时钟、睡眠与定时器 | `time_t` 64 位、`clock_gettime`、`nanosleep`、超时机制 | 26、28 |
| 33 | 异步信号 | 信号状态、内核投递、`sigaction`/`sigprocmask`/`kill`、EINTR | 29、32 |
| 34 | 作业控制、终端体验与 termios | tty 行规程、进程组/会话、Ctrl+C/Ctrl+Z、jobs/fg/bg、行编辑/历史/Tab 补全、内部剪贴板和键盘选择粘贴 | 28、29、33 |
| 35 | 内核线程、clone、TLS、futex | 共享地址空间的线程、TLS、futex/等待队列、线程退出/回收 | 27、28 |
| 36 | pthread 子集与线程安全 libc | pthread 同步原语、线程局部 errno、stdio/malloc 加锁 | 35、30 |
| 37 | PCI 核心子系统 | 配置空间枚举、BAR 资源、IRQ 路由、驱动注册、VBE 迁移 | 26（可与核心后期并行） |
| 38 | e1000 驱动与网络基础 | e1000 收发、DMA 环、loopback、Ethernet/ARP/IPv4/ICMP、静态地址配置 | 37、27、28 |
| 39 | UDP、socket、select/poll 与 DNS | socket 层、阻塞/非阻塞等待、UDP、select/poll、解析器 | 28、38 |
| 40 | TCP 与网络应用 | TCP 状态机、listen/accept/connect、流式 socket、至少一个应用 | 39 |
| 41 | file-backed mmap 与页缓存 | 文件映射、共享/私有、缺页、回写与一致性 | 27、28 |
| 42 | PE32 重定位、导入与共享 userlib 构建 | PE32 重定位/导入解析、共享 userlib 产物、动态加载器准备 | 29、41 |
| 43 | 用户态动态链接器与 dlopen | 启动时解析导入、`dlopen/dlsym/dlclose`、共享 libc、静态链接兼容 | 42、35、36 |

## 分阶段说明

### 阶段 26 — ABI 与运行库基座

- 内核侧：保持系统调用返回值是负数错误码；为需要“标准正 errno”的边界提供
  统一转换约定（用户侧包装层做转换，内核不引入第二套错误码）。
- userlib 侧：标准头文件入口（与现有 `userlib.h` 并存）；`errno` 改为标准正数
  语义，同时保留 `userlib.h` 兼容别名和旧接口（包括 `gets`），旧程序源码尽量
  不改；`setjmp/longjmp`、`assert`；补齐编译器需要的 64 位运行时辅助函数
  （除法、取模、整数/浮点转换），避免再缺 libgcc 符号。
- 验收：主机单测覆盖 errno 正负转换、setjmp/longjmp、64 位辅助函数；旧程序
  重新构建后仍能跑通核心回归。

#### 阶段 26 实现结果（2026-12-18）

- 用户侧 errno 改为标准正数（Linux/i386 编号）：`userlib/errno.h` 定义 `E*`，
  `userlib/errors.h` 保留负的 `ULIB_ERR_*` 内核 ABI 镜像；`userlib/syscall.h` 的
  内联包装失败时调用 `errno_set_kernel()` 一次转换（未知负码兜底 `EIO`），
  `strerror()` 正负都认，成功调用不清 errno。旧 `E*` 负值别名移除（`ENOTMOUNT`
  保留兼容别名）。
- 标准头入口：`stdio.h/stdlib.h/string.h/ctype.h/time.h/math.h/signal.h` 薄包装到
  `userlib.h`；新增 `stdarg.h/stdint.h/stdbool.h/setjmp.h/assert.h`，`stddef.h`
  补 `ptrdiff_t`、`limits.h` 补 `LLONG_*`；`userlib.h` 继续保留旧接口（含 `gets`）。
- `setjmp/longjmp` 手写内联汇编（目标 i386 与主机 x86_64 Windows），`assert` 失败经
  `__assert_fail()` 打印后 `abort()`。
- `userlib/runtime64.c` 提供 `__udivdi3/__umoddi3/__divdi3/__moddi3/__udivmoddi4`
  与整数↔浮点转换辅助函数；不依赖 libgcc。
- 验证：`mingw32-make -j8` 零警告，`unit: 277 checks passed`（新增正负 errno 转换、
  setjmp/longjmp、64 位除/模/转换断言）；QEMU `libctest` 新增 `setjmp: ok` 与
  `runtime64: ok`，FAT32 全量 182/182、FAT16 同样全过（VBE 模式）。
- 坑：(1) `__builtin_setjmp` 在主机 x86_64 Windows GCC 15 下被优化成恢复入口地址、
  `longjmp` 回去原地重进函数（无限栈溢出），所以 `setjmp.c` 手写汇编；(2) Makefile
  的 `-include` 漏了 userlib 的 `.d`，改 `errno.h` 后旧 `.o` 仍带负 errno 语义，
  `libctest` 的 `fopen` 失败断言报 `errno != ENOENT`；已把
  `$(USERLIB_OBJ:.o=.d)` 加入 `-include`；(3) edit 工具会剥掉 `tools/smoke_test.ps1`
  的 UTF-8 BOM，改后必须恢复。

### 阶段 27 — VMA、匿名 mmap、COW 与用户地址空间

- 内核侧：每进程 VMA 管理、匿名映射、按需分页、`mprotect`/`munmap`、COW 页
  机制（为 `fork` 和共享内存做准备）。**重点**：把当前只有页目录 1 号项的
  4 MiB 用户窗口改为多张用户页表覆盖的用户虚拟地址空间，保留内核低 4 MiB
  恒等映射和 `0xF0000000` 窗口的页目录项；堆/匿名映射按页从物理页框池取内存，
  不再固定在 `0x00480000`–`0x007E0000`（约 3.4 MiB）。单进程的实际上限取决于
  32 位虚拟地址空间、页框池（`min(物理内存, 256 MiB)`）以及与其他进程的共享；
  页表仍必须从低池（1–4 MiB）分配，需管理低池页表压力（必要时调整用户 VA
  布局/限制最大值）。修复 `userlib/malloc.c` 与内核堆界限不一致；为后续大量
  内核对象准备“页框支撑的小对象池”，不要把新表全部塞进 `.bss`。
- userlib 侧：`mmap/munmap/mprotect`（匿名）；调整 `malloc` 的大块分配/堆扩展
  策略（brk + mmap 协同），不再把固定的 `HEAP_LIMIT` 常量当不可突破的硬上限，
  由内核分配失败/系统调用错误来报告 OOM；保证线程栈/大分配有空间。
- 验收：分页自检扩展（VMA、保护区、COW、OOM）；`mmap` 与 `fork` 相关探针（若
  `fork` 未完成，先测 COW 模拟）；布局断言仍要求离 guard 至少 4 KiB。至少验证：
  单进程匿名分配明显超过 3.4 MiB（例如几十 MiB）、超出物理页框时干净返回 OOM、
  两个进程共享物理页框预算。

#### 阶段 27 实现结果（2026-12-18）

- 用户虚拟地址空间扩到 `0x400000`–`0x80000000`：每进程页目录项 1–511 按需从低池
  分配页表，保留内核 0–4 MiB 恒等映射和 `0xF0000000` 窗口。程序 `0x400000`–`0x480000`、
  堆 `0x480000`–`0x7FFEF000`、栈 guard `0x7FFEF000`、栈 `0x7FFF0000`–`0x80000000`
  （`kernel/include/program.h`、`kernel/include/proc.h`），guard 用例 CR2 改为
  `0x7ffef000`，`paging_nowindow` 断言 `0x00400000-0x80000000  not mapped`。
- VMA 层：`kernel/include/vma.h` + `kernel/mm/vma.c`，每进程按 start 排序的
  `IMAGE/STACK/HEAP/ANON` 区间（`[start,end)`、页对齐、不重叠）；节点来自页框支撑的
  32 字节对象池（每张低池页 127 个，**不进 `.bss`**），由 `proc_spawn` 建 IMAGE/STACK、
  `proc_brk` 建/扩 HEAP、`proc_mmap` 建 ANON，`release_slot` 用 `vma_destroy` 释放。
- 新系统调用 `SYS_MMAP 17`、`SYS_MUNMAP 18`、`SYS_MPROTECT 19`
  （`kernel/include/syscall.h`、`kernel/core/syscall.c`、`kernel/proc/proc_mmap.c`）：
  匿名映射在 `0x480000`–`0x7FFEF000` 自顶向下找洞，PTE 以 `PAGE_SOFT_RESERVED`
  预留、触碰时 `#PF` 兑现；`mprotect`/`munmap` 只作用于 ANON VMA；参数/区间非法返回
  `SYS_ERR_INVAL (-501)`，分配失败返回 `PROC_ERR_MEM (-302)`。`PAGE_SOFT_COW`
  （bit 10）与 `frame.c` 的 16 位页框引用计数（低池预留 16 页框）一起支撑 COW；
  `paging_cow_break()` 在写 `#PF` 时复制新页。
- `SYS_BRK` 支持收缩：`proc_brk` 改页对齐处理、维护 HEAP VMA（含 `brk` 回退释放页）；
  `userlib/malloc.c` 去掉固定 `HEAP_LIMIT`，`>=128 KiB` 走匿名 mmap（16 字节头、魔数
  `0x4D4D4150`），`free/realloc` 按魔数区分两种块；新增 `userlib/sys/mman.h`、
  `userlib/mmap.c`。
- 自检与用户测试：`paging_selftest` 扩到 **63** 条（VMA 7、COW 18、保护 6、OOM 4 等），
  新增 `programs/mmaptest.c` 与 5 个 smoke tag（`mmaptest_malloc/big/protect/errors/pass`）；
  `tools/smoke_test.ps1` 用例数 182 → **187**。
- 验证：`mingw32-make -j8` 零警告，主机单测 **277** 条通过；按用户要求阶段内只跑
  受影响用例，FAT32/FAT16 目标子集（分页自检、guard/fault、libctest、mmaptest 等）
  全过；全量 187 项留到大阶段收尾再跑。
- 坑：(1) `paging_test.c` 里静态 `uint32_t held[900]` 把内核镜像顶过 `0x84000` guard
  （`kernel image ends at 0x84020`），测试必须省 `.bss`，改为 `next` 链表；
  (2) `paging_reserve_user` 必须保留 `PAGE_PROT_WRITE` 位，否则 `#PF` 兑现后写入仍
  只读；(3) `kernel/include/syscall.h` 的内联 asm 约束用 `"b"(address)`，不要按
  指针/整数强转（主机 64 位单测会报 `cast from pointer to integer of different size`）；
  (4) `SYS_ERR_INVALID` 是 -201，mmap 参数错误必须用新加的 `SYS_ERR_INVAL`（-501），
  否则用户看到 `ENOSYS`；(5) `-Only` 是精确 tag 不是通配，且 `ed_*` 等有状态依赖；
  (6) 内核 `.bss` 余量只剩约 7.5 KiB，新表/测试数组不要静态开。

### 阶段 28 — 文件对象、fd、目录与旁路权限

- 内核侧：把当前 per-PCB fd 表提升为引用计数的文件对象层（普通文件、管道、
  目录，后续 socket/tty 接进来）；可扩展 fd 表与 `dup/dup2/fcntl`；`stat`/
  `fstat`（读取旁路权限元数据并映射到 mode/uid/gid）；打开/读取/遍历目录；
  `chdir`/`getcwd`；统一的等待队列和可中断/超时阻塞，替代各处轮询让出。
- 权限（方案 A）：实现根目录隐藏元数据文件的加载/查找/缓存/提交/回收；把
  `stat/fstat/chmod/chown/umask` 与打开/读写/执行权限检查接入；创建/删除/
  改名/覆盖写同步更新元数据并定义提交顺序；扩展 `fsck` 校验元数据；元数据
  模块绕开普通路径操作和目录迭代，避免递归。记录键用父目录簇号 + 8.3 短名，
  不能依赖文件自身簇号（空文件/空目录没有数据簇），rename 时同步更新键。
- 阶段体量较大，可拆成 28a（文件对象/fd/目录/等待）和 28b（旁路权限与进程
  凭证），但两者都必须在进入阶段 29 前稳定；`userlib` 侧提供低层 fd 包装、
  错误码转换和文件/目录/权限系统调用入口。
- 验收：文件、管道和阻塞等待的旧行为保持；新增 fd 扩展、dup、目录遍历、
  cwd、stat/chmod/chown、权限拒绝、元数据持久化与 fsck 修复测试；模拟外部
  工具删除/改名文件后 fsck 能报孤儿/缺失，文件流用例仍兼容。

#### 阶段 28a 实现结果（2026-12-18）

- 文件对象：`kernel/include/file.h` + `kernel/proc/file.c`，低池页框承载的
  `file_obj_t`（普通文件/目录共用，记录读写方向、append、偏移、大小、flags、
  `dir_index`、路径），引用计数；`proc_file_t` 从内嵌路径/偏移缩成
  `{file_obj_t *obj; uint32_t flags;}`，`PROC_MAX_FDS` 4 → 16，`.bss` 余量回到
  约 31 KiB。管道仍走独立管道表，不改成文件对象。
- 系统调用 20–27：`SYS_STAT/FSTAT/DUP/DUP2/FCNTL/GETDENTS/CHDIR/GETCWD`；
  `SYS_O_DIRECTORY=32`、`SYS_F_GETFD/SETFD/GETFL/SETFL`、`SYS_FD_CLOEXEC`。
  dup/dup2 共享文件对象偏移；坏 fd 统一返回 `PROC_ERR_NO_FD(-304)`（历史
  `read/write` 的越界/未打开语义保持不变）。
- 目录与 cwd：`kernel/proc/proc_dir.c` 做词法路径归一化（合并 `//`、消掉 `.`/`..`），
  cwd 用低池一页承载（NULL = `/`）；`open` 支持 `O_DIRECTORY`、`getdents` 逐批
  返回条目、`stat/fstat` 按 FAT 属性映射到 mode（只读文件 0444、普通文件 0644、
  只读目录 0555、可写目录 0755）。子进程从 shell 继承 cwd
  （`proc_spawn(..., cwd, ...)`，`shell_proc.c` 传 `shell_current_dir`）。
- 等待队列：`kernel/include/wait.h`，实现在 `proc.c`（`waitq_init/wake_all/
  wake_one/sleep`），进程新增 `waiting/wait_ticks/wait_timedout`；管道读写改用
  等待队列（带 1000 拍超时兜底），`proc_tick` 扫描超时，旧轮询保留为兜底。
- userlib：`userlib/sys/stat.h` + `userlib/stat.c`（`stat/fstat` 包装），
  新 fd/目录/路径调用经 `kernel/include/syscall.h` 的包装接入；errno 正负转换沿用。
- 测试：新增 `programs/fdtest.c`（dup 共享偏移、stat/fcntl/append、目录遍历、
  cwd/相对路径、错误路径），6 个 smoke tag（`fdtest_dup/stat/dir/cwd/errors/pass`）
  与 `cwd_inherit`（`cd a/b` 后 `run wc.exe inside.txt`）；矩阵 187 → 194 项，
  `-Fast` 175 → 182，主机单测仍 277 条。
- 验证：`mingw32-make -j8` 零警告；按用户要求阶段内只跑受影响用例，FAT32 与
  FAT16 的目标子集全过；全量 194 项留到大阶段收尾。
- 踩坑：(1) userlib 的 `.c` 编译没有 `-Iuserlib`，`userlib/stat.c` 写
  `<sys/stat.h>` 会落到 MinGW 系统头，`stat` 被改名成 `_stat64i32` 导致链接
  未定义；要写 `"sys/stat.h"`；(2) 根目录不是 FAT 目录项，`fs_stat("/")` 返回
  NOT_FOUND，`open("/", O_DIRECTORY)` 要单独按目录处理（`stat`/`chdir` 已有特判）；
  (3) 只加新系统调用时别忘了 `userlib` 的 `.d` 依赖（阶段 26 坑）和 `-Only` 精确 tag。

### 阶段 29 — fork/exec/wait 与环境变量

- 内核侧：`fork`（基于阶段 27 的 COW）、`execve`（仍加载 PE32，支持参数和
  环境块）、`waitpid` 与退出状态、`envp` 存放到用户栈/进程控制块；扩大进程表
  和内核栈的承载方式，不再依赖固定 16 个槽的硬上限。
- userlib 侧：`fork/execve/execvp/wait/waitpid`、`_exit`、环境变量 API；
  `system()` 走真正的子 shell（若保留旧行为需要明确文档）。终端相关环境约定
  （`TERM`、`NO_COLOR`、`PS1`、`COLUMNS`、`LINES` 等）通过这里的 `envp` 传递，
  在阶段 30/34 读取。
- 验收：fork+exec 简单程序、退出码/信号状态、环境传递、僵尸回收；shell 现有
  `run`/`spawn` 行为不回归。

### 阶段 30 — stdio、终端输出与文件/目录 libc 重写

- userlib 侧：stdio 改用真实文件对象和 fd 层；支持 `fdopen/freopen`（视需要
  在阶段内拆分）、标准缓冲策略、多槽 FILE、`ungetc` 之外更完整的流语义；
  修正 `tmpfile` 的匿名/删除语义；目录 API（`opendir/readdir/closedir`）；
  统一 errno 与返回值；为线程安全预留锁接口。stdout 接 tty 时行缓冲、接普通
  文件/管道时保持现有策略；加入 `isatty`、`TIOCGWINSZ`（80x25 或后端实际
  尺寸）、`TERM`/`NO_COLOR` 读取，给后续 ANSI 输出和全屏工具用。
- 终端输出（内核 console/tty 输出路径，内核 `kprintf` 和用户 `SYS_WRITE` 共用）：
  实现 ANSI 子集：16 色 SGR（30–37/40–47/90–97/100–107、0、1/22、39/49、
  7/27）、清行 `ESC[K`、清屏 `ESC[2J`、基础光标显示/隐藏和响铃 `\a`；`\r`
  覆盖写配 `ESC[K` 支持进度条。解析状态跨多次 `console_putc()` 保持，与
  `console_set_color()` 共享/同步属性并在提示符/清屏时 reset；属性随字符
  进入 shadow/history，状态条和回看不能被用户程序颜色污染；无 ESC 的默认
  纯文本输出内容保持不变。本阶段不做 256 色/truecolor、UTF-8 或完整 VT100。
- 验收：stdio 读写、定位、错误、管道 stdin、目录操作；ANSI 16 色、清行、清屏、
  进度条、`isatty`/窗口尺寸；颜色属性读 `g_display_mirror` 的 cell 高字节并
  同时在文本后端核对真实 VGA 内存（`pmemsave 0xb8000 4000`）；旧用例按字符
  读取的内容不回归，文本和 VBE 两种后端都要跑；主机单测覆盖纯部分，QEMU 测
  系统调用部分。

### 阶段 31 — printf/scanf/strtod 与数学补全

- userlib/format：补齐浮点格式化（`%f/%e/%g/%a` 等）、宽度/精度/长度修饰符、
  `%n`/`%o` 等缺失能力；`scanf/sscanf`；`strtod/strtof/strtoll/strtoull`、
  `div/ldiv`；补齐 libc 常用字符串/内存函数和 `qsort_r` 之类需要的新入口。
- math：补缺失函数和分类宏/`fenv`；精度和大参数三角的边界继续在文档中说明。
- 验收：主机单测为主；QEMU 验证格式化到控制台/文件；保留 x87 每进程状态
  的约定。阶段较长时可拆成 31a/31b，但仍以“格式化/解析/数学”为一组。

### 阶段 32 — 64 位时间、时钟、睡眠与定时器

- 内核侧：`time_t` 和为 64 位时间/纳秒服务的系统调用；`clock_gettime`
  （实时/单调）、`nanosleep`、定时器和等待超时；利用 RTC 与 PIT 节拍；
  仍然只提供 UTC，不做时区/夏令时。
- userlib 侧：标准时间类型和接口、`gettimeofday`、睡眠函数；`clock()` 改为
  进程 CPU 时间或明确区分系统 uptime；`strftime` 保持 UTC。
- 验收：2038 边界、64 位算术、睡眠精度与超时唤醒；旧时间测试迁移并注明
  32 位 ABI 变化。

### 阶段 33 — 异步信号

- 内核侧：为进程/线程保存信号掩码、待处理信号和处理函数表；在返回用户态或
  系统调用被中断时投递；支持默认动作、忽略、用户处理函数和信号栈/恢复路径；
  `kill/raise`、`sigaction/sigprocmask`、`alarm` 等基础接口；让阻塞等待可被
  信号中断并返回 `EINTR`。
- userlib 侧：同步 `raise` 升级为完整的基础信号 API；`abort` 按约定处理。
- 验收：Ctrl+C 所需的基础信号先能用 kill 测；信号处理函数返回、掩码恢复、
  EINTR 和默认退出码；不要求异步信号安全的全套 POSIX 细节，但要在阶段文档
  写清边界。

### 阶段 34 — 作业控制、终端体验与 termios

- 内核侧：tty/终端对象与行规程（规范模式/原始模式、回显、退格、EOF 等）；
  进程组、会话、控制终端、前台/后台进程组；Ctrl+C 发 SIGINT、Ctrl+Z 发
  SIGTSTP；`tcgetattr/tcsetattr` 等 termios 子集；文本和 VBE 控制台共用输入
  路径。keyboard/tty 跟踪 Ctrl/Shift 等修饰键，方向键/编辑键等产出 ANSI
  序列；tty 行规程支持 Ctrl+D EOF、Ctrl+L/R/A/E/U/K/W、行内编辑和 raw 模式；
  阶段 34 开始前先定 Home/End 在 shell 行编辑和 `console` 回看之间的键位分配，
  以及 raw 模式下的粘贴回显/缓冲语义。
- shell/程序：`jobs/fg/bg`、作业状态与 `waitpid` 的 WIF* 状态；把现有
  `SYS_READ_IN` 的键盘/回显/批量读逻辑迁到 tty 行规程，保证 `more`/`wc`/`grep`/
  `ed` 等程序仍正确；`SYS_READ_IN` 旧接口可作为兼容包装保留。shell 行编辑补
  左右/Home/End/Delete、关闭引号不打扰补全、更长的持久历史和 Tab 补全；补
  Ctrl+D/Ctrl+L/Ctrl+R 等常用键。
- 终端体验：实现内部剪贴板和“回看区键盘选择 + 复制到内部剪贴板 + 在提示符/
  raw 程序中粘贴”，仅处理纯文本，不依赖宿主剪贴板；方向键等改用终端 ANSI
  序列后，回看仍可用。阶段 34 可拆成 34a（行规程/termios/作业控制）和 34b
  （行编辑/历史/补全/剪贴板/键盘选择），但都要保持旧程序可运行。
- 验收：Ctrl+C/Ctrl+Z、前后台切换、termios 原始模式、管道与作业控制并存；
  行编辑/历史/Tab 补全/内部剪贴板和粘贴；旧 stdin 用例按新语义更新期望并说明
  原因；两种显示后端都要跑。阶段 34 之后可选的增强（备用屏幕、完整光标寻址/
  保存恢复等 VT100 子集、PS/2 鼠标驱动/滚轮/鼠标选择、全屏程序支持）不阻塞
  V2 主线；256 色/truecolor、UTF-8 和宿主剪贴板不在 V2 内。

### 阶段 35 — 内核线程、clone、TLS 与 futex

- 内核侧：线程与原进程共享地址空间和 fd 表；`clone` 风格创建、线程退出/
  回收/等待、线程 ID；内核线程栈和线程表改为可增长/页框支撑；TLS 基址
  （段/线程指针）；futex 等待/唤醒和超时，接入等待队列与定时器。
- 验收：线程创建/退出/join 的内核自检；多线程共享内存、TLS 隔离、futex
  阻塞唤醒、OOM 和回收；不引入内核堆的边界要明确。

### 阶段 36 — pthread 子集与线程安全 libc

- userlib：pthread 子集（创建/join/self/equal/exit、mutex、条件变量、读写锁、
  once、线程局部存储键）；`errno` 线程局部化；stdio、malloc、时间/信号相关
  全局状态加锁或线程局部化；`atexit` 与线程退出关系写清。
- 验收：主机侧纯逻辑单测 + QEMU 并发程序（互斥、条件变量、读写锁、TLS、
  多线程 malloc/stdio）；配合阶段 33 的每线程信号掩码。

### 阶段 37 — PCI 核心子系统

- 内核侧：PCI 配置机制（0xCF8/0xCFC）枚举总线/设备/功能；读取厂商/设备/
  class、BAR 探测与 IO/MMIO 资源分配；IRQ 路由（PIC INTx）与中断注册；
  驱动注册/probe 接口；VBE 改为通过 PCI 子系统找到 VGA BAR0，不再自己扫
  配置空间；e1000 作为第一个 PCI 驱动接入。
- 验收：QEMU 下 PCI 设备枚举自检；VBE 两种显示模式不回归；e1000 能被发现并
  分配 BAR/IRQ；不含热插拔/MSI/PCIe。

### 阶段 38 — e1000 驱动与网络基础

- 内核侧：e1000 初始化、收发描述符环、DMA 缓冲（注意页框的物理地址与
  0xF0000000 临时窗口/低池的区别）、PCI IRQ 收包；loopback 接口；以太网帧、
  ARP、IPv4、ICMP；收包队列/等待队列；**先提供静态 IPv4 配置命令**（地址、
  掩码、网关、DNS 服务器），DHCP 不在本版强制范围，网络阶段再视需要决定。
- 验收：无网卡时 loopback 自检；QEMU `-net user,model=e1000` 下 ARP/ICMP
  （ping 网关）通过；驱动中断不能破坏现有 IF=0/临界区约定。

### 阶段 39 — UDP、socket、select/poll 与 DNS

- 内核侧：socket 对象接入 fd 层；`AF_INET`、`SOCK_DGRAM` 的
  bind/connect/sendto/recvfrom/shutdown；非阻塞与阻塞等待；`select/poll`
  超时；UDP 校验和与端口管理；内核错误码映射。用户侧 socket API 与 DNS
  解析器（先按 UDP 查询配置的 DNS 服务器，`getaddrinfo` 子集或等价接口，
  并说明支持的记录类型/超时/重试）。
- 验收：loopback UDP 收发、非阻塞、select/poll 超时、DNS 查询（QEMU 用户
  网络的 DNS 地址 10.0.2.3 或测试可配置服务器）；不要求完整 POSIX socket
  选项，但要在文档列出支持表。

### 阶段 40 — TCP 与网络应用

- 内核侧：TCP 状态机（三次握手、序号/确认、重传、窗口、关闭/TIME_WAIT/
  RST），监听队列，listen/accept/connect/read/write/close；
  socket 流式接口与 select/poll/超时；与等待队列、定时器、信号中断配合。
- 应用：至少一个端到端网络应用（例如最小的 TCP 客户端加 DNS，或 HTTP
  客户端），用它验证 e1000 + IPv4 + TCP + socket 的真实路径。
- 验收：QEMU 用户网络或主机回环服务下 TCP 连接/传输/关闭；异常路径（超时、
  对端关闭、重置）；旧程序与网络无关的回归不回归。

### 阶段 41 — file-backed mmap 与页缓存

- 内核侧：文件映射 VMA、页缓存、缺页装入、`MAP_PRIVATE`/`MAP_SHARED`、
  `msync`/回写/一致性；与文件对象、fd、截断、进程退出和 COW 的交互；为
  动态加载器提供可执行的映射。
- userlib：file-backed `mmap/munmap/msync`；测试文件映射读写与共享。
- 验收：私有/共享映射、回写、截断/关闭后的行为、与 COW 的交叉测试；
  页缓存回收和物理页框引用计数要覆盖。

### 阶段 42 — PE32 重定位、导入与共享 userlib 构建

- 加载器/构建：扩展 PE32 加载器处理基址重定位和导入表（仍固定 PE32，不做
  ELF）；把 userlib 编译/链接为可共享的 PE32 库或等价共享对象，提供导出符号；
  确定主程序与共享库的地址布局、重定位策略和符号解析接口。
- 关键设计问题（实现前先写进阶段文档）：共享 userlib 的数据段如何按进程/
  线程隔离，尤其是正 errno（配合阶段 36 的 TLS）、stdio 状态、malloc 堆；
  文本重定位/可写数据段的 COW；库的加载地址和 512 KiB 程序窗口的关系。
- 验收：一个简单共享库能被主程序引用并运行；重定位/导入错误有明确错误码；
  静态链接路径仍可构建（兼容旧镜像/测试），动态路径逐步成为默认。

### 阶段 43 — 用户态动态链接器与 dlopen

- userlib/加载器：启动时映射共享 userlib、解析导入、初始化（构造/析构的
  约定可先最小化）；`dlopen/dlsym/dlclose/dlerror`；库引用计数与卸载；与
  fork/exec/线程的交互；file-backed mmap（阶段 41）是底层依赖。
- 验收：`dlopen` 加载一个磁盘上的 PE32 共享库、解析符号、调用、关闭并卸载；
  动态链接的程序体积下降且旧静态程序仍可运行；在两种显示后端和多种进程类型
  下做回归。

## 实施顺序与节奏

1. **阶段 26–29** 先打牢 ABI、虚拟内存、文件对象/fd 和 fork/exec；没有这些，
   后面的 stdio、信号、线程、socket 都会反复返工。
2. **阶段 30–34** 完成用户可见的 libc、时间、信号和终端体验：阶段 30 加 ANSI
   16 色/清行清屏/基础光标和 isatty/窗口尺寸，阶段 34 加行规程/行编辑/历史/
   补全/内部剪贴板和作业控制；阶段 31 可与 30/32 并行开发，但仍按依赖顺序集成。
3. **阶段 35–36** 完成线程内核原语和 pthread 子集；线程安全的 libc 是后续网络
   服务和动态链接稳定性的前提。
4. **阶段 37–40** 做 PCI、e1000 和完整 IPv4 网络；PCI 可以更早开始，但网络
   socket 依赖阶段 28 的 fd/等待队列。
5. **阶段 41–43** 补 file-backed mmap、PE32 重定位/共享 userlib 和动态链接器；
   最后把动态链接纳入默认构建并保留静态链接兼容路径。

每个阶段结束：`mingw32-make -j8` 零警告、主机单测扩展、相关 `-Only` 目标回归
通过；每个大波次结束补 `-Fast`；V2 收尾再跑完整矩阵（两套盘、两种显示模式）
和 `docs/AGENTS/README` 的事实同步。不要每改一行就启动全量矩阵，也不要为了
省事跳过布局断言和两种显示后端。

## 风险与跨阶段约束

- **内核静态数据空间**：当前离 guard 只有约 12 KiB。VMA、fd 表、进程/线程表、
  等待队列、信号、socket、PCI 驱动等都不能再无条件塞进 `.bss`；应使用页框
  支撑的对象池/可扩展表，并继续让 `check_layout.py` 强制 4 KiB 余量。
- **资源上限**：`PROC_MAX=16`、fd 4 个、内核栈 4 KiB 都会成为网络服务/线程/
  fork 的瓶颈。阶段 28/29/35 必须一起设计可扩展的进程/线程/fd/内核栈布局，
  不能只改一个常量就以为完成。用户页表仍从 1–4 MiB 低池分配，低池只有约
  3 MiB，按 4 KiB 一张页表算约 768 张（覆盖 3 GiB），阶段 27 必须把页表数量/
  回收和用户 VA 上限一起设计，避免地址空间一大就耗尽低池。
- **FAT32 权限边界（方案 A）**：旁路元数据文件能持久化 mode/uid/gid，但 FAT
  本身没有事务和 inode/ACL 语义：创建/删除/改名/覆盖写要同步更新目录项和
  元数据并定义提交顺序与失败恢复；外部工具（Windows/7-Zip）不识别隐藏元数据
  文件，可能留下孤儿或失效记录，必须由 fsck 清理；复制/更换介质不会自动带
  权限；元数据模块的读写不能递归走普通路径和目录扫描。阶段 28 的 28a/28b
  拆分和测试计划要把这些放进验收，不能假设可以像 ext4 那样落盘；完整的
  Unix 权限文件系统（方案 B）不在 V2 内。
- **终端体验迁移**：ANSI 解析会改变 console 输出路径，必须保证默认无 ESC
  输出字节不变、属性状态跨 `console_putc()`/`console_set_color()` 同步、颜色
  不污染状态条/回看；测试不能只读 mirror，文本后端还要核对真实 VGA 内存。
  Home/End 现在是回看键，阶段 34 要明确与行编辑的分工；宿主剪贴板需要 QEMU
  guest agent/SPICE/VMware Tools 等客户机通道，V2 只做内部剪贴板；256 色/
  truecolor 与 UTF-8 也不在 V2；完整 VT100/备用屏、PS/2 鼠标可作为阶段 34
  之后的可选小阶段，不阻塞主线。
- **兼容性迁移**：正 errno、64 位 `time_t`、fd/stdio 重写和 tty 行规程都会
  改变用户侧行为。策略是保留 `userlib.h` 兼容层和旧接口，先让旧程序能编译
  运行，再逐步迁移调用者和测试；每次语义变化在提交信息和路线图里说明。
- **终端输入迁移**：阶段 34 会替换 `SYS_READ_IN` 的现有回显/退格/批量读逻辑，
  `more`、`wc`、`grep`、`ed` 和 all pipe/stdin 用例要一起验证；不能只在新
  termios 路径上通过而把旧程序弄坏。
- **PE32 动态加载**：重定位/导入表、共享库数据段的进程/线程隔离、地址空间
  布局和 COW 都是新问题；实现前先有独立的小设计说明，且始终固定 PE32，不
  借机引入 ELF。
- **网络硬件与测试**：e1000 DMA 需要物理地址，内核 4 MiB 以上页框不能直接
  当指针；必须通过低池或窗口映射处理。测试同时覆盖无网卡 loopback 和 QEMU
  `-nic user,model=e1000`，网络测试不要依赖外部互联网。
- **布局/镜像回归**：大版本期间每次新增内核符号都要看 `kernel_headroom`；
  字符镜像地址仍由 `build/layout.json` 提供，不能写死；测试脚本编辑仍是
  UTF-8 BOM，改完检查前三字节。
- **不做的事**：V2 不做 ELF、不做 i18n/timezone（UTF-8/宽字符/中文控制台字体/
  时区）、不做 256 色/truecolor、不做宿主剪贴板、不做 PCI 热插拔/PCIe/MSI，
  也不做方案 B 的新 Unix 文件系统。若阶段中认为必须改变这些，先向用户确认后
  再更新本文件。
