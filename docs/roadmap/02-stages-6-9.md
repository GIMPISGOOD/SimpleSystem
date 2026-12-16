# 路线图：阶段 6–9

### 阶段 6 — M2 分页（3–5 天）✅ 已完成

**实现结果**：

实际地图与计划基本一致，只多了一处：内核区被 guard 页切成两段。

| 虚拟地址 | 页数 | 权限 | 用途 |
|----------|------|------|------|
| `0x00000000`–`0x00084000` | 132 | supervisor rw | 内核镜像（末端 `0x46824`）、boot_info、E820、引导器 |
| `0x00084000`–`0x00085000` | 1 | **不映射** | 内核栈 guard |
| `0x00085000`–`0x00100000` | 123 | supervisor rw | 内核栈（44 KiB）、VGA `0xB8000`、字形平面 `0xA0000` |
| `0x00400000`–`0x00480000` | 128 | user rw | 程序镜像窗口 |
| `0x007F0000`–`0x00800000` | 16 | user rw | 用户栈（栈顶 `0x800000`） |
| `0x007EF000`–`0x007F0000` | 1 | **不映射** | 用户栈 guard |
| 其余 | — | 无页表项 | 访问即 `#PF` |

- **只有两张页表**：`0x400000` 与 `0x7F0000` 恰好同属 `PD[1]`（`0x400000`–`0x7FFFFF`），
  所以程序窗口与用户栈共用一张表，页目录也只需要 2 项。这条"省一张页表"的巧合被写成了
  编译期断言（`PROGRAM_BASE` 与 `PROGRAM_STACK_TOP-1` 必须落在同一个 4 MiB 里）——
  哪天上限一改就编不过，而不是静默映射到别处。
- **`#PF` 诊断**：`kernel/mm/fault.c` 打印 `CR2` 与错误码的三位含义
  （`page not present`/`protection violation`、`read`/`write`、`supervisor`/`user`，
  外加保留位与取指位），然后交回 `idt.c` 的通用路径：CPL=3 终止程序（退出码 `-15`），
  CPL=0 打印完整现场并停机。`idt.c` 的异常分支因此多了一步"先看有没有专用处理函数"。
- **系统调用入口换成了页表检查**：`user_buffer_ok()` 现在是
  `paging_user_range_ok(addr, len, need_write)`，逐页查 PTE 的 P/U/W 三位，
  比 M1 的"落在某个地址范围内"更硬——它问的是页表，不是约定。
- **`paging` 命令**（`kernel/test/paging_test.c`）：先按页表实况打印 7 段连续映射
  （含两处一行宽的 guard 空洞），再跑 **24 条自检**（3 条状态 + 13 条按地址的探针 +
  8 条区间检查），全过时只打 `paging checks: 24 passed, 0 failed`。
  断言的是"0 failed"而不是条数，以后加探针不用回来改回归脚本。
- **两个演示程序**：`fault.bin` 往 `0x9000` 写（错误码 P=1 → `protection violation`），
  `guard.bin` 把 `esp` 挪到 `0x7EF000` 再写（P=0 → `page not present`）。
  两种错误码各覆盖一次；`0x480000` 以上那种"越过窗口"没有单独的演示程序——
  每次 #PF 都得死一个程序，一个失败模式给一个可执行样本就够，其余的由自检探针覆盖。
- **构建期断言多了三条**（`check_layout.py kernel` 第 4 个参数是 `paging.h`）：
  镜像末端不得越过 `KERNEL_STACK_GUARD`；页目录与两张页表必须 4 KiB 对齐、互不重叠。
  两条都用"故意破坏"验过：把 guard 改成 `0x40000` → `kernel image ends at 0x46814,
  past the kernel stack guard page 0x40000`；把 `aligned(4096)` 改成 16 →
  `user_table is at 0x1D010, not 4096-byte aligned`。
- 回归：64 → **76 项**，两套盘各跑一遍全过（新增 12 项：启动自检行、5 条 `paging`
  输出、6 条两种 #PF 的 CR2/原因/退出码）。
- 顺带修掉两个"分页提示多问一次"的小毛病（都是改盘上文档时发现的）：`cat` 在文件
  正好结束于页边界时不再要求多按一次键（用 `fs_stat` 拿到大小来判断有没有下一页），
  `ls` 用"多取一项"判断还有没有下一页，正好一页时不再问。这不只是手感问题——
  多出来的那个按键会留在键盘队列里，把下一条命令的头几个字符吃掉。

