# 测试与自检

> 这一篇讲端到端冒烟测试和两层内核自检（`fstest`、`paging`）怎么跑、断言为什么这样
> 拆，以及怎样用 7-Zip 独立校验镜像。要加用例、改回归脚本、判断"该跑哪一档"，
> 或想知道某条断言在防什么时读它。

`tools\smoke_test.ps1` 无头启动 QEMU，通过 monitor 的 `sendkey` 真实敲入命令，
然后直接读字符网格镜像（内核 `.bss` 符号 `g_display_mirror`，地址从
`build/layout.json` 读取）校验屏幕文字（不依赖截图）。当前全量矩阵 **194 项**
（阶段 27 新增 `mmaptest_*` 5 项，阶段 28a 新增 `fdtest_*` 6 项与 `cwd_inherit`；
全量只在大阶段收尾跑）：
文件系统读写、只读属性、目录增删、长文件名、ring 3 与系统调用、两种 `#PF`、
CPU 预算终止、页表自检、进程表与后台程序、程序读文件、字形切换、`cd`/`pwd`/`df`、
`help <cmd>`、`ls`/`cat` 分页、大文件、255 字符名、满盘、匿名 `mmap`/COW 用户测试、
dup/fd 标志/目录遍历/cwd 继承。

（VBE 像素模式成为默认后，脚本改为读内核字符网格镜像；不再写死 `0x83000` 这类
地址。`pmemsave 0xb8000` 在图形模式下读回全 0，见 [11-display.md](11-display.md)。）

还有一层**主机侧单元测试**（`make unit`，不到一秒，每次构建都跑）：路径折叠、
PE 头解析与各类畸形输入、LFN 校验和与编码往返、用户侧 libc 的字符串/字符分类/
数字解析/排序/格式化输出/错误码镜像/分配器合并、time/日期格式化、errno 正负转换、
setjmp/longjmp、64 位除/模/转换，共 277 条断言。它们覆盖的是"算错了
不会崩、只会悄悄错"的纯函数——端到端回归几分钟一轮，不适合拿来试边界。

脚本会**先自己解析镜像的分区表与 BPB**，判断这是 FAT32 还是 FAT16 盘，再据此
决定"自检行该报 FAT32 还是 FAT16"，所以同一份用例可以跑两套盘：

```powershell
.\tools\smoke_test.ps1                         # FAT32 + MBR，全量
.\tools\smoke_test.ps1 -Disk build\disk16.img  # FAT16 superfloppy，同一套用例
.\tools\smoke_test.ps1 -Fast                   # 跳过开机横幅与满盘
.\tools\smoke_test.ps1 -Only "run,run_ring3"   # 只跑受影响用例
```

`-Only` 按 **tag 精确匹配**（不支持通配符），有状态的用例必须连同前置用例一起跑
（例如 `ed_create`→`ed_wc`）；单条 `-Only` 时脚本的计数显示可能退化，以 PASS/FAIL
为准。阶段内只跑受影响子集，全量留到大阶段收尾（用户要求）。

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

（上面是 93 项时的早期输出；用例后来增长到 143 项，分页/滚动/文件流等又补了
一批，tag 与断言口径不变。）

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

`paging_fail` 断言的是 `, 0 failed` 而不是具体 passed 数：以后往探针表里加条目不用
回来改回归脚本（当前是 63 条）。两种 `#PF` 各断言三件事（`CR2` 的值、错误码的解读、
退出码 `-15`），因为"程序死了"和"程序因为什么死了"是两件事。

`pwd` 的三个用例把期望写成"换行 + 路径 + 两个空格"（例如 `'\n/a/b  '`），因为显存
抓出来是 80 列定宽的，只有这样才能把 `/a` 与屏幕上残留的 `/a/b` 区分开。

## 自检：`fstest`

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

## 自检：`paging`

分页没有"看得见"的行为，所以它自带一张断言表（`kernel/test/paging_test.c`）：
3 条状态 + 11 条按地址探针 + 7 条每空间探针 + 6 条区间检查 + 1 条状态检查 +
7 条 VMA + 18 条 COW + 6 条 `mprotect`/权限 + 4 条 OOM，共 **63** 条，全过时只打一行。
新增的测试包括 `check_vma`、`check_cow`（模拟两个映射共享页框，写时复制、读原页内容
不变、引用计数回收）、`check_protect`（`mprotect` 只读/恢复/越界）、`check_oom`
（耗尽页框池后调用失败干净，恢复后可用）。

| 检查什么 | 例子 |
|----------|------|
| 该在的页在不在、权限对不对 | 程序窗口第一页/最后一页必须是 `user rw`；内核镜像那页必须 **不是** user |
| 该没有的页是不是真的没有 | 两处 guard 页（`0x84000`、`0x7FFEF000`）、`0x80000000` 以上、`0x100000` 以上（pid 0 无用户区）|
| 区间检查的边界答案 | 整个程序窗口可写；跨页缓冲区可读；内核地址必须被拒；`0xFFFFFFF0 + 0x20` 不能因为回绕被当成合法区间 |
| VMA/COW | VMA 排序、重叠拒绝、拆分/收缩；COW 复制后两页独立、旧页引用减半 |

这 63 条不是装饰：`paging_user_range_ok()` 里"页地址与字节地址比大小"那个 bug
就是被"整个窗口可写"这条抓出来的（见 [04-paging.md](04-paging.md)），症状表现为
`hello.exe` 打印 `my cs = , cpl =`——少了个数字。阶段 27 又用这条测试抓到
`paging_reserve_user()` 丢写位、以及测试大数组把内核镜像顶过 guard 的构建失败。

## 用 7-Zip 独立校验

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

相关：`fstest` 背后的 FAT 结构见 [01-filesystem-fat.md](01-filesystem-fat.md)；
分页断言表的来源见 [04-paging.md](04-paging.md)；跑测试的命令与三档粒度见
`AGENTS.md` §2。
