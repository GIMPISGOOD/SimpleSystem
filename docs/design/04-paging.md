# 分页与内存隔离（M2）

> 这一篇讲 M2 怎样把"信任程序"换成"不信任程序"：页目录/页表怎么搭、guard page
> 为什么便宜、`paging` 自检与两个踩过的坑。要改 `kernel/mm/paging.c`、排查
> `#PF`，或理解用户地址空间时读它。

M2 把"信任程序"换成"不信任程序"。页目录 + 两张页表放在 `.bss` 里，搭好之后
一次都不改（没有按需分页、没有换出、没有堆），`CR0.PG` 一开，整张地图就生效：

| 虚拟地址 | 页数 | 权限 | 用途 |
|----------|------|------|------|
| `0x00000000`–`0x00084000` | 132 | 内核 rw | 内核镜像、字符网格镜像（`.bss` 符号 `g_display_mirror`）、`boot_info`、E820 表、引导器 |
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
被写成了编译期断言：哪天上限一改就会编不过，而不是静默映射到别处。详见
[06-processes.md](06-processes.md)。

pid 0（内核线程）的地址空间里**没有**用户窗口——`0x400000` 在它那里是空的。
`paging` 命令的头部就是证据，也是自检的第一条断言。

## ring 3 写内核地址会怎样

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

## 系统调用入口也换成了页表检查

`SYS_WRITE` 不再相信"地址落在某个范围内"这种约定，而是逐页查页表项的 P/U/W：

```c
/* M1：范围检查，只是约定 */
if (address >= PROGRAM_BASE && end <= PROGRAM_BASE + PROGRAM_MAX_BYTES) ...
/* M2：问页表本人 */
return paging_user_range_ok(address, length, /* need_write = */ 0);
```

所以 `hello.exe` 里那句 `write to kernel memory rejected: yes` 现在是同一个地址的
两层保护：程序根本写不进去（`#PF`），系统调用也不肯替它读。

## `paging` 命令：证明它真的按以为的那样映射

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

## 两个只有动手才会发现的坑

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
真正的解法是每进程独立内核栈 + 更大的预留（M4，见
[06-processes.md](06-processes.md)）。

页目录与页表的**对齐**也值得一提：`CR3` 的低 12 位是标志位，装一张错位的表只会
表现为开机即三重故障，没有任何现场可查。所以这条不放在运行期，而是放进构建期断言
（`check_layout.py`）：镜像末端不得越过 guard 页且距 guard 至少留 4 KiB 余量、
三个页表符号必须 4 KiB 对齐且互不重叠；字符镜像符号 `g_display_mirror` 必须在
`.bss` 内、大小等于 `DISPLAY_MIRROR_BYTES`。对齐断言用"故意破坏"验过——把
`aligned(4096)` 改成 16 会得到 `user_table is at 0x1D010, not 4096-byte aligned`。

## 运行时布局

> **注**：下面这张表是 README 早期的快照（页表还固定在 `.bss`、用户页表还只有一张
> 的时候）。现在 pid 0 的页目录与内核页表仍住在 `.bss`，但地址每次构建都可能变；
> 用户页表已改成每进程从页框池分配。以 AGENTS.md §4 和构建输出的 `page tables:`
> 行为准。当前构建（2026-12-15）的实际值：`kernel.bin` 覆盖到 `0x81B24`，guard 在
> `0x84000`（还剩 9436 字节）；`kernel_table@0x41000`、`page_directory@0x42000`、
> 字符镜像 `g_display_mirror@0x2FD40`。地址每次构建都可能变，以构建输出与
> `build/layout.json` 为准。

下面是 M2 时的布局快照（当时用户页表还是静态的 `0x1E000`）：

```text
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

快照时的镜像末端（含 `.bss`）是 `0x46824`，离第一个 guard 页还有 240 KiB 余量；
当前的值见上方注。

为什么内核有两块栈：`0x90000` 是 `_start` 拿到的引导栈，shell 的整条调用链都压在
它下面；TSS 的 `esp0` 指向 `.bss` 里另一块 16 KiB 的栈，用户态被中断或执行
`int 0x80` 时 CPU 从 `esp0` 开始压栈。两块不能是同一处——否则压进去的栈帧会正好
覆盖 shell 里挂起的调用帧，程序退出后回到的就是一个被写烂的现场。

`tools/check_layout.py` 会断言内核镜像末端留在 **guard 页 `0x84000`** 之下（以前是
`0x90000`；有了 guard 页之后那条线往前挪了一页，否则镜像本身会长进不映射的区域），
并且要求末端距 guard 至少 4 KiB；同时断言字符镜像符号 `g_display_mirror` 位于
`.bss`、大小等于 `DISPLAY_MIRROR_BYTES`，页目录与页表（`page_directory`、
`kernel_table`）4 KiB 对齐、互不重叠。

`0x9000` 这个地址由三处约定共同保证，`check_layout.py` 会逐一断言：

1. `boot/boot.asm` 里 `KERNEL_BASE equ 0x9000`，并把引导器补齐到 `KERNEL_BASE - 0x7C00`；
2. 链接用 `--image-base=0x8000`——PE 的首个节区落在 `base + 0x1000`，所以 `.text` 恰好是 `0x9000`；
   写成 `0x9000` 会让 `.text` 跑到 `0xA000`，所有绝对地址整体偏移 `0x1000`；
3. `kernel/arch/entry.o` 必须排在所有目标文件之前，`_start` 才会落在镜像首字节。

---

相关：高内存窗口（M7）与按需分页（B2）见 [09-memory-window.md](09-memory-window.md)；
每进程地址空间见 [06-processes.md](06-processes.md)；分页自检的完整清单见
[13-testing.md](13-testing.md)。
