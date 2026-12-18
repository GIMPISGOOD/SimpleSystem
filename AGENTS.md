# AGENTS.md — 给 agent 的工作手册

这个文件是**入口**。目标是让一次会话不必通读整个仓库：先读这里，再只读你要改的
那个模块和它的头文件。文档里的"事实"都写在代码/构建脚本里，不要凭印象。

## 1. 这是什么

x86-32 玩具内核（freestanding C + NASM，无 libc/运行时）：两阶段 El Torito 引导 →
保护模式 → GDT/TSS(ring 3) → IDT/8259A → 自己的 FAT16/FAT32 驱动（ATA PIO）→
VGA 文本控制台（启动时上传 8×16 字形）→ 页表与 guard page → `int 0x80` 用户态。
当前进度：**阶段 0–27 与 28a 全部完成**（引导/FS/字体/命令/分页/进程/PE32、时间片、
每进程地址空间、libc、高内存与按需分页、文件流/管道/stdin/RTC、VBE 显示后端、
fsck 卷一致性与磁盘等待、`/BIN` 程序目录 + shell PATH、libc 补全、ABI 与运行库
基座、VMA/匿名 mmap/COW 与用户地址空间、文件对象/fd/目录/cwd）。下一步由用户排
（V2 规划阶段 28b 起见 `docs/roadmap/08-v2-plan.md`）；
路线图索引见 `docs/ROADMAP.md`，正文按阶段拆在 `docs/roadmap/`；设计散文按主题拆在
`docs/design/`（清单见下）。

## 0. 交接摘要（新会话先读这一段）

- **已完成**：阶段 0–9（引导/FS/字体/命令/分页/进程/PE32）、阶段 11 整洁性还债、
  阶段 12–15 libc A1–A3、阶段 16（malloc free list + 错误码分段）、阶段 17–19
  （M7 高内存窗口、M7.5 终端回看、B2 按需分页）、阶段 20–21（C1 文件流、D1 管道、
  D2 stdin）、阶段 22–23（F1 VBE、G1 卷一致性 + 磁盘等待）、阶段 24（`/BIN`
  只读程序目录、shell PATH 与隐式执行）、阶段 25（用户侧 libc 补全：stdio/
  time/math/signal + 新系统调用 seek/delete/rename/time/ticks）、阶段 26（ABI 与
  运行库基座：标准头入口、正 errno 边界转换、setjmp/longjmp、assert、64 位运行时
  辅助函数）、阶段 27（VMA、匿名 mmap/mprotect/munmap、COW 页、用户地址空间扩到
  `0x400000`–`0x80000000`、页框引用计数）、阶段 28a（引用计数文件对象、fd 扩到
  16 个、dup/dup2/fcntl/stat/fstat/getdents、每进程 cwd 与子进程继承、等待队列）。
- **最近一次验证**：阶段 28a 按用户要求只跑受影响用例（FAT32 6+25 项、FAT16 19 项
  目标子集全过），主机单测 277 条通过；阶段 26 收尾时全量 182/182。新矩阵共
  194 项（`-Fast` 182），全量留到大阶段收尾再跑（用户明确要求不要在每阶段末尾
  跑全量）。
- **下一步**：由用户定。阶段 28a 已完成并提交；V2 下一阶段 28b 是旁路权限元数据
  与进程凭证（详见 `docs/roadmap/08-v2-plan.md`）。
- **工具链习惯**：日常 `-Only`（**精确 tag，不支持通配符**；有状态依赖要把前置
  用例连在一起）；回归 `-Fast`；全量只在大阶段收尾跑一次。
- **布局/字符镜像教训（2026-12-15）**：字符镜像不再占固定地址保留区，而是普通
  `.bss` 符号 `g_display_mirror`；测试脚本从 `build/layout.json` 读地址，内核和
  脚本都不能写死地址。固定保留区曾被 `.bss` 长进来，滚屏写坏 `tick_count`，
  `scroll_live` 卡死——新地址/新保留区一定进符号表或布局产物并加构建期断言。
  细节见 §4 和 §6 第 21 条。
- **计划/设计/每阶段的"实现结果"**：`docs/ROADMAP.md` 是路线图索引，阶段正文按文件
  拆在 `docs/roadmap/`（00/03 是历史快照，不代表现状；当前事实看本文件/README/design）
- **设计散文（按主题拆开）**：`docs/design/*.md`，13 篇（01 文件系统、02 字体、
  03 用户态与系统调用、04 分页、05 调度、06 进程、07 PE32、08 终端、09 大内存、
  10 userlib、11 显示、12 设计决定、13 测试）。想知道"为什么这样做、踩过什么"
  时读一篇，不必通读 `README.md`。
- **门面**：`README.md`（是什么、怎么跑、兼容性表、命令表、文档索引）
- **功能与设计决定的说明**：上面的 design 篇（`README.md` 只保留摘要与链接）
- **盘上的用户文档**：`fsroot/DOCS/{README,NOTES,HELLO}.TXT`（ASCII，会打进镜像）
- **截图**：`docs/screenshots/`（一张一个主题，`README.md` 里有索引）。临时截图工具是
  `build/shot.ps1`（gitignored，`-Command "cmd1;cmd2" -Raw "up,pgup" -Out x.png`），
  出的是 PPM，要用 Pillow 转 PNG；整理好的图再拷进 `docs/screenshots/`。

## 2. 命令（照抄，别猜）

```powershell
mingw32-make -j8                # 增量构建，全量约 2 秒；会自动跑 lint 与所有断言
mingw32-make clean              # 删 build/。**永远不要加 -j**（clean 与 all 并行会互删）
mingw32-make run                # 构建 + QEMU 启动（FAT32 盘）
mingw32-make run16              # 同上，FAT16 旧盘
mingw32-make font               # 重新生成 kernel/drivers/font_8x16.c（需要本机 TTF）
mingw32-make unit               # 主机侧单元测试（277 条，< 1 秒；也在 all 里）

# 回归（必须用 powershell.exe 5.1 跑一次，见 §6 的 BOM 坑）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools/smoke_test.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\smoke_test.ps1 -Disk build\disk16.img
powershell.exe ... -SkipFill    # 跳过满盘测试，快一半
powershell.exe ... -Mode text   # 同上矩阵，但用没有 dispi 的卡起 QEMU（文本后端）

qemu 在 C:\Program Files\qemu\qemu-system-i386.exe（不在 PATH）
7z   在 C:\Program Files\7-Zip\7z.exe
```