实施中踩到的坑，以及一个必须说清楚的限制：

1. **页地址和字节地址不能直接比大小**。`paging_user_range_ok()` 的循环原本写成
   `if (page >= address + length - 1) return 1;`——左边是页起始地址、右边是字节地址。
   区间终止在映射区最后一行时，循环会多走一页：`0x400000 + 512 KiB` 的最后一步去查
   `0x480000`，那页当然不存在，于是"整个程序窗口可写"被拒。症状很隐蔽：`hello.bin`
   的静态字符串能打印（下一页恰好也在映射里），但 `write_uint()` 用栈上的
   `char buffer[12]` 就静默丢字符——屏幕上出现 `my cs = , cpl =`。
   修法是把两端都换算成页起始地址。**这个 bug 是 `paging_test.c` 的区间检查抓到的**，
   不是靠肉眼——这也是为什么自检里专门留了"整段窗口可写"和"跨页缓冲区"两条。
2. **内核栈 guard 只能防"静默改内存"，不能恢复**。32 位保护模式没有 IST，栈指针
   已经掉进 guard 页时，压中断帧本身会再触发一次异常（#DF）。它把"栈长进内核数据"的
   静默故障变成一次可见的异常，这已经比 M1 好，但别指望它能打印出漂亮的现场；
   真正的做法是每进程独立内核栈 + 更大的预留（M4）。
3. **`CR3` 里的表地址必须自己保证对齐**。硬件不会替你检查——低 12 位是标志位，
   错位只会表现为开机即三重故障。所以这条断言放在构建期，而不是运行期。
4. 计划里的"`invlpg` 清 TLB"没写：页表搭好之后一次都没改过，`mov cr3` 自己就把
   TLB 冲干净了。等 M4 有按需映射（改页表项）时再加。

**目标**：把"信任程序"变成"不信任程序"。

**设计**

- 页目录 + 页表放 `.bss`，4 KiB 对齐。映射策略（保持恒等映射，简化实现）：

| 虚拟地址 | 物理 | 权限 | 用途 |
|----------|------|------|------|
| `0x00000000`–`0x00100000` | 同 | 监督者 | 内核镜像（结束于 `0x1743C`）、内核栈 `0x90000`、VGA `0xB8000`、boot_info |
| `0x00400000`–`0x00480000` | 同 | 用户 RW | 程序镜像窗口 |
| `0x007F0000`–`0x00800000` | 同 | 用户 RW | 用户栈 |
| 其余 | — | 不映射 | 访问即 `#PF` |

- **guard page**：用户栈下界以下一页不映射；内核栈下界（`KERNEL_STACK_GUARD = 0x84000`）
  再留一页不映射，把内核栈限制在约 48 KiB 并让溢出变成 `#PF` 而不是静默踩内存。
- `CR0.PG=1`，随后 `invlpg`/重载 CR3 清 TLB。
- `#PF` 处理器：打印 `CR2` 与错误码位（P/W/U/RSVD/ID）；CPL=3 时终止程序
  （退出码 `-(14+1)`），CPL=0 时停机。
- `syscall.c` 的 `user_buffer_ok` 升级为查页表 + 检查 U 位（比范围检查更硬）。

**验收**

1. 用户程序写 `0x9000` → `#PF`，程序以 `status -15` 终止，shell 存活（对比 M1 的"能写进去"）；
2. 用户栈溢出 → `#PF` 且报出 `CR2`；
3. 程序访问 `0x480000` 以上 → `#PF`；
4. 全部既有回归在两套盘上都过；`mem`/`info` 仍正常（证明恒等映射没漏）。

---

### 阶段 7 — M3 定时器与时间片（2–3 天）✅ 已完成

**实现结果**：

- `kernel/core/time.c` 一个文件装下三件事：PIT 通道 0 的编程、节拍计数、时间片判定。
  100 Hz 对应除数 11932（实际 100.0005 Hz），命令字 `0x34`（通道 0 | 先低后高 |
  模式 2 速率发生器 | 二进制）。
- 时间片从进入 ring 3 起算 1000 ms。`time_slice_start()` 在 `program_run()` 里、
  `user_enter()` 之前调用，`time_slice_stop()` 在它返回之后——所以程序无论是自己
  `sys_exit`、被异常杀掉、还是被时间片掐掉，走的都是同一条返回路径。
