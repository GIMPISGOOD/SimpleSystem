# 下一大版本规划：V2（阶段 26–43）

> 状态：**规划中，尚未开始实施**。决定记录日期：2026-12-17。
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

明确不在 V2 内：ELF、i18n/timezone（locale/宽字符/UTF-8/TZ/中文控制台字体）、
PCI 热插拔/PCIe/MSI、以及未列在决定里的高级硬件特性。阶段实施时如果发现必须
引入其中一项，先回到用户确认，不要偷偷扩展范围。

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
- V2 的 VFS/`stat` 可以为源码兼容提供 mode/uid/gid 字段，但 FAT 后端只能做
  **合成策略**，不是 FAT 里的真实权限：例如目录 0755、文件 0644、只读位清掉
  写权限位，可执行性按 `/BIN` 或扩展名约定；具体策略在阶段 28 定稿并写入文档。
  进程权限检查也不能假设 FAT 能存储或持久化 chmod。
- 如果要在 FAT32 上真正保存 Unix 权限（chmod/uid/gid/setuid），必须另做元数据
  机制（旁路元数据文件/镜像）或增加一个 Unix 风格文件系统。这会扩展 V2 范围，
  **目前未决定**；在用户决定前，V2 不承诺“完全 Unix 权限”。

## 阶段总览（18 个阶段）

按“先地基、再用户环境、再并发、再设备/网络、最后动态加载”排列。阶段号是
顺序编号，一个阶段可以拆成多个可独立构建/验证的小步；不要求每个小步单独提交。

| 阶段 | 主题 | 关键产出 | 主要依赖 |
|------|------|----------|----------|
| 26 | ABI 与运行库基座 | 标准头、正 errno 兼容层、setjmp/longjmp、编译器辅助函数 | 现有阶段 25 |
| 27 | VMA、匿名 mmap、COW 与用户地址空间 | VMA、COW 页、匿名映射、`mprotect`/`munmap`、多用户页表、取消 3.4 MiB 固定堆窗口 | 26 |
| 28 | 文件对象、阻塞等待、fd 与目录 | 引用计数文件对象、可扩展 fd、dup/fcntl、stat/chdir、目录 API、等待队列 | 27 |
| 29 | fork/exec/wait 与环境变量 | `fork`、`execve`、`waitpid`、退出状态、`envp` | 27、28 |
| 30 | stdio/文件/目录 libc 重写 | 标准 FILE/stdio、fd 层、目录 API、错误处理统一 | 28、26 |
| 31 | printf/scanf/strtod 与数学补全 | 浮点格式化、解析族、缺失数学函数与分类/fenv | 26（可与 30/32 并行） |
| 32 | 64 位时间、时钟、睡眠与定时器 | `time_t` 64 位、`clock_gettime`、`nanosleep`、超时机制 | 26、28 |
| 33 | 异步信号 | 信号状态、内核投递、`sigaction`/`sigprocmask`/`kill`、EINTR | 29、32 |
| 34 | 作业控制、终端与 termios | tty 行规程、进程组/会话、Ctrl+C/Ctrl+Z、jobs/fg/bg | 28、29、33 |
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

### 阶段 28 — 文件对象、阻塞等待、fd 与目录

- 内核侧：把当前 per-PCB fd 表提升为引用计数的文件对象层（普通文件、管道、
  目录，后续 socket/tty 接进来）；可扩展 fd 表与 `dup/dup2/fcntl`；`stat`/
  `fstat`（FAT 只读位映射，完整 Unix 权限边界见上节）；打开/读取/遍历目录；
  `chdir`/`getcwd`；统一的等待队列和可中断/超时阻塞，替代各处轮询让出。
- userlib 侧：低层 fd 包装、错误码转换；文件/目录系统调用入口。
- 验收：文件、管道和阻塞等待的旧行为保持；新增 fd 扩展、dup、目录遍历、
  cwd、stat 测试；文件流用例仍兼容。

### 阶段 29 — fork/exec/wait 与环境变量

- 内核侧：`fork`（基于阶段 27 的 COW）、`execve`（仍加载 PE32，支持参数和
  环境块）、`waitpid` 与退出状态、`envp` 存放到用户栈/进程控制块；扩大进程表
  和内核栈的承载方式，不再依赖固定 16 个槽的硬上限。
- userlib 侧：`fork/execve/execvp/wait/waitpid`、`_exit`、环境变量 API；
  `system()` 走真正的子 shell（若保留旧行为需要明确文档）。
- 验收：fork+exec 简单程序、退出码/信号状态、环境传递、僵尸回收；shell 现有
  `run`/`spawn` 行为不回归。

### 阶段 30 — stdio/文件/目录 libc 重写

- userlib 侧：stdio 改用真实文件对象和 fd 层；支持 `fdopen/freopen`（视需要
  在阶段内拆分）、标准缓冲策略、多槽 FILE、`ungetc` 之外更完整的流语义；
  修正 `tmpfile` 的匿名/删除语义；目录 API（`opendir/readdir/closedir`）；
  统一 errno 与返回值；为线程安全预留锁接口。
- 验收：stdio 读写、定位、错误、管道 stdin、目录操作；主机单测覆盖纯部分，
  QEMU 测系统调用部分。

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

### 阶段 34 — 作业控制、终端与 termios

- 内核侧：tty/终端对象与行规程（规范模式/原始模式、回显、退格、EOF 等）；
  进程组、会话、控制终端、前台/后台进程组；Ctrl+C 发 SIGINT、Ctrl+Z 发
  SIGTSTP；`tcgetattr/tcsetattr` 等 termios 子集；文本和 VBE 控制台共用输入
  路径。
- shell/程序：`jobs/fg/bg`、作业状态与 `waitpid` 的 WIF* 状态；把现有
  `SYS_READ_IN` 的键盘/回显/批量读逻辑迁到 tty 行规程，保证 `more`/`wc`/`grep`/
  `ed` 等程序仍正确；`SYS_READ_IN` 旧接口可作为兼容包装保留。
- 验收：Ctrl+C/Ctrl+Z、前后台切换、termios 原始模式、管道与作业控制并存；
  两种显示后端都要跑；旧 stdin 用例按新语义更新期望并说明原因。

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
2. **阶段 30–34** 完成用户可见的 libc、时间、信号和终端作业控制；阶段 31 可与
   30/32 并行开发，但仍按依赖顺序集成。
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
- **FAT32 权限边界**：FAT 只能存只读等属性，不能存 Unix rwx/uid/gid；V2 的
  `stat` 字段只能是合成策略，真正持久化的 chmod/ACL 要么另做元数据机制、要么
  引入新文件系统（目前未决定）。阶段 28 的权限设计不要假设可以像 ext4 那样
  落盘；如果用户要求完整 Unix 权限，先更新本计划的范围决定。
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
- **不做的事**：V2 不做 ELF、不做 i18n/timezone、不做 PCI 热插拔/PCIe/MSI。
  若阶段中认为必须改变这些，先向用户确认后再更新本文件。