一次完整验证 = 构建绿 + 两套盘各跑一遍回归。**但不要每改一处就跑全量**：一轮
五分钟左右，用户明确说过太贵。三层粒度，按需选：

| 场景                           | 命令                | 耗时              |
| ------------------------------ | ------------------- | ----------------- |
| 改一处、只碰一条命令           | `-Only "tag,..."` | 十几秒            |
| 日常回归（跳过开机横幅与满盘） | `-Fast`           | ~5 分钟（182 项） |
| 大阶段收尾（全量）             | 不加参数            | ~6 分钟（194 项） |

`-Fast` = 跳过 `boot*`（开机横幅每次开机都一样）+ 满盘测试（`-SkipFill`）。
`-Skip "tag,*pattern"` 可以显式排除任意 tag（支持 `*`）。

**全量的触发条件只有两个**：一个提交系列结束（阶段收尾），或动了引导/分页/FS
核心这类"错了就全线红"的东西。**不要每完成一个小节就跑一次全量**——用户为此
专门提过一次。反过来，`-Only` 跑挂了先看是不是过滤掉了前置用例（有状态依赖的
用例 `input=$null`，靠上一条把 pager 停住），那是假阳性，不是回归。

日常用 `-Only` 只跑受影响的那几条（十几秒）：

```powershell
powershell.exe ... -File tools\smoke_test.ps1 -Only "run,run_ring3,paging_pass" -SkipFill
```

`-Only` 按 tag **精确**过滤（不支持通配符），tag 见脚本里的 `$cases`。有状态依赖的
用例（`cd`/`pwd`、目录操作、`ed_create`→`ed_wc`、进程回收）要连着一块跑。完整矩阵
（两套盘、含 fill）只在大阶段收尾跑一次；阶段内只跑受影响用例。

`smoke_test.ps1` 自己解析镜像的分区表与 BPB 判断变体，同一份用例跑两套盘。
`-Mode text|vbe` 选显示后端：`vbe` = `-vga std`（有 dispi，内核切 1024x768 像素模式），
`text` = `-vga cirrus`（没有 dispi，内核留在 80x25）。用例 `boot_mode` 按模式断言
`display: text` / `display: framebuffer`，其余用例两种模式通用——读屏走的是
`g_display_mirror` 的字符网格镜像（地址由 `build/layout.json` 提供），与后端无关。
改过 `display.c` / `console.c` 就两种模式各跑一遍。

## 3. 完成的定义（每个改动都要过）

1. `mingw32-make -j8` 零警告（`-Wall -Wextra`），所有构建期断言通过；
2. 两套盘回归全过，**不删旧用例**；改行为才改期望值，并在提交信息里说明；
3. 文档三处一起更新：`README.md`、`docs/roadmap/`（在对应阶段文件补"实现结果"）、
   `fsroot/DOCS/*.TXT`（如果盘上行为变了）；
4. 新坑写进代码注释与对应阶段的 `docs/roadmap/` 文件——这个仓库的价值一半在"踩过什么坑"。

## 4. 内存与地址（改之前先看这张表）

```
0x00400/0x04000  BIOS 数据区 / boot_info     0x05000 E820 表
0x07C00 stage1   0x07E00 stage2              0x09000 内核镜像（.text 起点，含 .bss）
0x84000 内核栈 guard（不映射）               0x85000-0x90000 内核栈 44 KiB
0xB8000 VGA 文本缓冲                         0xA0000 字形 plane 2 窗口
0x100000-0x400000 低页框池（恒等映射，页表只能住这）
0xF0000000-0xF0400000 高内存窗口（1024 槽，临时映射任意页框）
0x400000 程序镜像（每进程 ≤512 KiB）         0x480000-0x7FFEF000 堆+匿名 mmap 区（VMA）
0x7FFEF000 用户栈 guard（不映射）            0x7FFF0000-0x80000000 用户栈
0x80000000-0xF0000000 用户区外（不映射）
```

（pid 0 的页目录与内核页表在 `.bss` 里，地址每次构建都可能变——看构建输出的
`page tables:` 那行，别把地址写进代码。用户页表不在这里：它们来自页框池。）

- 中断线：IRQ0 = PIT 100 Hz 节拍（`kernel/core/time.c` → `proc_tick`），IRQ1 = 键盘。
  其余 14 条仍然屏蔽；`PIC_IRQ_BASE` 是 0x20。
- 进程：pid 0 = 内核线程（shell，栈是 0x90000 引导栈），pid 1–15 = 用户进程，各有
  4 KiB 内核栈（`.bss`）。切换 = `switch_to(&old->esp, new->esp)` +
  `gdt_set_kernel_stack` + `paging_activate`（`kernel/proc/proc.c` 的 `sched_activate`）。
  100 ms 轮转；`run` 有 1 s 累计 CPU 预算（退出码 -100），`spawn` 没有。
- 地址空间：内核区 0–4 MiB 在**所有**空间里恒等映射且共用一张内核页表；用户区
  `0x400000`–`0x80000000` 是每进程的（页目录项 1–511，按需从低池分配/释放用户页表）。
  pid 0 的空间里用户区是空的——`paging` 自检的第一条断言。
- **VMA（阶段 27）**：`kernel/include/vma.h` + `kernel/mm/vma.c`，每进程按 start 排序的
  `[start,end)` 区间（IMAGE/STACK/HEAP/ANON，页对齐、不重叠）；节点来自页框支撑的
  32 字节对象池（每张低池页 127 个），**不进 `.bss`**。堆 `SYS_BRK` 从 0x480000 起可
  长到 guard 之下；匿名 mmap 自顶向下在 0x480000–0x7FFEF000 找洞，PTE 以
  `PAGE_SOFT_RESERVED` 预留、触碰时 `#PF` 兑现；`mprotect`/`munmap` 只作用于 ANON VMA。