- **只统计 ring 3 里的节拍**：IRQ0 打断内核时（程序正在 `int 0x80` 里）直接跳过，
  不会在系统调用中途剪掉内核栈。对死循环程序两种算法没有区别；对一直做系统调用的
  程序，宁可多给一点时间。这个选择写进了 `time.h` 的注释。
- **到点必须在 `user_exit()` 之前自己发 EOI**：`user_exit()` 是直接 `ret` 回
  `program_run` 的，不会返回到 `isr_dispatch()` 里那句 `pic_irq_ack()`。漏了它，
  IRQ0 永远压在"服务中"状态，而且故障是静默的——键盘（IRQ1）照常可用，只有时间
  不再前进。这是本阶段唯一一处容易出静默故障的地方。
- 退出码 `PROGRAM_STATUS_TIMEOUT = -100`（`program.h`），shell 打印
  `program exited with status -100 (time slice exhausted)`，和"程序自己退出"
  `0` / "#GP 被杀" `-14` / "#PF 被杀" `-15` 互不冲突。
- `time_init()` 写完之后把通道 0 的计数器**读回来**（锁存命令 `0x00` 再读两字节），
  值必须落在 `1..11932`，否则自检行变红——和字形上传"寄存器还原对了才算成功"同一个
  思路：只验证"写了端口"是不够的。
- 启动顺序里 timer 排在 `sti` 之前：中断此刻还关着，所以"挂上 IRQ0"与"时间开始走"
  是两件事——前者由自检行证明，后者由 `run spin.bin` 端到端证明。
- 新增示例程序 `programs/spin.c`（死循环且**不做系统调用**，让时间片统计的是纯用户
  态时间）。回归 76 → **79 项**，两套盘各跑一遍全过。
- 计划里的 `sleep(ms)` 没做：现在没有消费者（shell 的等待是键盘队列 + `hlt`），
  加一条只有演示价值的命令只会把 `help` 挤出屏幕。

**目标**：`run` 一个死循环程序不再挂死整机。

**设计**

- PIT 通道 0，100 Hz（除数 11932），IDT `0x20` 处理 `ticks++`。
- 时间片：进入 ring 3 时记 `slice_deadline = ticks + N`（N≈100，即 1 秒）；
  每次 tick 检查，超时则 `user_exit(PROGRAM_STATUS_TIMEOUT)`（新增状态码，例如 `-100`）。
- `sleep(ms)` 内部命令（busy-wait 换成 `hlt` 循环）。
- 这一阶段**不做**上下文切换——只做"超时终止"，就已经消灭了"挂死"这一类问题；
  真正的调度留给阶段 8。

**验收**：`run spin.bin`（`for(;;);`）1 秒内被终止并返回 shell；
`run hello.bin` 不受影响；键盘在程序运行期间仍响应（队列里能收到字符）。

---

### 阶段 8 — M4 进程与阻塞 IO（3–4 天）✅ 已完成（文件 IO 除外）

**实现结果**：

- **进程表 8 项**（`kernel/proc/proc.c`）：pid 0 是内核线程（shell 自己，栈是引导栈
  0x90000），pid 1–7 是用户进程，每个有 4 KiB 内核栈（静态数组在 `.bss`，
  8 × 4 KiB = 32 KiB）。PCB 里有 state/esp/stack_top/status/cpu_ticks/budget/slice/name。
- **`switch_to` 只保存 esp + eflags + ebx/esi/edi/ebp**（`kernel/arch/switch.asm`）。
  ring 3 的现场本来就在进程自己的内核栈上（中断帧 + pushad），所以"换 esp"就是
  "换线程"；`ret` 回到 `isr_common` 的 popad/iretd 就把现场恢复了。新进程第一次
  执行走 `proc_bootstrap`：栈布局是手工摆的，`ret` 落在那里再 `iretd` 进 ring 3。
- **三种切走**：时间片（IRQ0 每 10 拍 = 100 ms 轮转）、主动阻塞（pid 0 等键盘 /
  等子进程）、进程结束（`sys_exit`/异常/预算/kill）。前两种 current 变 READY，
  最后一种变 EXITED 僵尸，等 `reap` 回收。
- **两级节奏**：轮转时间片 100 ms；前台程序（`run`）另有 1 秒**累计** CPU 预算
  （`PROC_FOREGROUND_TICKS = 100` 拍），超了就以 `-100` 终止。预算是累计的，不会
  被"切出去又切回来"重置——否则两个死循环互相轮转就永远死不了。后台（`spawn`）
  没有预算，靠 `kill` 收掉。