- **COW 与页框引用计数（阶段 27）**：`frame.c` 在低池预留 16 个页框做 16 位引用计数表；
  `frame_get()` 增引用、`frame_free()` 减到 0 才还池。`PAGE_SOFT_COW`（bit 10）标记
  present+user+只读的共享页，写 `#PF` 时 `paging_cow_break()` 复制新页再开写。
  `paging_user_range_ok()` 对 COW 页按可写放行（内核写它会走 `#PF` 复制路径）。
- 内核 `.bss` 离 guard 很紧（阶段 27 构建只剩 ~7.5 KiB；阶段 28a 缩 fd 表后约
  31 KiB）：新的大表/测试数组不要静态放进 `.bss`，用页框 slab/低池页或堆；
  `check_layout.py` 要求至少 4 KiB 余量。
- **文件对象与 fd（阶段 28a）**：`kernel/include/file.h` + `kernel/proc/file.c`，
  `file_obj_t` 来自低池页框（`file_create/file_get/file_put`），引用计数；
  `proc_file_t` 是 `{file_obj_t *obj; uint32_t flags;}`，`PROC_MAX_FDS=16`；
  普通文件/目录共用对象，dup/dup2 共享偏移；管道仍用管道表并接到 `pipe_in/out`。
  `proc_dir.c` 负责词法路径归一化、每进程 `cwd`（低池一页，NULL=`/`）与
  stat/fstat；`proc_spawn` 接收 shell 传下的 cwd。
- **等待队列（阶段 28a）**：`kernel/include/wait.h`，实现 `waitq_init/wake_all/
  wake_one/sleep` 在 `proc.c`；进程 `waiting/wait_ticks/wait_timedout`，
  `proc_tick` 扫超时；管道读写等待 1000 拍超时，旧轮询兜底保留。
- 物理页框池：`kernel/mm/frame.c`，**E820 里所有 1 MiB 以上的可用内存**（上限
  256 MiB）。QEMU 默认 128 MiB 时约 32480 个页框。`info` 显示用量，`ps` 显示每
  进程占多少页框。
- **页表/页目录必须从低池拿**（`frame_alloc_low()`，只扫 1–4 MiB）：内核靠恒等
  映射直接读写它们。数据页（镜像/栈/堆）可以住在 4 MiB 以上，但那样**不能当指针
  用**——要 `paging_window_map(slot, frame)` 映射到 0xF0000000 的窗口再用，用完
  `paging_window_unmap(slot)`。窗口页表在 `.bss` 里，所有地址空间共用。
- 内核区是**恒等映射**；内核没有堆。用户进程的栈与堆是**按需**的（见下面的
  `PAGE_SOFT_RESERVED`），程序镜像在创建时按文件实际大小映射。
- 终端：console 两层——`shadow[25][80]`（屏幕上那 25 行）与 `history[256][80]`
  （滚出去的行）。PageUp/PageDown 翻 23 行、`Shift+↑/↓` 翻 1 行、Home/End 跳顶/回实时。
  **输出不再抢屏**：`scroll_one_line()` 里的 `keep_view_anchor()` 把 `view_offset`
  跟着推、`new_lines` 记数，状态条显示 `(+N new)`；只有键盘输入（`console_view_reset()`）
  或 End 才回实时视图。改 console 的写入路径时别绕过 shadow，否则回看会花。
- `tick <行数>` 是慢速输出源（每 ~30 ms 一行），专供 `scroll_sticky` 用例和手动演示。
- 显示：`kernel/drivers/display.c` 有两套后端（`text` 写 0xB8000 + CRTC；
  `framebuffer` 走 dispi 1024x768x32）。`console.c` 只跟"字符单元"打交道，不碰显存。
  滚屏走 `display_scroll_up()`（搬字符区，不重画字形）；像素后端的光标是
  `display_set_cursor()` 画的反色单元 + `display_tick()` 每 50 拍翻转（文本后端用
  CRTC 硬件光标）。**光标反色只画像素、不写镜像**——镜像必须永远等于"屏幕内容"，
  否则回归脚本读到的是另一回事。
  framebuffer 的 LFB **基址从 PCI 配置空间读**（class 0x0300 的 BAR0）；
  dispi 的 0x0A 索引返回的是大小不是基址。
- **字符网格镜像是 `.bss` 符号 `g_display_mirror`**（`kernel/drivers/display.c`
  定义，4000 字节；`display.h` 的 `DISPLAY_MIRROR` 指向它），两种后端都写：VBE
  模式下 0xB8000 读不回来了，回归脚本从 `build/layout.json` 读
  `display_mirror_base` 再 `pmemsave`。`check_layout.py` 断言符号存在、大小等于
  `DISPLAY_MIRROR_BYTES`、整个数组位于 `.bss` 内且末端不越过 guard。镜像地址
  每次构建可能变，不要写死；内核镜像末端距 guard 还要留至少 4 KiB 余量。
- VBE：只用 **Bochs/QEMU dispi**（IO 0x1CE/0x1CF，`kernel/drivers/vbe.c`）。
  **不要回到 BIOS 的 `int 0x10/4F0x`**：SeaBIOS 的 vgabios 在这台 QEMU 上返回的信息块
  签名是 `VSTA`、模式列表也读不出来（F1a 试过，见 `docs/roadmap/06-stages-21-25.md` 阶段 22）。
- 分页提示（`page_prompt`）遇到非翻页键会 `keyboard_ungetc()` 退回队列：预输入
  不能丢。改 pager 时别忘了这条（丢过一次：自动化里表现为命令少几个字符）。
- 内核栈只有 **44 KiB**：任何 >1 KiB 的缓冲必须放 `.bss`（`static`），不许放栈上。
  shell 的 `entries[]`、`cat` 的 `buffer[]`、`fstest` 的 `pattern_buffer` 都是这么做的。