- **EOI 顺序**：计时器处理函数只做标记（`proc_tick`），真正的切换在
  `isr_dispatch()` 的 `pic_irq_ack()` **之后**（`proc_resched`）。这样既不需要
  在定时器里重复发 EOI，也不会出现"切走之后 EOI 没发"的静默故障。
- **TSS.esp0 每次切换都更新**（`gdt_set_kernel_stack`），否则 A 程序的中断帧会压
  在 B 程序的栈上。
- **空闲即让出**：`keyboard_getc()` 的等待循环是系统唯一的空闲点，它在 `hlt` 之前
  调 `proc_idle()`——有可运行的用户进程就把 CPU 借给它。所以"shell 在等输入"与
  "后台程序在跑"能同时成立，不需要额外的 idle 线程。
- shell 新增 `spawn`（后台）、`ps`（pid/状态/节拍/退出码/名字）、`kill`、
  `reap`（回收僵尸）。`help` 命令表涨到 23 条，因此也改成分页（每页 20 行）。
- **删掉了 `kernel/arch/usermode.asm`**（`user_enter`/`user_exit` 的"嵌套调用"
  模型），它的两课（`eflags` 要跟着上下文、被调用者保存寄存器要备份）搬进了
  `switch_to`。
- 回归 79 → **93 项**，两套盘各跑一遍全过。

三处与计划的偏差，都是"计划写在纸上时没想到"的：

1. **`wait` 改名 `reap` 且不阻塞**。没有 Ctrl+C，阻塞式 `wait` 会被一个死循环
   子进程永久卡住、连 `kill` 都敲不进去。所以命令是非阻塞回收，阻塞等待只发生在
   `run` 内部（它自己知道在等哪个 pid）。
2. **没有每进程地址空间**。分页是单张静态表、没有物理页分配器，`0x400000` 那
   512 KiB 窗口只有一份。`proc_spawn()` 因此拒绝加载与存活进程**不同**的文件。
   → **M4b 补上了**，见下面"### 阶段 8b"。
3. **文件相关的系统调用没做**（`SYS_READ`/`OPEN`/`CLOSE`/`BRK`）。它们和"程序
   怎么拿到参数、怎么用库"绑在一起，跟 M5 的 crt0 + libc 一起做更合理。所以
   "一个程序读 `/docs/readme.txt` 并打印"这条验收**没有达成**。

### 阶段 8b — M4b：每进程地址空间与文件调用 ✅ 已完成

M4 留下的最大窟窿是"所有进程共用一个 512 KiB 窗口"，M4b 把它补上。两件事：

**1. 物理页框分配器 + 每进程地址空间**

- `kernel/mm/frame.c`：位图，768 个 4 KiB 页框，范围 **1--4 MiB**。下界是内核
  镜像、VGA、内核栈；上界是恒等映射窗口的尽头（页目录 0 号项只覆盖 0--4 MiB）。
  范围用 E820 核对，不假设"1 MiB 以上都是 RAM"。
- 每进程：一张页目录 + 一张用户页表（都来自页框池）+ 按 `image_bytes` 分配的镜像页
  + 16 页用户栈。页目录的 0 号项在所有人那里都指向同一张内核页表。
- **加载时切 CR3**：`paging_activate(child)` → `fs_read` 写 `0x400000` → 落进子进程
  自己的页框 → `paging_activate(kernel)`。内核区在所有空间里都映射，所以切换期间
  中断照常、内核照常跑。
- 调度时 `sched_activate()` 里换 CR3（与 `TSS.esp0` 一起换）；回收时
  `paging_destroy_user_space()` 遍历用户页表把页框全还回去。
- 副作用：程序窗口里只映射文件真正占用的页，**跑到自己镜像之外立刻 #PF**
  （以前整段 512 KiB 都映射着，越界只是读到零）。

**2. 文件系统调用**

- `SYS_OPEN`(3) / `SYS_READ`(4) / `SYS_CLOSE`(5)，每个进程 4 个 fd；fd 里只有
  路径、偏移、大小，内核不缓存文件内容，每次读走 `fs_read_at()`。
- `SYS_READ` 是内核**写**用户内存，所以缓冲区要 `need_write = 1`；路径字符串逐字符
  查页表，必须在内核缓冲装满前遇到 `\0`。
- `programs/cat.c` 是第一个读文件的程序——也正是 M4 欠下的那条验收。

**验证**：`paging` 自检涨到 26 条（内核地图 + 现造一个用户空间逐条探针、再销毁并
断言页框一个不少地回来）；`ps` 多了页框数列、`info` 多了内存行；两个**不同**的程序
可以同时活着（M4 时代会被拒）；`reap` 之后页框回到 0。回归 93 → **95 项**，两套盘
各跑一遍全过。

**目标**：多进程、`exec`/`wait`、程序能读文件。

**设计**

- PCB 表（最多 8 个）：`pid`、状态、每进程 4 KiB 内核栈、保存的寄存器现场、
  退出码、父进程。
- `switch_to`（`kernel/arch/switch.asm`）：保存/恢复 `esp`、`eip`、通用寄存器、eflags。
- 系统调用扩充：`SYS_READ`、`SYS_OPEN`/`SYS_CLOSE`（进程内文件表）、`SYS_WAIT`、`SYS_BRK`。
- shell：`spawn <file>`（后台）、`ps`、`wait`。
- 并发原语：先加"关中断临界区"（`spinlock` 单核版），够用到 M5。

**验收**：`spawn hello.bin` 后立刻能输入命令；`ps` 列出两个进程；`wait` 回收退出码；
一个程序读 `/docs/readme.txt` 并打印。

---

### 阶段 9 — M5 程序运行环境（PE32 加载器 + 最小 libc，3–4 天）✅ 已完成

**实现结果（M5a-1：PE 加载器）**：

- `kernel/core/loader.c` 换成 PE32 加载器：读头（`fs_read_at` 到 1 KiB 的静态缓冲）→
  校验 `MZ` / `PE\0\0` / machine 0x14c / 可选头魔数 0x10B /
  `IMAGE_FILE_EXECUTABLE_IMAGE` → `ImageBase == PROGRAM_BASE` → `SizeOfImage <= 512 KiB`
  → 逐节区 `fs_read_at(RawPtr → ImageBase+VA, min(RawSize, VirtualSize))`，整个
  镜像先清零，所以节区间隙与 bss 都是零。
- 入口来自 `AddressOfEntryPoint`：`proc_spawn()` 把 `eip` 填成它（原来是写死
  `PROGRAM_BASE`）。**`program_entry` 不再必须是第一个函数**。
- 链接改成 `--image-base=0x400000`：`ImageBase` 就是窗口起点，第一个节区落在
  `0x401000`。`objcopy --set-section-flags .bss` 与 `-O binary` 两步删掉——链接
  产物本身就是程序文件。
- 程序后缀 `.bin` → `.exe`（`build/programs/*.exe`），`check_layout.py program`
  改成解析 PE：断言 ImageBase、`SizeOfImage`、入口落在 CODE 节区、每个节区的数据
  都在文件范围内。磁盘上同时存在新旧 `.bin` 会被一起拷贝，迁移时记得清一下
  `build/programs/*.bin`。
- 体积：`hello.exe` 5934 字节（原 `hello.bin` 12344），其余 5234 字节——省掉的是
  4 KiB 对齐的补零。
- 新增一条回归：写一个 3 字节的 `bad.exe` 再 `run`，必须回 `not a PE image` 且
  内核存活（这正是[早期基线 §1.3](00-early-baseline.md)里"3 字节文件把机器跑飞"那条洞）。
- `smoke_test.ps1` 新增 `-Only <tag,...>`：只跑受影响的用例，十几秒；完整矩阵
  （两套盘、含 fill）只在阶段收尾跑。

**实现结果（M5a-2：程序侧运行环境）**：

- `userlib/`：`crt0.asm`（入口桩：argc/argv → `main` → `sys_exit(返回值)`）、
  `printf.c`（`%d %u %x %c %s %p` + 0 填充，底层只有 `sys_write`）、`string.c`、
  `malloc.c`（bump 分配器）、`init.c`（空的 `__main`）。每个程序都链这一套。
- 程序全部改成 `int main(...)`；`hello.c` 顺便变成 argv / printf / malloc 的示例。
- **argv 摆到用户栈**：`proc_spawn()` 在子进程的地址空间里写
  `[argc][argv…][NULL]` + 字符串。字符串必须放在指针数组**之上**——放到下面会被
  程序自己的第一个栈帧踩掉（第一版就这样，argv 全是空串）。
- **`SYS_BRK` + 堆**：从 `0x480000` 起（镜像窗口之后、用户栈之前），上限 512 KiB，
  按需从页框池分配并映射；`malloc` 建在它上面，`free` 是空操作。