- 卷一致性：`fsck`（`kernel/fs/fsck.c`）是**只读**检查——FAT 多副本比对、全树
  簇链（越界/循环/cross-link）、大小与链长、孤儿簇与 FSInfo 对拍。位图在 `.bss`
  静态开 16 KiB（上限 131072 簇 = 64 MiB 数据区，再大就报 too large）。`fstest leak <n>` / `fstest unleak` 专门用来给 fsck 造错并还原。
- 错误码分段（阶段 16 重排过）：文件系统 -101..-111（-111 是只读目录
  `FS_ERR_READONLY_DIR`）、系统调用 -201..-203 + -501（mmap/munmap/mprotect 参数或
  区间非法；OOM 仍是 -302）、进程 -301..-304、程序加载 -401。
  **不要再从 -1 开始编号**，新模块先要一段。
  `userlib/errors.h` 是镜像（`ULIB_ERR_*`），单测逐条对拍内核头文件，漂了会红。
- 管道（D1）：`kernel/core/pipe.c` 是对象层（4 槽 × 512 字节环，读 0 = 暂无数据、-1 = EOF、
  -2 = 无效；写 0 = 满、-1 = 无读者）。进程侧：PCB 的 `pipe_in/pipe_out`（-1 = 没有，
  **复位要显式写 -1**，0 是合法管道号）；`SYS_WRITE` 在 `pipe_out >= 0` 时改写到管道，
  `SYS_READ_IN` 从 `pipe_in` 读。阶段 28a 起空/满时先 `waitq_sleep()`（等待队列见上，
  1000 拍超时），旧 `proc_yield()` 轮询（最多 10000 次）留作兜底。shell：`run a.exe | b.exe` 建管道、两次
  `proc_spawn_piped`、`proc_wait_pid` 等两边。
- 用户进程读键盘（D2）：`SYS_READ_IN` 在 `pipe_in < 0` 时逐字符读键盘。
  `length == 1`（`getchar()`/`gets()`）由内核回显并处理退格；批量读
  （`length > 1`，如 `more`/`grep`/`wc` 读 stdin）**不回显**，否则拷贝型程序
  会再写一遍，屏幕出现双份字符 `ee`（踩过：`more` 无参数时）。批量读的退格
  也原样交给调用者处理。
  **等键时必须 `cpu_sti(); cpu_hlt(); cpu_cli();`**——系统调用跑在 IF=0 下（0x80 是
  中断门），不开中断键盘 IRQ1 永远进不来（踩过：程序卡在 "name? " 一个字符都收不到）。
  用户侧 `getchar()`/`gets()` 建在它上面。**后台进程不要读键盘**：它会把之后所有
  按键都抢过去（踩过：`spawn more.exe` 无参数 -> more 读 stdin -> 后面 15 条用例全崩）。
- 用户侧文件流：`userlib/file*.c`（`file.c` 池/打开、`file_io.c` 底层、`file_read.c`/
  `file_write.c`/`file_pos.c` 分工），`FILE` 来自 4 槽静态池（不是 malloc，
  `stdin/stdout/stderr` 是预置的静态 `FILE*`），512 字节缓冲；`fseek/rewind/ fgetpos/fsetpos` 走 `SYS_SEEK`（whence 0/1/2），`ungetc`、`setvbuf`
  （`_IOFBF/_IOLBF/_IONBF`）、`remove/rename`（`SYS_DELETE/SYS_RENAME`）、
  `tmpfile`（根目录 `TMPnnnn.TMP`，**不自动删除**）。`stdout` 行缓冲、
  `stderr` 不缓冲。
- 用户侧 libc：`userlib/` 里 **string/ctype/stdlib/format/errors/alloc/setjmp/runtime64/time\*.c 是纯函数**（不 include syscall.h），
  会被 `tools/unit_test.c` 链接进来测；`printf.c`/`malloc.c`/`file*.c`/`timesys.c` 建在
  `int 0x80` 上，只能在 QEMU 里验。写新函数时先问"能不能写成纯函数"。程序链接开了
  `-ffunction-sections` + `--gc-sections`，只把用到的函数带进 PE。
  阶段 25 补全：`time` 以 RTC 当 UTC、`time_t` 32 位（2038 后 `time()` 返回 -1），
  `math` 用 x87（无双精度库依赖，`|x|>1e9` 大参数三角没有 Payne–Hanek 归约），
  `signal` 只有同步 `raise()`（`SIG_DFL` 以 128+n 退出，异步投递不做），`crt0` 调
  `_exit(main())`（这样 `atexit` 会跑）。`process.c` 有 `atexit/getenv/system`。
  阶段 26：`userlib/errno.h` 是标准正 errno（Linux/i386 编号，`ENOTMOUNT` 兼容别名），
  内核负码仍在 `userlib/errors.h` 的 `ULIB_ERR_*`；`syscall.h` 失败时经
  `errno_set_kernel()` 转一次，`strerror()` 正负都认；标准头
  `stdio.h/stdlib.h/string.h/ctype.h/time.h/math.h/signal.h` 是 `userlib.h` 的薄入口，
  另有 `stdarg/stdint/stdbool/stddef/limits/setjmp/assert.h`；`setjmp/longjmp` 手写
  内联汇编，`runtime64.c` 补 64 位除/模/转换辅助函数（不链 libgcc）。
  阶段 27：`userlib/sys/mman.h` 提供 `PROT_*/MAP_*`，`userlib/mmap.c` 包装
  `SYS_MMAP/MUNMAP/MPROTECT`；`malloc.c` 仍以 `SYS_BRK` 堆做小块，`>=128 KiB` 走匿名
  mmap（16 字节头、魔数 `0x4D4D4150`），不再有固定 `HEAP_LIMIT`，失败由内核返回
  `ENOMEM`；`free/realloc` 按魔数/址段区分两种块。
  阶段 28a：`userlib/sys/stat.h` + `userlib/stat.c` 提供 `stat/fstat`（`struct stat`
  与内核 `sys_stat_t` 同为 6 个 uint32_t）；fd/目录/路径调用在 `syscall.h` 的
  `sys_open/dup/dup2/fcntl/stat/fstat/getdents/chdir/getcwd` 包装里；管道文件流
  仍走旧 `FILE*` 池/`SYS_READ_IN`。
- **x87 状态是每进程的**：`process_t.fpu_state[112]`，`switch.asm` 的
  `fpu_save/fpu_restore/fpu_init_state` 在 `sched_switch_to()` 里每次切换做；
  `main.c` 启动用户态前清 CR0.EM/TS、置 MP（CR0 0x80010011 → 0x80010013）。
  内核编译加 `-mno-80387`（**只能加给内核**，用户程序仍须能用 x87）；用户程序用
  x87 时自己的控制字由 math*.c 里的 x87 helper 每次进出保存/恢复（0x037F）。
- 用户程序 ABI：**PE32**，`ImageBase` 必须是 0x400000（加载器拒绝别的），入口取
  PE 头的 `AddressOfEntryPoint`；`program_entry` 不能 return，结束只能 `sys_exit()`。
  加载器在 `kernel/core/loader.c`（不实现重定位，`.reloc` 忽略）。程序侧一律链
  `userlib/`（crt0 + printf/string/malloc + 空 `__main`），写普通的
  `int main(int argc, char **argv)`，`argv` 由内核摆在用户栈上。
- **按需分页**：栈/堆的 PTE 是 `PAGE_SOFT_RESERVED`（bit9，PRESENT=0），#PF 里由
  `paging_fault_in()` 兑现。为此 `isr_handler_t` 返回 int（1 = 已处理，派发器直接
  返回、iret 重跑那条指令）；区间检查要用 `raw_entry()` 看原始 PTE，不能用
  `paging_lookup()`（它对不存在的页返回 0）。
- **0x80 是中断门**（`syscall_init()` 自检，启动打印 `int 0x80 (DPL 3, IF=0)`），
  系统调用进来时 IF=0。改成陷阱门 = 静默竞态，别做。
- **"不需要锁"的依据（G1b 之后）**：原来靠"IF 全程为 0"排除抢占；现在唯一的开
  中断点是 ATA 轮询（`ata_poll()` 里 `cpu_flags()/cpu_sti()/cpu_restore_flags()`），
  而它整段在**调度临界区**里：`proc_critical_enter()/leave()` 计数非 0 时
  `proc_tick` 只记时间、`proc_resched` 推迟、`proc_yield` 直接返回。所以磁盘
  命令期间中断照收（键盘不丢、时钟照走）但**不会切进程**。要新增"能在中断里跑
  很久"的代码，先想清楚它和这个临界区的关系，别在临界区里调用会阻塞的东西。
- 盘布局：根目录只有 `DOCS/` 与 `BIN/`；程序镜像在只读目录 `/BIN` 里（目录自身
  带只读位，往里写/建/删/改名返回 `directory is read-only`）。`Path` 搜索路径由
  `shell_search_path` 保存，默认 `/BIN`，`path` 命令可改（运行期生效、不落盘）；
  内置命令优先，其次按 PATH 找 `name` / `name.exe`，所以 `hello` 与 `run hello.exe`
  等价。命令名与路径都忽略大小写。`argv[0]` 保持用户敲的词。
- 系统调用：`int 0x80`，`eax`= 号（1 exit / 2 write / 3 open / 4 read / 5 close /
  6 brk / 7 fwrite / 8 pwrite / 9 pipe / 10 pipe_close / 11 read_in / 12 seek /
  13 delete / 14 rename / 15 time / 16 ticks / 17 mmap / 18 munmap / 19 mprotect /
  20 stat / 21 fstat / 22 dup / 23 dup2 / 24 fcntl / 25 getdents / 26 chdir /
  27 getcwd），返回值放 `eax`；
  `SYS_OPEN` 的 flags 是 `SYS_O_RDONLY/WRONLY/RDWR/CREAT/TRUNC/APPEND`（裸 `1`
  兼容旧的"新建/清空后写"）+ `SYS_O_DIRECTORY=32`；`SYS_SEEK` 的 whence 0/1/2 =
  SET/CUR/END；`SYS_FCNTL` 命令 `SYS_F_GETFD/SETFD/GETFL/SETFL`；fd 的读写方向/
  append/偏移/大小在文件对象 `file_obj_t` 里，不再内嵌在 `proc_file_t`。
  负数错误码见 `kernel/include/syscall.h`。用户指针一律过
  `paging_user_range_ok()`（逐页查 PTE），不要写"范围检查"。

## 5. 代码约定

- **注释用中文，字符串字面量只能是 ASCII**：`tools/check_ascii.py` 每次构建都扫
  `kernel/` 与 `programs/` 的字符串（注释会被剥掉）。VGA 文本模式没有中文字形。
- **源码目录**：底层模块在 `kernel/{arch,drivers,fs,include,lib,mm}`；启动/系统调用/
  加载器/时间/管道在 `kernel/core/`；进程与 fd 在 `kernel/proc/`；shell 在
  `kernel/shell/`；启动自检（selftest/paging_test/display_test）在 `kernel/test/`。
  Makefile 用 `kernel/*.c` 与 `kernel/*/*.c` 通配编译，新增子目录会自动纳入。
- freestanding：没有 libc；`memset/memcpy/strlen` 在 `kernel/lib/string.c`。
- 不要引入 SSE（`-mno-sse -mno-mmx`）；内核还要 `-mno-80387`（用户程序可以用
  x87，见 §4 的 FPU 状态）；不要用 `-fpic`、不要变构建标志
  （PE 镜像基址的 `--image-base` 花招是布局的一部分，见 `Makefile` 顶部）。
- 文件按职责切，单文件 120–400 行；公开接口进 `kernel/include/*.h`，内部契约进
  `kernel/fs/fs_internal.h` 这类内部头。
- 命名：`模块_动作()`，状态查询 `模块_状态()`；错误返回 `int`（0 = 成功，负数 = FS/系统错误）。
- 结构体要贴硬件时用 `PACKED`，并在注释里写明"必须与 asm/硬件布局一致"。

## 6. 坑（每一条都是实际踩过的，代价以分钟计）