- **一个只有断言能抓到的漏**：`proc_run_file()` 收尾时只把槽位置成 `PROC_FREE`，
  没走 `paging_destroy_user_space()`——`run` 出去的程序每跑一次漏 48 个页框
  （镜像 6 + 栈 16 + 表 2 + 堆 24）。修法是把"归还槽位"收成一个 `release_slot()`，
  `reap_zombies` 与 `proc_run_file` 都走它；新增 `frames_clean` 断言（回收后
  `info` 必须显示 `0 of 768 frames used`）盯着这件事。
- 一个工具链的小坑：PE 目标的 GCC 会给 `main` 插 `call __main`，freestanding 下
  没有那个运行时，链接会报 undefined reference——`userlib/init.c` 给个空桩。
- `smoke_test.ps1` 的匹配从 `-like` 换成字面子串（`IndexOf`）：`-like` 把 `[ ]`
  当通配符，`argv[1] = alpha` 这种期望永远匹配不上。
- 回归 98 → 103 项。

**为什么不是 ELF**：原计划是 ELF32，硬前置是交叉工具链（`i686-elf-gcc` 或
`clang --target=i686-elf`），而这台机器上两样都没有，Windows 下装它们很痛苦。
而这个环境的工具链（MinGW `ld`）**本来就在产 PE32 可执行文件**——现在的
`build/obj/programs/hello.elf` 就是一个合法的 PE，只是被 `objcopy -O binary`
压扁成了平铺二进制。所以 M5 改成**直接加载 PE**：零新依赖，还白拿三件事。

实测的 PE 结构（`hello.elf`，5934 字节）：

```
MZ, e_lfanew=0x80, "PE\0\0", machine 0x14c, 4 节区, optsz 0xE0
ImageBase=0x003FF000  SectionAlign=0x1000  FileAlign=0x200
SizeOfImage=0x5000    SizeOfHeaders=0x400  EntryRVA=0x1000 -> 0x00400000
  .text va 0x1000 rawsize 0x400   .rdata va 0x2000 rawsize 0x200
  .idata va 0x3000 rawsize 0x200  .reloc va 0x4000 rawsize 0x200
```

**设计**

1. **PE 加载器**（`kernel/core/loader.c` 的前端）：
   - 读头（`fs_read_at`）→ 校验 `MZ`、`PE\0\0`、`machine==0x14c`、`magic==0x10b`、
     `ImageBase == PROGRAM_BASE`、`SizeOfImage <= 512 KiB`；
   - 逐节区 `fs_read_at(RawPtr → ImageBase+VA, RawSize)`，再补
     `VirtualSize - RawSize` 的零（bss 由 `VirtualSize` 表达，不再需要 objcopy 物化）；
   - 校验每个节区的落点都在窗口内、`RawPtr+RawSize` 不越过文件长度；
   - 重定位不做（固定基址加载，`.reloc` 原样忽略）。
2. **链接改 `--image-base=0x400000`**（现在是 `0x3FF000` 的 hack），于是
   `ImageBase == PROGRAM_BASE`，第一个节区落在 `0x401000`。
   **入口由 `AddressOfEntryPoint` 决定**，`program_entry` 不再必须是第一个函数，
   `-fno-toplevel-reorder` 可以删掉。
3. **程序后缀 `.bin` → `.exe`**；删掉 `objcopy --set-section-flags .bss` 与
   `-O binary` 两步；`check_layout.py program` 改成解析 PE。
4. `crt0`（`kernel/arch/crt0.asm` 或 `programs/crt0.asm`）：`_start`（PE 入口）→
   从用户栈取 `argc/argv` → 调 `main` → `sys_exit(返回值)`。
5. **内核把 `argv` 摆到用户栈**：`proc_spawn()` 在栈顶写 argc、argv 指针数组和
   字符串；`run`/`spawn` 接受参数（`run cat.exe docs/readme.txt`）。
6. **最小 libc**（`userlib/`）：`printf`（格式化解耦自内核 `kprintf`）、
   `string.h`、`malloc`（基于新的 `SYS_BRK`）。
7. `SYS_BRK`：进程内堆，起始地址放在镜像窗口之后（如 `0x500000`），按需分配页框。

**验收**：`run hello.exe` 与现有的平铺二进制示例并存（或全部迁过去）；
程序能写 `int main(int argc, char **argv)` 并返回退出码；
`run cat.exe docs/readme.txt` 打印任意文件；`malloc` 能分配 >64 KiB 并读写校验；
`run` 一个乱写的文件被拒（`not a PE image`），机器不死。

---