1. **`tools/smoke_test.ps1` 必须带 UTF-8 BOM**。用编辑器/脚本重写它会丢 BOM，
   然后 Windows PowerShell 5.1 把中文注释读成乱码并报 "Missing closing '}'"。
   编辑后检查前三字节是 `EF BB BF`（`[IO.File]::ReadAllBytes`）。
2. **`make clean` 不能和 `all` 并行**（`-j`），否则产物被自己的 clean 删掉。
3. **Makefile recipe 里的 `echo` 不能出现 `>` `<` `|`**：cmd.exe 会当成重定向/管道。
4. **VGA 字符发生器按 32 字节一个字符寻址**（plane 2 是 8 KiB），8×16 字形只占每槽
   前 16 字节；按 16 字节步长拷贝会让文本全花。
5. **页地址不能和字节地址比大小**（`>= address+length-1` 会多查一页）——区间检查
   的经典错误，改 `paging_user_range_ok()` 时别忘了两端都按页对齐。
6. **FAT 目录里第一个 `0x00` 是结束标记**：新条目不能绕到它后面去写，否则条目
   "隐身"（盘上有、`ls` 看不见）。
7. **`system.iso` 不是逐字节可复现的**（oscdimg 写时间戳）；`kernel.bin`/`boot.bin`/
   两套盘是可复现的，验证"构建没变产物"时只比这几个。
8. **QEMU 必须 `-boot order=d`**：数据盘上也有 `0x55AA`，不指定顺序 BIOS 可能先引导硬盘。
9. **`screendump` 写的是 PPM**（即使文件名是 .png），用 Pillow 转一下才能看。
10. **改 `kernel/include/paging.h` 的 `KERNEL_STACK_GUARD`** 会让 `check_layout.py`
    重新断言镜像末端；镜像长大到压住 guard 页时会构建失败——这是有意的，别放宽。
11. **新进程的内核栈布局是手工摆的**，必须和 `switch.asm` 顶部那行注释里的
    `edi esi ebx ebp | eflags | ret | eip cs eflags esp ss` 完全一致；改一处就要
    改两处。
12. **切换必须在发完 EOI 之后**（`isr_dispatch` 里的 `proc_resched`）。在 IRQ 处理
    函数里直接切走会绕过 `pic_irq_ack()`，IRQ0 永远压在服务中——而且键盘照常可用，
    故障是静默的。
13. **`TSS.esp0` 与 CR3 每次切换都要一起更新**（`sched_activate` 里
    `gdt_set_kernel_stack` + `paging_activate`），否则 A 程序的中断帧会压在 B 的栈上、
    或者两个进程看到同一份 0x400000。
14. **加载程序时要先切 CR3 再 `fs_read`**（`proc_spawn` 里那三行）：`fs_read` 的目标
    是 `0x400000`，只有切到子进程的空间它才落进子进程的页框；读完必须切回来。
15. **僵尸的地址空间在 `reap` 时释放**（`reap_zombies` 里 `paging_destroy_user_space`），
    不在 `proc_exit` 里：退出时可能正跑在它的 CR3 上，而且 `wait` 之前它的栈还要留着。
16. **4 MiB 以上的页框不能当指针用**（M7 之后池子到 256 MiB）：恒等映射只覆盖
    0–4 MiB，`memset((void *)frame, ...)` 会直接 #PF。要经 `paging_window_map()`
    映射到 0xF0000000 的窗口再读写；页目录/页表更要用 `frame_alloc_low()`，因为
    内核是拿页框号当指针写 PTE 的。
17. **分页提示会吃掉预输入**：`page_prompt()` 收到非翻页键必须 `keyboard_ungetc()`
    退回队列再结束，否则用户（和自动化）在提示期间敲的字符会消失。
18. **`int 0x10/4F00` 的 VBE 信息块在这台 QEMU 上不可信**：签名读出来是 `VSTA`，
    模式列表逐项 `4F01` 全是废值（预填 0xAA 证明 BIOS 写过了，只是字段对不上）。
    要图形模式就用 dispi 端口，别在 stage2 里跟 BIOS 猜偏移。
19. **dispi 的 `FB_BASE`（索引 0x0A）在 QEMU 上返回的是大小，不是基址**（16 MiB）。
    照着它当物理地址映射，写进去的东西全在 0x01000000 附近，屏幕上漆黑一片。
    基址只能从 PCI 配置空间读 class 0x0300 设备的 BAR0。
20. **状态条只读到字符串结尾**：`draw_status_line()` 的缓冲是 64 字节、这一行是 80 列，
    按 80 列逐个读会读到栈上的残留字节，状态条右端冒出随机字符（`strlen()` 定界）。
21. **VBE 图形模式下 0xB8000 不再是普通内存**：`pmemsave 0xb8000` 读回全 0，
    回归脚本会一条都读不到。所以字符网格镜像是普通 `.bss` 全局符号
    `g_display_mirror`（定义在 `display.c`），两种后端都写它；测试脚本从
    `build/layout.json` 读符号地址，`check_layout.py` 校验它的大小、位于 `.bss`
    内且末端不越过 guard。**不要再使用固定地址保留区，也不要把地址写死在脚本
    或头文件里**：以前镜像放在 0x80000（后迁 0x83000），内核 `.bss` 长进保留区，
    滚屏写镜像时把 `tick_count` 写成屏幕单元（`scroll_live` 卡在 `tick 40/200`）。
    布局必须来自符号表/构建产物；另外扁平镜像里的 PE `.idata/.reloc` 已被
    objcopy 剔除，镜像末端距 guard 至少留 4 KiB 余量。
22. **`dir.c` 的目录迭代器共用一份静态 `dir_buffer`**：一个 `dir_iter_t` 走到底
    之前，不能再开第二个迭代器去读同一个目录（或者一边遍历父目录一边递归进子
    目录）。fsck 第一版就是这么写的，父目录被覆盖后提前"结束"，报出 194 个不
    存在的孤儿簇。要嵌套就把子目录簇号先记下来（`FSCK_MAX_CHILDREN 32`），父
    目录走完再递归。
23. **`fsck` 的位图不能无限静态开**：`reachable[]` 按簇数开，262144 簇（32 KiB）
    就把镜像末端顶过 0x84000 的 guard page，构建期断言直接失败。上限按"64 MiB
    数据区"定成 131072 簇，超过就打印 `volume too large for the bitmap`。
24. **`SYS_READ_IN` 的 `-1` 是管道 EOF，不是错误**：`programs/grep.c` 曾把
    `count < 0` 一律当错误，`strerror(-1)` 打出 `unknown error` 并让退出码变 1。
    管道写端关闭时 `-1` 就是 EOF，要 `break`；文件读的 EOF 是 0。改读前先看
    `syscall.h` 的注释。
25. **只读目录要查父目录的 `FS_ATTR_READONLY`，不只查条目自己**：原来的 FS 只看
    被删/被改条目本身的只读位，`write /BIN/x`、`mkdir /BIN/x` 都能成功。新增
    `dir_is_readonly()` 在 `api_dir.c`，`create_entry`/删除/改名/写文件在动盘前
    调用，返回 `FS_ERR_READONLY_DIR (-111)`。新错误码记得同步 `userlib/errors.h`
    和 `tools/unit_test.c` 的逐条对拍。
26. **判断管道左段是否为空不能写 `bar == start + 1`**：隐式执行时 `start = 0`，
    `hello | grep` 的 `bar` 也是 1，合法管道会被误判成"缺左程序"。先看
    `argv[start]` 本身是不是 `"|"`。
27. **shell 内置命令查找用 `strcasecmp`**：原来 `find_command` 是 `strcmp`，
    `ECHO hi` 会答 `unknown command`，而路径与盘上的文件名都不区分大小写。

- 28. **x87 状态必须按进程保存**：`fnsave` 写 108 字节（结构体留 112），
      切换时 `fpu_save/fpu_restore`；不打开 FPU（清 CR0.EM/TS、置 MP）用户第一条
      浮点指令就 `#NM`。内核加 `-mno-80387` 防止悄悄改用户 x87 状态。
- 29. **`SYS_OPEN` 的裸 `1` 要按旧语义特判**：新 flags 里 `1` 是 `O_WRONLY`，旧
      代码靠它表示"新建/清空"，所以 `flags == SYS_O_WRONLY` 特判成
      WRONLY|CREAT|TRUNC；否则旧程序会打开失败。
- 30. **`crt0` 必须调 `_exit` 而不是直接 `int 0x80`**：`atexit` 的处理器在
      `exit()` 里跑，绕过它 `atexit` 永远不会执行。
- 31. **`tmpfile` 不会自动删除**：根目录 `TMPnnnn.TMP` 要手动 `remove`。
- 32. **`math*.c` 的大参数三角**：只做 80 位 `2π` 的 `fprem1` 归约，没有
      Payne–Hanek；`|x|>1e9` 起丢有效位。原先 1333 行的 `math.c` 已按
      基本/三角/指数/双曲、IEEE 位操作、x87 原语拆分（`math_internal.h` 放共享接口）。
- 33. **内置命令遇到 `|` 不能静默忽略剩余参数**：`cat a | wc` 以前命中内置
      `cat` 后直接返回，右半截根本没跑；现在 `shell.c` 对非 `run` 的内置命令检查
      `|`，有同名外部程序就转交 `shell_run_program()`，否则明确报错。用户态
      `cat.exe` 已改名为 `more.exe`，避免与内置 `cat` 同名：带管道用
      `more.exe file | wc`，内置 `cat` 只负责单文件分页。`wc.exe` 无文件参数时
      和 `grep.exe` 一样从 stdin/管道读（`SYS_READ_IN` 的 `-1` 是 EOF）。
- 34. **文本后端滚屏必须同时清真实 0xB8000 的底行，不能只清 `g_display_mirror`**：
      文本分支原来只把 `vga[0..keep)` 上移，没有把 `vga[keep..DISPLAY_CELLS)` 写成
      `fill_cell`。镜像是对的，所以 smoke_test（读镜像）和 `display_selftest`
      （只断言镜像）全绿；但硬件文本显存底行保留旧内容，下一次滚屏又把旧底行复制
      到上一行，屏幕最下面会反复出现重复的欢迎提示/命令行残尾。修复后要按真实
      VGA 内存（`pmemsave 0xb8000 4000`）确认，不能只看镜像。
- 35. **Makefile 的 `-include` 必须挂 userlib 的 `.d`**：原来只挂内核与程序的依赖，改
      `userlib/` 的头（`errno.h`/`userlib.h`/`syscall.h`）不重编 userlib 的 `.o`，程序
      静默链到旧语义（阶段 26 的 `libctest` 仍看到负 errno、`fopen` 失败断言挂）。
      现在是 `-include $(KERNEL_OBJ:.o=.d) $(PROG_OBJ:.o=.d) $(USERLIB_OBJ:.o=.d)`。
- 36. **`__builtin_setjmp` 不能用来做主机单测**：Windows x86_64 的 GCC 15 把它优化成
      恢复函数入口地址，`longjmp` 回去原地重进函数，无限栈溢出。`userlib/setjmp.c`
      分目标 i386 与主机 x86_64 两套手写内联汇编，改它时两边都要跑单测。
- 37. **userlib 的 `.c` 编译不带 `-Iuserlib`**（只有程序带）：`userlib/` 里的源文件
      包含自己的头要用引号形式（如 `"sys/stat.h"`）；写 `<sys/stat.h>` 会命中 MinGW
      系统头，把 `stat/fstat` 改名成 `_stat64i32`/`__fstat64i32`，程序链接时报错。
- 38. **根目录 `/` 不是 FAT 目录项**：`fs_stat("/")` 返回 NOT_FOUND，所以 `open("/",
      O_DIRECTORY)`、`stat("/")`、`chdir("/")` 要按根目录单独处理，别指望 FAT 层给出条目。
- 39. **等管道/等待队列要设超时兜底**：`waitq_sleep` 设 1000 拍超时，`proc_tick` 扫
      `wait_ticks` 摘等待位图；不设超时的话对方进程崩了（没关写端）会把读者永远挂住。

## 7. 改哪里（recipe）

| 想做的事                   | 动哪里                                                                                                                                                                                                                                                                              |
| -------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 加一条 shell 命令          | 实现在 `kernel/shell/shell_fs.c` / `kernel/shell/shell_proc.c` / `kernel/shell/shell_info.c`（按依赖选），原型加进 `kernel/shell/shell_internal.h`，命令表在 `kernel/shell/shell.c` 的 `commands[]` 加一行（含 `detail`）；`help` 表已接近一屏（20 行），别再加太多 |
| 加系统调用                 | `kernel/include/syscall.h` 加号，`kernel/core/syscall.c` 的 `syscall_dispatch()` 加 case，用户侧加 `static inline` 包装                                                                                                                                                     |
| 写主机侧单元测试           | `tools/unit_test.c`；只测**纯函数**（无全局状态、不碰磁盘）。注意它**不能** include 主机头（内核 types.h 的 32 位 `size_t` 会和 libc 冲突），自己 `extern int printf`，编译时加 `-fno-builtin`；字符串函数直接链 `userlib/string.c`（内核那份会与它符号冲突） |
| 改映射/加一段内存          | `kernel/mm/paging.c` 的 `build_tables()`；同时在 `kernel/test/paging_test.c` 的探针表里加断言，并更新本文件的 §4                                                                                                                                                             |
| 改调度 / 加进程状态        | `kernel/proc/proc.c`：`proc_tick`（每拍策略）、`sched_pick`/`sched_switch`（选择与切换）、`proc_exit`（收场）；栈布局在 `kernel/arch/switch.asm`                                                                                                                        |
| 加系统调用（文件类）       | `kernel/proc/proc_file.c` 的 fd 表（`proc_fd_open_flags/read/write/seek/close`）+ `kernel/core/syscall.c` 的 `handle_*`（用户指针要在那儿验）                                                                                                                               |
| 改地址空间布局             | `kernel/mm/paging.c`（`build_tables` / `paging_create_user_space`）+ `kernel/test/paging_test.c` 的探针表 + 本文件 §4                                                                                                                                                      |
| 改每拍要做的事             | `kernel/core/time.c` 的 `time_irq` 只加节拍，然后调 `proc_tick(regs)`                                                                                                                                                                                                         |
| 加 FAT 能力（rename/cp…） | `kernel/fs/`，公开接口走 `kernel/include/fat16.h`；`fs_finish()` 负责 `fat_sync()`                                                                                                                                                                                          |
| 加文件系统自检             | `kernel/test/selftest.c`（`fstest` 子命令），并在 README 的表格里登记                                                                                                                                                                                                           |
| 加一致性检查项             | `kernel/fs/fsck.c`（只读！），错例用 `fstest leak/unleak` 造与还原                                                                                                                                                                                                              |
| 改磁盘驱动的等待循环       | `kernel/drivers/ata.c` 的 `ata_poll()`：保存 EFLAGS → `sti` → 轮询 → 恢复；外层必须有 `proc_critical_enter/leave`                                                                                                                                                        |
| 加一个用户程序             | `programs/x.c` 写 `int main(...)`；构建自动链 `userlib/` 出 `build/programs/x.exe`，并装进盘上的只读 `/BIN`（`Makefile` 的 `--src BIN=$(PROGDIR)`）。要加参数就用 `argv`（shell 的 `run x.exe a b` 会原样传进去；`x a b` 也行——按 PATH 找）                   |
| 改 PATH / 程序搜索         | `kernel/shell/shell_path.c`（`shell_search_path`、`shell_resolve_program`、`cmd_path`）+ `kernel/shell/shell_internal.h` 的声明；`kernel/shell/shell.c` 的 `find_command`/`shell_run` 是解析顺序                                                                    |
| 改显示/图形模式            | `kernel/drivers/display.c`（两套后端）+ `kernel/include/display.h`；dispi 端口在 `vbe.c`；`console.c` 只管字符网格                                                                                                                                                          |
| 改终端（滚屏/历史/按键）   | `kernel/drivers/console.c`（shadow+history 两层）、`kernel/drivers/keyboard.c`（扩展键）、`kernel/shell/shell.c` 的 `read_line`（历史）                                                                                                                                     |
| 改盘内容                   | `fsroot/`（文档）或 `programs/`（示例程序）；`mkdisk.py` 在构建时重新生成两套盘                                                                                                                                                                                               |
| 改构建断言                 | `tools/check_layout.py`（子命令：kernel / program / boot / disk）                                                                                                                                                                                                                 |

## 8. 省 token 的读法

- 先读本文件；再看 `docs/design/` 里对应的那一篇（13 篇，清单见本文件开头的
  文档清单），最后读那个 `.c` 和它的 `.h`。**不要**为了"了解全局"把 `kernel/`
  全读一遍（`shell.c` 与 `docs/roadmap/` 里的阶段文件都很大）。
- `README.md` 已经是门面（≤300 行）：只看兼容性表、命令表和文档索引，需要细节就
  按索引跳到某一篇 design，不要指望它讲设计。
- `docs/ROADMAP.md` 只是索引；查某阶段的"实现结果/坑"时按索引跳到 `docs/roadmap/`
  对应文件，不要整个目录通读。
- 找东西用 `grep` 工具（不是 `find`/`rg` 命令行），定位到行再用 `read` 的
  `offset/limit` 读窗口，不要整文件打印。
- 验证靠 `smoke_test.ps1`，不要手工开 QEMU 猜；要截图就照 §6.9 的流程写十几行脚本。
- 改完一处就构建（2 秒）；回归放到一批改动之后跑，别每改一行跑一次 2 分钟的矩阵。

## 9. 提交约定

- 提交信息：一行 `feat|fix|refactor|docs|build(范围): 中文摘要`，正文按"做了什么 /
  为什么 / 踩了什么坑 / 怎么验证"分段，中文、每行约 76 列。
- 每个提交都要能构建、能跑、回归全绿；跨阶段的改动如果没有清晰边界，宁可合成
  一个提交并在正文里分节（比伪造三个"各自可构建"的提交诚实）。
- 不要 `git add -A` 之外的清理动作；`build/` 是产物目录，已在 `.gitignore` 里。
