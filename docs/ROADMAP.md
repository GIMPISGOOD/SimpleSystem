# SYSTEM 实现方案与路线图

> **设计理由在 [`docs/design/`](design/)，这里只记计划、实现结果和坑。** 每篇
> design 按主题讲"为什么这样做、踩过什么"；本文按阶段记"计划做什么、实际做成
> 什么、偏差与坑"，两边不重复。

> **状态：阶段 0–24 全部完成**（引导/FS/字体/分页/进程/PE32/libc/高内存/按需分页/管道/VBE/fsck/`/BIN` 与 PATH）。
> 本文按阶段记计划、实现结果与踩过的坑；设计理由见 `docs/design/`（13 篇）。
> 已实施的阶段都在开头补了"实现结果"一节，记录实际做法与计划的偏差、以及踩到的坑。
> 最后更新：2026-12-14

---

## 0. 一页速览

| 阶段 | 内容 | 主要产出 | 工作量 | 完成判定 |
|------|------|----------|--------|----------|
| **0** | 构建增量化 ✅ | `Makefile` + `tools/check_layout.py` + `tools/mkiso.py` | 已完成 | 改一个 `.c` 只重编一个 TU；改 `.h` 相关 TU 全重编 |
| **1** | 文件系统结构重构 ✅ | `kernel/fs/` 拆成 5 个文件 + 内部头 + 卷几何 | 已完成 | 25 项回归全过，数据盘字节不变 |
| **2** | 文件系统能力 ✅ | 只读属性、`mkdir`/`rmdir`、目录归整 | 已完成 | 随盘文件删不掉；能建/删空目录 |
| **3** | FAT32 + MBR ✅ | 64 MiB 盘、分区表、FAT16/32 双变体、255 字符名 | 已完成 | 7-Zip 报 FAT32；两套盘都过 43 项回归 |
| **4** | 字体 ✅ | 启动时上传 8×16 字形 + `mkfont.py` 生成器 | 已完成 | 截屏前后对比；`font rom` 可回退 |
| **5** | 命令与帮助 ✅ | `help <cmd>`、`ls`/`cat` 分页、`cd`/`pwd`、`df`、`echo` | 已完成 | 回归增到 64 项 |
| **6** | **M2 分页** ✅ | 页表、用户地址空间、guard page、`#PF` 诊断 | 已完成 | ring 3 写内核地址 → 只杀程序 |
| **7** | **M3 定时器/抢占** ✅ | PIT 100 Hz、时间片、超时终止 | 已完成 | `run spin.bin` 1 秒内被终止，shell 存活 |
| **8** | **M4 进程** ✅ | PCB、上下文切换、每进程内核栈、轮转调度 | 已完成 | `spawn`/`ps`/`kill`/`reap` 可用 |
| **9** | **M5 程序运行环境** 🟡 | PE32 加载器 ✅；crt0、argv、最小 libc 待做 | 3–4 天 | 程序能写 `main`、带参数、用 `printf`/`malloc` |

合计约 21–24 个工作日。阶段 0–8 已完成（含 M4b），只剩阶段 9（M5）。

---

## 1. 现状（已成立的事实）

> 这一节是 M1 刚结束时（阶段 0 之前）的评估，保留下来作为"缺口清单"的依据；
> 其中大部分条目已经被阶段 0–3 解决，逐条状态见 §2。

### 1.1 里程碑

| 版本 | 提交 | 内容 |
|------|------|------|
| M0 | `505419b` | 从 FAT16 加载平铺二进制并在 ring 0 执行 |
| M1 | `4137b69` | 用户段 + TSS + `int 0x80`，程序跑在 ring 3 |
| M1.5 | `50f46da` 起 | 构建增量化、FAT 层拆分、只读属性与目录、FAT32 + MBR（阶段 0–3） |

### 1.2 子系统成熟度

| 子系统 | 状态 | 边界 |
|--------|------|------|
| 引导 | 稳定 | 两阶段 El Torito，E820 64 条，300 行以内 |
| 保护模式 | 稳定 | 完整 GDT + TSS，`ltr` 已装载，无 I/O 位图 |
| 中断 | 稳定 | 48 桩 + 0x80 用户门；IRQ0 定时器与 IRQ1 键盘 |
| 键盘 | 可用 | 扫描码集 1，256 项环形缓冲，满了丢弃 |
| 磁盘 | 可用 | ATA PIO 28 位 LBA，轮询上限 2×10⁶ |
| 文件系统 | **FAT16 + FAT32 读写完整** | 单卷；见 §1.3 与阶段 3 |
| 内存 | **恒等映射的分页 + guard page** | 只有 1 MiB 内核区与两段用户区被映射；见阶段 6 |
| 用户态 | 可用 | 进程表 8 项、100 ms 轮转、前台 1 s CPU 预算、每进程地址空间 |
| 控制台 | 稳定 | VGA 文本 80×25，启动时上传 8×16 字形（可退回 ROM），仅 ASCII |
| 构建 | **增量、并行，全量 ≈ 2 秒** | `Makefile` + `-MMD` 依赖跟踪 + 构建期断言 |

### 1.3 已知边界（M1 结束时的快照，均已实测或代码依据）

**文件系统（阶段 1–3 已逐条解决，见 §2）**

- 目录：可读多级目录（`ls docs`、`cat docs/notes.txt`）；**不能创建/删除目录**
  （`mkdir` → `unknown command`，`rm docs` → `is a directory`）。根下的 `DOCS`
  是 `mkdisk.py` 构建时造出来的，运行期没有任何路径能造出新目录。
  → 阶段 2 加了 `mkdir`/`rmdir`。
- 能往已有子目录写文件（`write docs/made.txt ...` → `wrote`），但父目录不存在就失败。
- 文件名：上限 **63 字符**（实测 63 成功、64 报 `invalid name`）；支持空格（shell 用双引号）；
  不校验 FAT 非法字符（`* ? : < > |`）——与 Windows 互操作的缺口。
  → 阶段 3 提到 255 字符（LFN 的硬上限）。
- 属性：只识别 `DIR(0x10)` 和 `VOLUME(0x08)`；**只读位 `0x01` 完全没检查**，
  所以随盘文档和程序都能被 `rm` 删掉（实测 `rm hello.bin` → `removed`）。
  → 阶段 2 检查并拒绝。
- 其他：无时间戳（全为 2026-01-01 常量）、无 fsck、无写保护、无分区表（superfloppy）。
  → 阶段 3 加了 MBR 分区表与 FAT32。

**程序**

- 规范见附录 A：平铺二进制、链接在 `0x400000`、`program_entry` 必须是第一个函数、
  不能 `return`、只能用 `sys_exit`/`sys_write`。
- `run` 只检查文件大小（1..512 KiB），**不检查格式**。实测把 `hello.bin` 覆盖成
  3 字节 `hi\n` 后 `run`，CPU 在残留内存里跑飞，**整机死循环卡死**。
- 系统内**不能**创建程序：没有编辑器、编译器、汇编器、链接器；
  `write` 只能写 ≤511 字节的文本。

**鲁棒性**

| 风险 | 现状 |
|------|------|
| ring 3 能读写内核内存 | 无分页，只有特权隔离 → 阶段 6 解决：页表 U 位 + guard page |
| 程序死循环 | 无定时器，整机挂死（已实测）→ 阶段 7 解决：1 秒时间片 |
| 内核自身异常 | 打印现场后停机，无栈溢出检测 → 阶段 6 给了内核栈 guard 页 |
| 并发 | 无任何锁；键盘 IRQ 与主循环靠"单 CPU + 原子写"侥幸正确 |
| `cat` | 静默截断在 2047 字节 → 阶段 5 解决：按偏移读 + 分页 |

**命令与文档**

- 10 个命令：`help ls cat write rm run mem info clear reboot`。
- `help` 只有一张 usage 表，没有 `help <命令>`；盘上的 `README.TXT` 只有 600 字节，
  真正的说明书只在仓库里。
- 根目录 6 项，混放文档与程序。

---

## 2. 缺口清单（按性质分类）

| 类别 | 条目 | 对应阶段 |
|------|------|----------|
| **结构债** | 构建全量、无依赖跟踪、断言与构建脚本耦合 | 0 ✅ |
| | `fat16.c` 1127 行，7 个职责段挤在一个文件 | 1 ✅ |
| **能力缺口** | 无 `mkdir`/`rmdir`、无名 255 字符、无只读保护 | 2 ✅、3 ✅ |
| | 无 `cd`/`pwd`、`cat` 不分页、无 `df`/`echo`/`mv`/`cp` | 5 ✅（`mv`/`cp` 仍无） |
| | 程序不能访问文件、不能带参数、格式不校验 | 8、9 |
| **鲁棒性缺口** | 无分页 / 无内存隔离 / 无 guard page | 6 ✅ |
| | 无定时器 / 无抢占 / 死循环挂机 | 7 ✅（抢占留给 8） |
| | 无进程模型 / 无并发原语 | 8 ✅（无锁，只有 cli 临界区） |
| **体验缺口** | 字形 80 年代、根目录杂乱、`help` 太薄 | 4 ✅、5 ✅ |

---

## 3. 目标与非目标

**目标**：让它成为一个"可以认真用"的最小系统——文件系统能建目录、能保护随盘文件、
名字够长、能被 Windows/7-Zip 正常识别；任一用户程序出错都不会带走内核；
程序有格式校验而不是"跳过去执行"。

**非目标**（本路线图内不做）：网络、SMP、USB、图形界面（除 §4.4 的 VBE 备选）、
文件时间戳与日志、64 位、多用户权限。

---

## 4. 阶段方案

### 阶段 0 — 构建增量化（0.5 天）✅ 已完成

**实现结果**：`Makefile`（`mingw32-make`）+ `tools/check_layout.py` + `tools/mkiso.py`，
`build.ps1` 缩成 60 行薄包装。全量 1.4 秒（原 2.1 秒），且 `kernel.bin` / `boot.bin`
与迁移前的 SHA256 完全一致——迁移没有改变任何产物。

实施中踩到两个只有 Windows + make 才会有的坑，已写进注释：

- **`make clean all` 不能用 `-j`**：`clean` 删目录与 `all` 建目录并行执行会互相踩，
  结果是构建产物被自己的 clean 删掉。`build.ps1 -Clean` 现在分两次调用。
- **recipe 里的 `echo` 不能出现 `>`**：`echo ... -> boot.bin` 会被 cmd.exe 当成
  重定向，生成一个垃圾文件并吞掉输出。

**目标**：改一个文件只重编必要的东西，且不丢失现有断言。

**设计**

- `Makefile`（`mingw32-make` 4.4.1，已在 PATH），规则：
  - `CFLAGS += -MMD -MP`，`-include $(OBJS:.o=.d)` 生成头文件依赖；
  - `-j` 并行；`make -j8` 全量约 0.5 秒（现在 12 个 TU，串行 1.39 秒里大半是进程启动）；
  - 目标：`build/kernel.elf → kernel.bin → boot.bin → disk.img → system.iso`；
  - `disk.img` 依赖 `fsroot/` 与 `build/programs/*.bin` 的时间戳。
- 把 4 条布局断言抽到 `tools/check_layout.py`（跨平台，无 PowerShell 依赖），
  `make` 与 `build.ps1` 共用同一份实现。
- `build.ps1` 退化成薄包装：`mingw32-make -j` + 可选 `-Run`。

**改动的文件**：`Makefile`（新）、`tools/check_layout.py`（新）、`tools/mkiso.py`（新，
承接原脚本里 ISO 被占用的重试提示）、`build.ps1`（缩到 ~60 行）。

**验收**

1. `-Clean` 全量 ≈ 与现在等价；
2. 只改 `shell.c` → `make` 只重编 1 个 TU；
3. 只改 `fat16.h` → 所有包含它的 TU 重编（用 `-MMD` 验证，不靠猜）；
4. 故意把 `KERNEL_BASE` 改成 `0xA000` → `check_layout.py` 报错，构建失败。

**风险**：迁移时丢失断言 → 由"故意破坏测试"覆盖。

---

### 阶段 1 — 文件系统结构重构（1 天）✅ 已完成

**实现结果**：`fat16.c`（1127 行）按职责拆成 5 个文件 + 内部头，卷几何抽成
`fat_geometry_t`（`volume_start`/`root_cluster`/`is_fat32` 三个字段留给阶段 3）。

| 文件 | 行数 |
|------|------|
| `fs_internal.h` | 154 |
| `mount.c` | 99 |
| `table.c` | 101 |
| `dir.c` | 259 |
| `name.c` | 258 |
| `api.c` | 365 |

计划里是 4 个文件，实际切出第 5 个 `name.c`：`dir.c` 单独写出来有 507 行，超过
"单个文件 120–400 行"的门槛，于是按"目录结构 vs 名字编码"再切一刀——这条缝
正好也是阶段 3 把名字上限提到 255 时要动的地方。

`fat16.h` 的公开 API 一字未改，shell 与 loader 零改动；数据盘 SHA256 与拆分前
完全一致（`071B760DA539C4FC…`）。`kernel.bin` 从 58428 涨到 66632 字节，但 `.text`
只长了 576 字节——其余是 `.rdata` 多出 272 字节后越过页边界，把 `.bss` 与
`.idata`/`.reloc` 各推后一页，`objcopy` 把页间空隙补成零（PE 节区 4 KiB 对齐的
固有代价，与代码量无关）。

**目标**：`fat16.c` 拆分，并引入"变体"参数，为阶段 3 铺路。**公开 API 一字不改**，
shell 与 loader 零改动。

**设计**

| 新文件 | 内容 | 计划行数 |
|--------|------|----------|
| `kernel/fs/fs_internal.h` | 共享结构、变体描述、内部函数原型 | ~90 |
| `kernel/fs/mount.c` | BPB 解析、几何与簇数校验、变体判定、FSInfo | ~220 |
| `kernel/fs/table.c` | FAT 项读/写/分配/释放/链遍历 | ~200 |
| `kernel/fs/dir.c` | 目录遍历与写入、8.3 派生、LFN 编解码与校验和 | ~420 |
| `kernel/fs/api.c` | `fs_init/list/stat/read/write/delete` | ~260 |

（实际实施时 `dir.c` 超出预期，因此把名字相关部分又拆成 `name.c`；上面是当时的计划，
最终行数见本节开头的表格。）

变体描述（阶段 3 填满 FAT32 分支）：

```c
typedef struct {
    uint32_t volume_start;     /* 分区起始 LBA；superfloppy 为 0 */
    uint32_t fat_start;
    uint32_t root_start;       /* FAT16 的固定根目录区 */
    uint32_t root_cluster;     /* FAT32 的根目录簇号 */
    uint32_t data_start;
    uint32_t cluster_count;
    uint8_t  sectors_per_cluster;
    uint8_t  num_fats;
    uint8_t  is_fat32;
    uint8_t  root_is_chain;    /* = is_fat32 */
} fat_geometry_t;
```

**验收**：25 项回归全过；`7z l build/disk.img` 输出与重构前完全一致（可用 diff 比较）。

**风险**：动的是最复杂的代码 → 靠阶段 0 的构建 + 现有回归兜底；一次只搬一个段落。

---

### 阶段 2 — 文件系统能力（1 天）✅ 已完成

**实现结果**：

- **只读属性**：`FS_ATTR_READONLY`(0x01) + `FS_ERR_ACCESS`(-7)；`fs_write`/`fs_delete`
  遇到就拒绝；`mkdisk.py` 给随盘条目（含 `DOCS` 目录本身）打上该位；`ls` 用 `[ro]` 标出。
  7-Zip 独立确认属性为 `.R..A` / `DR...`。
- **`mkdir`/`rmdir`**：新增 `fs_mkdir`/`fs_rmdir` 与错误码 `FS_ERR_EXISTS`(-8)、
  `FS_ERR_NOT_EMPTY`(-9)、`FS_ERR_NOT_DIR`(-10)。创建顺序是"分配并清零簇 →
  写 `.`/`..` → 最后在父目录挂条目"，挂条目即提交点，前面失败一律回滚释放簇。
  `rmdir` 只接受空目录，并拒绝只读目录、普通文件、根目录以及簇号损坏的条目。
- **目录归整**：`fsroot/` 下所有文档移进 `DOCS/`（README/HELLO/NOTES/长名文件），
  根目录只剩 `DOCS/` 与两个示例程序；顺带把盘上 README 与 NOTES 的内容更新到
  与实现一致（原先还写着"只读、无长名、无用户态"）。
- **代码复用**：把"写目录项"抽成 `create_entry()`，`fs_write` 与 `fs_mkdir` 共用，
  避免复制 LFN 序列那 40 行。顺带修掉一个错误路径：写目录项失败时现在会把已分配的
  簇还回去（原先留下孤儿簇）。
- **回归**：25 → 35 项，新增 10 项覆盖只读拒绝、`mkdir` 重复、往新目录写、
  非空目录拒删、删空目录、`rmdir` 普通文件。全部通过。

**目标**：解决"随盘文件能被误删"与"不能建目录"。

**设计**

1. **只读属性**（标准 FAT 语义，Windows/7-Zip 都认）
   - `fat16.h` 增 `FS_ATTR_READONLY 0x01`、错误码 `FS_ERR_ACCESS (-7)`；
   - `fs_write`/`fs_delete` 遇到只读返回 `FS_ERR_ACCESS`，shell 显示 `read-only file`；
   - `mkdisk.py` 给随盘文件打 `0x01` 位；
   - `ls` 在只读项后标注（`[ro]`）。
2. **目录归整**
   - `fsroot/DOCS/{README.TXT,NOTES.TXT,a long file name.txt}`，根目录只剩 `DOCS/` 与程序；
   - `mkdisk.py` 的 `--src` 支持 `NAME=PATH` 形式，便于以后加 `BIN=`；
   - 随之更新冒烟测试路径（`cat docs/readme.txt`）。
3. **`mkdir` / `rmdir`**
   - `fs_mkdir(path)`：解析父目录 → 查重（`FS_ERR_EXISTS (-8)`）→ 分配一簇并清零 →
     写 `.`（自身簇）与 `..`（父簇，父为根时写 0）→ 最后写父目录项（短名 `ATTR_DIR` + LFN），
     **顺序即提交点**，失败不留半成品；
   - `fs_rmdir(path)`：只允许空目录（仅 `.`/`..`），否则 `FS_ERR_NOT_EMPTY (-9)`；
     释放簇链 → 标记目录项删除（LFN 条目一起）；
   - 拒绝根目录、`.`、`..`。
4. **shell 命令**：`mkdir <dir>`、`rmdir <dir>`。

**验收**

- `rm README.TXT` → `read-only file`（阶段 2 的核心断言）；
- `mkdir docs/new` → `ls docs` 能看到；`write docs/new/a.txt` → 可写；
- `rmdir docs/new` → 非空时被拒；清空后成功；
- 7-Zip 能看到新目录且结构合法；25+4 项回归全过。

---

### 阶段 3 — FAT32 + MBR 分区表（2–3 天）✅ 已完成

**实现结果**：

- **两套盘**：`build/disk.img`（FAT32 + MBR，64 MiB，512 B 簇，126,976 个簇）与
  `build/disk16.img`（FAT16 superfloppy，16 MiB，2048 B 簇，8167 个簇）。`make run`
  用新盘，`make run16` 用旧盘；`smoke_test.ps1` 自己解析分区表与 BPB 判断变体，
  同一份 43 项用例两套盘各跑一遍。
- **变体判据**：按簇数（`≥ 65525` → FAT32），并且**先算簇数再读 FAT32 扩展字段**
  ——FAT16 卷上 0x24 之后是引导代码。顺带检查两边自洽（簇数说 FAT32 却摆着
  `RootEntCnt != 0` 就拒绝挂载）与 `ext_flags` 的 bit7（镜像关闭时只写第一份 FAT）。
- **FAT 表**：2/4 字节项参数化，28 位值按"读-改-写"保住高 4 位；EOC 判定
  `≥ 0x0FFFFFF8`。
- **FSInfo**：挂载时校验三个签名与 `free_count`/`next_free` 的合理性，不可信就
  现扫 FAT 统计；分配/释放时更新、`fat_sync()` 时落盘，`info` 因此能显示空闲簇数。
- **根目录**：`dir.c` 里"目录句柄 0 = 根目录"的语义保留，FAT32 时翻译成
  `BPB_RootClus` 那条簇链，扩簇也走链——路径层完全不知道盘是哪种 FAT。
- **名字上限 255**：`FS_NAME_MAX 256`、`FS_PATH_MAX 512`、`SHELL_LINE_MAX 320`，
  `fs_entry_t entries[32]` 改成 `static`（8 KiB 不能放栈上）。
- **构建期断言**：`check_layout.py` 新增 `disk` 子命令，解析镜像自己的分区表与
  BPB，断言 hidden 字段、簇数区间与分区类型码、FAT 容量、两份 FAT 一致、FAT[0]
  介质字节、FSInfo 签名与计数、备份引导扇区与主引导扇区逐字节相同。
- **`fstest` 自检命令**：把验收里没法用 shell 表达的三条（128 KiB 大文件、
  满盘、255 字符名）做成内核诊断命令，见 README 的"测试"一节。
- **回归**：35 → 43 项，新增 FAT 变体自检、`fstest` 四类、满盘后 `ls` 仍可用。

实施中踩到两个只有 FAT32 + 小簇才会暴露的坑，都已写进代码注释：

1. **目录项不能藏在 `0x00` 结束标记后面**。512 字节簇只有 16 个槽，一个 255
   字符的名字要 21 条目录项；如果只是"扩一个簇再从新簇开头写"，前面的空槽会留着
   `0x00`，之后所有遍历都在那里提前结束——文件在盘上，`ls`/`cat` 看不见。
   修法：`dir_reserve_run()` 只在空槽延伸到目录末尾（或目录整个满了）时才扩簇，
   并且仍从那段空槽的起点开始写。
2. **一页 FAT 缓存**。原计划"每次分配/释放后回写 FSInfo（2 次扇区写，可接受）"
   在满盘测试里不可接受：126,976 个簇 × 6 次扇区操作，`fstest fill` 要跑好几分钟。
   改为缓存一页 FAT 扇区 + 延迟写 FSInfo，由 `fat_sync()` 在每个对外接口的出口
   落一次盘——同样的操作降到 ~1/3 的扇区操作，盘上的结果逐字节不变。

**目标**：真正的 FAT32，同时保留 FAT16 兼容（回滚路径）。

**几何决定（硬约束）**

FAT32 要求卷内簇数 ≥ **65525**（低于它就是 FAT16，Windows 与 7-Zip 都这么判）。
16 MiB 无论怎么切都到不了这个数。选定：

| 参数 | 值 | 理由 |
|------|----|------|
| 盘大小 | **64 MiB** | 512 B 簇时约 130,000 簇，余量 2× |
| 簇大小 | **512 B** | 小文件不浪费；FAT 约 520 KB/份 |
| 保留扇区 | 32 | 含 FSInfo(1) 与备份引导扇区(6) |
| FAT 份数 | 2 | 与现状一致，两份同步写 |
| 分区表 | MBR，类型 `0x0C`（FAT32 LBA） | 让 Windows 认得出这是"磁盘" |
| 卷标 | `SYSTEM` | 不变 |

**设计**

1. `tools/mkdisk.py`：`--fat 16|32`、`--mbr`、几何参数化；FAT32 写 FSInfo
   （`0x41615252` / `0x61417272` / `0xAA550000`）与备份引导扇区；分区表 4 项
   （第一项 FAT32 LBA，其余为零），带 `0x55AA` 签名。
2. `mount.c`：读第 0 扇区 → 若 `0x55AA` 且分区类型为 `0x0B/0x0C` → `volume_start = LBA 起点`；
   否则按 superfloppy 处理（FAT16 旧盘继续可用）。按簇数判变体：
   `[4085, 65524]` → FAT16，`≥ 65525` → FAT32。
3. `table.c`：项宽 2/4 字节参数化；FAT32 的 28 位值要**保留高 4 位**再写回；
   EOC 判定 `≥ 0x0FFFFFF8`；分配时用 FSInfo 的 `next_free` 作起点，
   每次分配/释放后回写 `free_count` 与 `next_free`（2 次扇区写，可接受）。
4. `dir.c`：`root_is_chain` 为真时根目录按簇链遍历（其余代码不动）。
5. **文件名上限提到 255**（`FS_NAME_MAX 256`）——这一步最省事，因为 FAT32 的 LFN
   本来就支持。注意 `shell.c` 的 `fs_entry_t entries[32]` 会从 2 KiB 涨到 8 KiB，
   必须改成 `static`（否则栈上吃紧）。

**验收**

1. `7z l build/disk.img` → `File System = FAT32`，卷标与簇大小正确；
2. Windows 能挂载、能读能写；VMware 按 README 转 VMDK 后能启动；
3. **回归矩阵跑两遍**（FAT16 旧盘 + FAT32 新盘），43 项全过；
4. 大文件：写入并读回 128 KiB 数据，逐字节校验（跨 256 个簇，压 FAT 链逻辑）；
5. 满盘：连续写直到 `no space left on device`，盘结构不被破坏（7-Zip 仍能列出）；
6. 255 字符文件名可创建、可列出、可删除；256 字符报 `invalid name`。

**风险**

| 风险 | 缓解 |
|------|------|
| 28 位项的高 4 位被写坏 | 7-Zip 立即报错；先实现"只读 FAT32"再开写 |
| 分区偏移算错导致全部 LBA 错位 | `check_layout.py` 里加一条：解析自己的分区表并断言 `volume_start` 与 BPB 自洽 |
| FSInfo 与实际空闲数不一致 | 挂载时校验签名与合理性，不可信就重新扫描 FAT 统计 |

---

### 阶段 4 — 字体（0.5 天）✅ 已完成

**实现结果**：

- **字形来源改成了本机 TTF（Cascadia Mono，SIL OFL-1.1）**，而不是计划里的 Terminus
  PSF2：不必往仓库里塞二进制字体、也不必依赖下载。生成器 `tools/mkfont.py` 两条
  输入都支持（`--ttf` 走 Pillow 光栅化，`--psf2` 直接搬位图），换字体只是换参数。
- **生成物提交进仓库**（`kernel/drivers/font_8x16.c`，95 个字符 × 16 字节），构建时
  只编译它。这与原计划"构建时生成"相反：生成依赖开发机上有没有那套 TTF，放进构建
  会让"同一份源码"在不同机器上编出不同字节。`make font` 是显式的重新生成动作。
- 上传按计划走 Sequencer/Graphics Controller 切到 plane 2、写完还原；**但实际布局
  是 8 KiB 而不是 4 KiB**：VGA 按"32 字节一个字符"寻址，8×16 字体只占每槽前 16
  字节。按 16 字节步长直接拷贝会让每个字符显示"前一个的后半截 + 自己的前半截"，
  文本全花——这是本轮最值钱的一个坑，已写进 `font.c` 的注释。
- 只替换 `0x20`–`0x7E`，`0x80`–`0xFF` 的 CP437 制表符保留 ROM 原样（以后要画框线
  不必再上传）。`font [rom|custom]` 两向切换，整屏即时重画。
- 生成器自带两类断言：可打印字符不许**整格空白**或**整格全亮**（后者是阈值调错的
  典型症状）。二值化参数是 4 倍超采样 + LANCZOS + 阈值 90、基线在第 12 行。
- 回归加了 4 项（启动自检行 + 三个 `font` 命令）；`screendump` 前后对比确认字形
  确实换了，`font rom` 确认能退回原样。

**目标**：摆脱"80 年代观感"，但**不离开文本模式**（这是成本最低、风险最小的做法）。

**设计**

- 字形来源是字符发生器 plane 2（`0xA0000`，每字符 16 字节，256 字符 = 4 KiB）。
  启动时上传自定义字体：
  1. 备份原 4 KiB 字形到内存（可恢复、可对比）；
  2. 解锁 CRTC（`0x3D4/0x3D5` index `0x11` bit7）；
  3. Sequencer（`0x3C4/0x3C5` index `0x02`/`0x04`）关 chain-2 与 odd/even；
  4. Graphics Controller（`0x3CE/0x3CF`）把 `0xA0000` 映射为 64 KiB 平面并选 plane 2；
  5. 写 4 KiB 字形 → 全部还原。
- 字体选 **Terminus 8×16**（SIL OFL-1.1）；备选 Cozette（MIT）、GohuFont（WTFPL）。
  避免 CC BY-SA 的 IBM Px437 系列。
- `assets/fonts/terminus-8x16.psf2` + `tools/mkfont.py` 生成 `kernel/drivers/font_8x16.c`
  （构建时生成，不提交二进制中间产物）。
- 顺带：用 CP437 制表符（`"\xC4"`/`"\xB3"` 转义，源码仍是 ASCII）替换横幅里的 `====`。

**验收**：`screendump` 截屏前后对比；打印 `0x20`–`0x7E` 全字符表确认无缺字；
QEMU 与 VMware 各验证一次；失败时回退到原字形（保留备份与开关）。

---

### 阶段 5 — 命令与帮助（1 天）✅ 已完成

**实现结果**：

1. **`help <cmd>`**：命令表加了 `detail` 字段，`help` 仍是 18 行单屏；`help <cmd>`
   多打两行（说明 + 提示）。
2. **`ls` 去掉了 32 项截断**：`fs_list()` 多了 `skip` 参数，`ls` 每页 20 条、
   `-- more --` 续页。这个洞比 `cat` 更隐蔽——旧实现会打印 "32 entries" 让人以为
   目录里真有 32 项。
3. **`cat` 分页**：新增 `fs_read_at(path, offset, buf, max)`（`fs_read` 现在就是它
   的 offset=0 版本），每页 22 行、空格继续、`q` 退出，彻底不再静默截断在 2047 字节。
4. **`cd`/`pwd`**：shell 持 `current_dir`，所有命令参数先拼成绝对路径并就地折叠
   `.`/`..`；`fs_*` 层仍然只认绝对路径（cwd 是进程属性，等 M4 再搬进 PCB）。
5. **`df`**：总/已用/空闲簇 + KiB。
6. **`echo`**：打印分词结果，方便确认引号与空格规则。
7. **`mv` 没做**：它需要一个 `fs_rename()`（重写目录项、不搬数据），属于新的 FS 能力，
   不是"命令补齐"，留到需要时再开一阶段。
8. 回归：43 → 64 项。分页用例被拆成"看到提示"与"按键继续"两条——因为停在提示上时
   屏幕是静止的，抓屏结果确定；这样分页一旦退化成"一次性全打印"，第一条就会失败。

**目标**：命令覆盖与自说明能力。

**设计**

1. `help <cmd>`：命令表加 `detail` 字段（2–3 行 + 例子），`help` 仍保持单屏。
2. `cat` 分页：新增 `fs_read_at(path, offset, buffer, max)`（复用链遍历，~30 行），
   每屏 23 行后提示 `-- more --`，任意键继续，`q` 退出；同时修掉"静默截断"。
3. `cd` / `pwd`：shell 持有 `cwd[FS_PATH_MAX]`，所有命令参数先拼成绝对路径
   （`fs_*` 层保持无 cwd 概念，loader 继续用绝对路径）。
4. `df`：用 `fs_info_t` 的簇数 + FSInfo 空闲数算容量与占用。
5. `echo`、`mv`（同盘改名，`fs_rename` 实现为重写目录项 + 不搬数据）。

**验收**：新增 ~15 项回归（`mkdir`/`rmdir`/`cd`/`pwd`/`cat` 分页/`df`/`help ls`/只读拒绝），
总数约 45 项。

---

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
  内核存活（这正是 ROADMAP §1.3 里"3 字节文件把机器跑飞"那条洞）。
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

## 5. 测试策略

| 层次 | 手段 | 何时 |
|------|------|------|
| 构建断言 | `check_layout.py`：链接地址、`kernel.bin` 覆盖、栈顶、分区表自洽 | 每次构建 |
| 静态检查 | `check_ascii.py`（阶段 6 之后可放宽）、`-Wall -Wextra` 零警告 | 每次构建 |
| 单元测试 | 把 8.3 派生、LFN 校验和、路径解析抽成无硬件依赖的函数，用主机 `gcc` 跑一个 `tools/unit_test.c` | 阶段 1 开始引入 |
| 端到端 | `smoke_test.ps1`，25 → 35 → 43 → 64 → 76 → 79 → 93 → 95 项；阶段 3 起**两套盘**各跑一遍 | 每阶段 |
| 互操作 | 7-Zip 列目录、Windows 挂载读写、VMware 启动 | 阶段 3、4 |
| 压力 | 满盘、128 KiB 大文件、深目录、名字 63/64/255/256 边界、死循环程序 | 阶段 3、7 |

约定：**任何阶段都不删旧用例**，只增不减；回归失败一律先当回归处理，不改断言。

---

## 6. 提交序列

每个提交都应是"能构建、能跑、测试全绿"的最小单元：

| # | 提交信息 | 阶段 |
|---|----------|------|
| 1 | `build: 用 Makefile 驱动构建，支持增量与并行` ✅ | 0 |
| 2 | `refactor(fs): 拆分 FAT 层并按卷变体参数化` ✅ | 1 |
| 3 | `feat(fs): 支持只读属性与 mkdir/rmdir，整理随盘目录` ✅ | 2 |
| 4 | `feat(fs): 支持 FAT32 与 MBR 分区表，文件名上限 255` ✅ | 3 |
| 5 | `feat(console): 启动时上传 8x16 字形，可用 font 命令回退` ✅ | 4 |
| 6 | `feat(shell): help <cmd>、ls/cat 分页、cd/pwd、df` ✅ | 5 |
| 7 | `feat(mm): 分页与用户地址空间，加 guard page (M2)` ✅ | 6 |
| 8 | `feat(time): PIT 定时器与用户程序时间片 (M3)` ✅ | 7 |
| 9 | `feat(proc): 进程表、上下文切换与轮转调度 (M4)` ✅ | 8 |
| 10 | `feat(loader): PE32 加载器，程序改成 .exe (M5a-1)` 🟡 | 9 |

---

## 7. 风险登记

| # | 风险 | 影响 | 缓解 |
|---|------|------|------|
| R1 | Makefile 迁移丢失构建断言 | 高（静默出错） | 断言抽到单一 Python 实现 + "故意破坏"测试 |
| R2 | FAT32 写坏 28 位保留位 | 中（盘不可读） | 先只读、后开写；7-Zip 与 Windows 双验证 |
| R3 | 分区偏移错位 | 高（全部 LBA 错） | `check_layout.py` 解析自己的分区表并断言自洽 |
| R4 | 字体上传在 VMware/真机行为不同 | 低（外观） | 保留备份与开关，先 QEMU 验证 |
| R5 | 分页后漏映射 VGA/键盘相关区域 | 高（黑屏/卡死） | 恒等映射 0–1 MiB，先只加用户区再收紧 |
| R6 | M5 缺少交叉工具链 | 中（已绕开） | 改加载 PE32（MinGW 的链接产物），不引入交叉工具链 |
| R7 | 重构期改动叠加导致回归难定位 | 中 | 阶段 1 只搬代码不改行为，行为改动单独提交 |

---

### 阶段 10 — M6a：文件改名、程序写文件、终端体验 ✅ 已完成

- `fs_rename()`：同卷改名，只重写目录项（簇链/大小/属性原样搬过去），先挂新条目
  再摘旧条目。`dir_delete_entry()` 拆成 `dir_unlink_entry()`（只摘条目）与"再释放
  簇链"两层，改名复用前者。shell 加了 `mv`。
- `SYS_FWRITE(path, buf, len)`：整文件覆盖写；`programs/cp.c` 用它做 `cp`
  （read + malloc + fwrite，上限 256 KiB）。
- 终端：console 加了 128 行滚屏回看（shadow + history 两层，PageUp/PageDown，
  状态条 + 光标隐藏），shell 加了上下键命令历史（最近 8 条，翻历史时暂存手头半行）。
- 键盘驱动把 E0 48/50 映射成 KEY_UP/KEY_DOWN 交给 shell，E0 49/51 直接调
  console 滚屏（那是显示，不该进字符流）。
- 回归 103 → 117 项。

### 阶段 11 — 代码整洁性与测试还债 ✅ 已完成

评审之后按"先拆、再补测试、再显式化约定"的顺序做了一轮，**不改任何行为**：

1. **拆 shell.c**（1003 行 / 33 KB → 426 行 / 15 KB）：核心（命令表、行编辑、
   路径与分页工具）留在 `kernel/shell/shell.c`，命令按依赖分到
   `kernel/shell/shell_fs.c`（文件系统）、`kernel/shell/shell_proc.c`（进程）、
   `kernel/shell/shell_info.c`（信息/整机）。内部契约在
   `kernel/shell/shell_internal.h`；`current_dir` 变成 `shell_current_dir` 由 fs 命令共享。
2. **主机侧单元测试**（`tools/unit_test.c` + `make unit`，41 条，< 1 秒）：
   - 路径折叠抽成纯函数 `kernel/lib/path.c`（cwd 是参数，无全局状态）；
   - PE 头解析抽成纯函数 `kernel/lib/pe.c`（`pe_parse` 吃一段内存，不碰磁盘），
     测了 10 种畸形头部；
   - 8.3 判定、LFN 校验和（与按规范独立实现的版本比对）、LFN 编码往返；
   - `unit` 与 `lint` 一样是 `all` 的前置，失败即构建失败。
3. **三份 pad 合并成 `console_write_padded()`**：shell/proc/paging 以前各有一份
   一模一样的实现。
4. **把"系统调用全程 IF=0"变成显式约定**：`idt_gate_is_interrupt()` + `syscall_init()`
   自检 + 启动自检行 `int 0x80 (DPL 3, IF=0)`。全系统"不需要锁"的论证都建立在
   这一条上，以前只写在注释里。
5. **拆 proc.c**（608 行 → 476 行 + 115 行）：文件表与堆搬到
   `kernel/proc/proc_file.c`，PCB 通过 `kernel/proc/proc_internal.h` 共享
   （对外仍只有 `proc.h`）。

结果：最大内核文件 476 行（`kernel/proc/proc.c`）/ 16.5 KB，没有超过 20 KB 的源文件；
回归 117/117 不变（说明拆分是纯移动）。

### 阶段 12 — M6b：增量写、fd 写模式与流式复制 ✅ 已完成

- **文件系统**：`fs_create()`（新建/清空）与 `fs_write_at(path, offset, data, len)`。
  只支持"覆盖"与"追加"（offset ≤ 当前大小），中间挖洞直接拒绝——FAT 没有 sparse。
  内部按扇区读-改-写，跨扇区/跨簇自动拆分，需要时扩簇并更新目录项大小。
  为此把"重写短名条目"提成 `update_entry()`（改名与写大小共用）。
- **进程层**：`proc_file_t` 加了 `writable`；`proc_fd_open_mode()` 在写模式下先
  `fs_create()` 清空目标，`proc_fd_write()` 按 fd 位置写并推进 offset/大小。
- **系统调用**：`SYS_OPEN` 的 flags 生效（bit0 = 写），新增 `SYS_PWRITE`(8)。
  用户缓冲照样过 `paging_user_range_ok()`。
- **程序**：`cp.exe` 改成 4 KiB 流式复制（不再需要把整个文件读进堆）；
  新增 `grep.exe`（按行过滤，手写子串匹配，退出码 0 = 有命中）。
- **测试**：`ls_count` 8 → 9；新增 10 条用例（流式复制、复制后可 grep、
  grep 命中/未命中、清空语义）。回归 117 → 127 项。
- 顺手修掉测试工具的一个静默 bug：`Send-Line` 用 `switch -regex` 判断字符，
  而 PowerShell 的正则**默认不区分大小写**，于是 'D' 落进 `[a-z]` 分支、
  被当成键名 `D` 发给 QEMU（QEMU 只认小写）——**大写字母从来没被真正敲进去过**。
  改成 `-cmatch` 并映射成 `shift-d`。

### 阶段 13 — 用户侧 libc 第一批（纯函数） ✅ 已完成

- `string.c` 补齐 `strncpy/strncat/strnlen/strchr/strrchr/strstr/strtok/strcasecmp/strncasecmp`；
  新增 `ctype.c`（11 个分类/转换）与 `stdlib.c`（`atoi/atol/strtol/strtoul/abs/labs/qsort/bsearch`）。
- 分层原则写进了头文件：**纯函数（string/ctype/stdlib）不 include syscall.h**，
  于是能被主机侧单测直接链接；`printf.c`/`malloc.c` 依赖 `int 0x80`，只能在 QEMU 里验。
- 单测从 41 条涨到 80 条（字符串、字符分类、数字解析、排序与二分查找）。
- `strdup` 放 `malloc.c`（它要堆），这样 `string.c` 保持纯净。
- 程序链接加 `-ffunction-sections` + `--gc-sections`：libc 整份链接时只保留用到的
  函数，程序体积反而比补 libc 之前小（`cat.exe` 8.7 KiB）。
- 新增 `sort.exe`：`run sort.exe 5 3 9 1 -2` → `-2 1 3 5 9`，端到端证明
  atoi + qsort + printf 在 ring 3 里都能用；`grep.c` 的手写匹配换成 `strstr`。
- 回归 127 → 128 项。

剩下的 libc 批次（未做）：格式化输出（`snprintf/sprintf/vsnprintf`）、
`fopen/fread/fwrite/fgets` 文件流、`stdin/stdout/stderr` 与 `getchar`、`errno`。

### 阶段 14 — 用户侧 libc 第二批：格式化输出 ✅ 已完成

- 把 `printf` 的格式化逻辑抽成 `userlib/format.c` 里的**纯函数**
  `format_run(write_cb, ctx, fmt, va_list)`：它不认识控制台也不认识数组，
  每产生一段字节就交给回调。
  * `printf.c` 传"攒满 512 字节就 `sys_write`"的回调 → 流式，不截断；
  * `format.c` 自己用"塞进定长数组"的回调实现 `vsnprintf/snprintf/sprintf`
    → 按 C 标准截断，返回值是"本应写多少"。
- 格式能力：`%d %i %u %x %c %s %p %%`、`l` 修饰（32 位）、宽度、`0` 零填充、
  `-` 左对齐；`%s` 传 NULL 输出 `(null)`；`%05d` 的负号在前（`-0042`）。
- 单测 80 → 95 条（截断语义、宽度/对齐、NULL、`%p`、`capacity 0`）。
- 程序侧示范：`hello.exe` 里 `snprintf` 拼一行再打印（`snprintf: ok 00042 beef`）。
- 顺手修掉一个体积坑：`userlib/*.o` 之前**没有**按函数分节（只有 `programs/`
  有），于是 `--gc-sections` 无从下手、整个 libc 被拽进每个程序。加上
  `-ffunction-sections -fdata-sections` 后程序体积回落（`cat.exe` 10.4 KiB、
  `spin.exe` 10.4 KiB，之前一度到 13 KiB）。
- 回归 128 → 129 项。

### 阶段 15 — 用户侧 libc 第三批：错误码、退出与常量头 ✅ 已完成

- `userlib/errors.h` 把内核的负错误码镜像成 `ULIB_ERR_*`，`errors.c` 提供
  `errno` 与 `strerror()`（负号可有可无，认不出的返回 "unknown error"）。
- **数值冲突是内核现有设计**（-1 同时是 NOT_FOUND / SYS_ERR_INVALID / PROC_ERR_SLOT），
  strerror 按"最常见的那层含义"给一句话，并在头文件里写明。要彻底解决得给每个模块
  分一个百位段——不在这一批里。
- 镜像值不能漂：`tools/unit_test.c` 同时包含内核头与 `errors.h`，逐条断言
  `ULIB_ERR_NOT_FOUND == FS_ERR_NOT_FOUND` 等 12 组；内核改了数值忘同步，构建直接红。
- `process.c`：`exit()`（调 `SYS_EXIT`）与 `abort()`（打一行 "abort" 后以 134 退出）。
- 常量头：`limits.h`（32 位 int/long、`PATH_MAX`/`NAME_MAX` 与内核一致）与
  `stddef.h`（转出 `types.h`，提供 `offsetof`）。
- 系统调用包装在失败时登记 `errno`（存负码），程序可以直接 `strerror(n)`。
- 程序侧示范：`cp.exe`/`grep.exe` 的错误信息改成 "%s: %s" + `strerror()`。
- 单测 95 → 114 条；回归 129 → 130 项。

### 阶段 16 — malloc 升级成 free list + 错误码分段 ✅ 已完成

**A4：分配器**。`malloc` 原来是 bump 分配器、`free` 是空操作——反复 open/close 或
长跑程序会让堆单调上涨。现在：

- `userlib/alloc.c` 是**纯函数**的区域分配器：物理有序双向链表、首次适配、
  剩余够一个块头 + 16 字节就切分、释放时与左右邻居合并、`magic` + 范围检查抓
  野指针与重复释放。块头 16 字节（32 位下 magic/size/prev/next），空闲位记在
  size 最低位（载荷按 8 字节对齐）。
- `malloc.c` 只在不够时 `sys_brk` 扩一段（首次 32 KiB，之后按需），再
  `alloc_expand()` 接到分配器尾部；`alloc_expand` 要求新段**紧邻**，否则拒绝
  （块的"物理相邻"假设不能被断开）。
- 单测 16 条：对齐、切分、两侧合并、洞不是大块、重复释放、野指针、统计口径、
  追加区域。`hello.exe` 里加了 `free reuse: yes` 的端到端验证。

**技术债：错误码分段**。以前各模块都从 -1 开始编号，`-1` 同时是
FS_ERR_NOT_FOUND / SYS_ERR_INVALID / PROC_ERR_SLOT，`strerror()` 只能猜。现在：

- 文件系统 -101..-110、系统调用 -201..-203、进程 -301..-304、程序加载 -401；
- `userlib/errors.h` 镜像同步，`strerror()` 一对一翻译；
- 单测里 12 组 `ULIB_ERR_* == FS_ERR_*` 的对拍保证不漂；
- 回归 131 项全过（错误文案没变，只有数值变了）。

### 阶段 17 — M7：高内存窗口与大页框池 ✅ 已完成

- `frame.c` 重写：遍历 E820 收集**所有** 1 MiB 以上的可用段（跳过保留空洞），
  上限 256 MiB；两张位图（usable / used）区分"属于池子"与"已分配"，
  `frame_free` 才不会把不存在的地址当成空出来的页框。QEMU 128 MiB 下 32480 页框。
- 高内存窗口：`0xF0000000` 起 4 MiB、1024 个槽位，
  `paging_window_map(slot, frame)` / `paging_window_unmap(slot)`；窗口页表在
  `.bss` 里、所有地址空间共用（用户页目录建时拷这一项）。
- **页表与数据页分池**：页目录/页表必须来自 1–4 MiB（`frame_alloc_low()`），因为
  内核直接拿页框号当指针写 PTE；镜像/栈/堆可以从任何地方分配，经窗口清零。
- `PROC_MAX` 8 → 16，`PROC_HEAP_LIMIT` 512 KiB → 3.4 MiB。
- 启动自检改成 `physical frames: 32480 frames, 127 MiB pool`；
  `paging` 自检加到 26 项，新增"占住低池直到拿到 >4 MiB 的页框，窗口写入-解除-
  重映射-读回"这条，是内核真的用上高内存的直接证据。
- 回归 131 项全过（`info`/`ps`/帧计数的断言改成动态）。

### 阶段 18 — 终端回看改进 ✅ 已完成

- **逐行滚动**：`Shift+Up / Shift+Down` 一行一行退（方向键不带 Shift 才是命令历史）。
- **翻屏**：PageUp/PageDown 一屏 23 行；`Home` 跳到历史最开头，`End` 直接回实时视图。
- **历史 128 → 256 行**（40 KiB .bss，约 10 屏）。
- **回看时后台输出不抢屏**：以前 `console_putc` 一进来就 `snap_to_live`，后台进程
  一打印就把回看顶掉。现在输出照常进历史，只把 `view_offset` 跟着推、`new_lines` 记数，
  状态条追加 `(+N new)`；敲任意字符（或 End）才回实时视图——因为回显必须写在
  可见的那一屏上，所以"按字回实时"是故意的。
- 新增 `tick <行数>` 命令：每 ~30 ms 打一行。它是这个特性的**测试夹具**——别的命令
  一瞬间打完，按键根本赶不上；有了它 `scroll_sticky` 用例才稳定（断言状态条出现 `new)`）。
- 顺手修一个真实缺陷：**分页提示会吃掉预输入**。以前 `-- more --` 等着的时候敲的
  字符会被提示丢掉（自动化里表现为"下一条命令少了几个字"）。现在非翻页键会被
  `keyboard_ungetc()` 退回队列，分页结束，字符留给下一条命令。
- 截图：`docs/screenshots/14-sticky-scroll.png`、`15-line-scroll.png`。
- 回归 131 → 134 项。

### 阶段 19 — B2：按需分页 ✅ 已完成

- 栈与堆改成**预留**：PTE 只有 `PAGE_SOFT_RESERVED`（软件位 bit9）+ USER，没有
  PRESENT。`#PF` 里的 `paging_fault_in()` 把它兑现成真页框（分配、窗口清零、
  置 present|rw|user），然后原指令重跑。
- `isr_handler_t` 从"返回 void"改成"返回 int"：1 = 已处理，让派发器直接返回、
  iret 重跑。以前异常处理完一律杀程序/停机，处理器没有表达"我修好了"的渠道。
- 区间检查改看原始 PTE（`raw_entry()`）：`paging_lookup()` 对不存在的页返回 0，
  会把预留页一刀切判死。
- 内核态也会碰到预留页（`sys_read` 直接写用户缓冲），所以 `paging_fault_in()`
  不区分 CPL；预留位只存在于用户窗口的 PTE 上，内核别处的 #PF 仍然 panic。
- 效果：`cat.exe` 从 22 个页框降到 7–9 个（`ps` 里能看到），`info` 显示 9/32480。
- `paging` 自检 25 → 26 项（预留 → 兑现 → lookup 命中）。
- 回归 134 项全过。

### 阶段 20 — C1：用户侧文件流 ✅ 已完成

- `userlib/file.c`：4 槽静态池的 `FILE`，512 字节缓冲，`fopen/fclose/fgets/fputs/
  fgetc/fputc/fread/fwrite/fflush/ftell/feof/ferror`；`stdout`/`stderr` 是控制台流
  （行缓冲：换行就刷、写满也刷）。`fopen` 失败会置 `errno`。
- 没有 `fseek`：内核还没有 SEEK 系统调用，只有 `ftell` 可用；`stdin` 也没有——
  键盘要等管道/终端那一批（D2）。
- `cat.exe` 改用 `fopen/fgets/fputs`：读一个 2.9 KiB 文件从"几百次 sys_read"
  降到 6 次（每次 sys_read 都要解析路径 + 查簇链，缓冲把它摊薄了）。
- 新增 `wc.exe`：`fread` 分块统计行/词/字节，`ftell` 顺带验证位置推进。
- 回归 134 → 136 项（`libc_wc`、`libc_wc_missing`），`ls_count` 10 → 11。

### 阶段 21 — D1：管道与阻塞（进行中）

拆成三步，每步都能独立构建、独立验证：

- **D1a 管道对象** ✅ `kernel/core/pipe.c`：4 槽 × 512 字节环，读写引用计数；
  读返回 0（暂时没数据）/ -1（EOF）/ -2（无效），写返回 0（满）/ -1（无读者）。
  启动自检覆盖：往返、写满、长度为 0 的读、EOF、两端关闭后槽位回收。
  它**不认识进程、不阻塞**——这样语义可以先用自检钉死。
- **D1b 进程侧接线**（下一步）：PCB 加 `pipe_in/pipe_out`，`SYS_PIPE`、
  `SYS_DUP2`，`SYS_WRITE` 按 `pipe_out` 分流（-1 = 控制台），`SYS_READ_IN`
  从 `pipe_in` 读；进程退出时释放它持有的两端（引用计数）。
- **D2 stdin** ✅ `SYS_READ_IN` 在没接管道时逐字符读键盘（回显、退格），用户侧
  `getchar()`/`gets()`；`programs/ask.c` 是端到端例子。关键坑：等待时必须
  `sti; hlt; cli`，否则 IF=0 的系统调用里键盘 IRQ 永远进不来。
- **D1c 分流、阻塞与 `|`** ✅ `SYS_WRITE` 按 `pipe_out` 分流；读空/写满时用新增的
  `proc_yield()` 协作让出（`proc_idle()` 只对 pid 0 生效，用户进程调用它是空操作——
  这是必须新增的原因）；`proc_wait_pid()` 抽出来给管道两边等；shell 解析
  `run a.exe | b.exe`；`cat`/`grep` 支持无参数读 stdin。回归用例 `pipe_grep`：
  `run cat.exe docs/notes.txt | grep.exe identity`。
- **补丁**：`grep.exe` 从管道读时把 `-1` 当成错误（`strerror(-1)` → `unknown error`），
  实际 `SYS_READ_IN` 的 `-1` 是"对端已关闭"即 EOF；改成 `count == -1` 时 `break`，
  并给 `pipe_grep` 加 `absent = "unknown error"`、新增 `pipe_status` 断言
  `pipeline: status 0 | 0`。`|` 用 **Shift + `\`** 输入（扫描码 0x2B，键盘驱动
  的 Shift 映射本来就支持），shell 分词要求 `|` 两侧有空格。

### 阶段 22 — F1：VBE 图形控制台（F1a–F1d 全部完成）

目标：把 80×25 文本模式换成像素 framebuffer，同时**不破坏**现有 143 项回归。

关键决策：**像素模式下内核自己保留一份 80×25 的字符网格**（`display` 层的 shadow），
回归脚本读它而不是读显存——像素屏没法做 OCR，否则整套测试就得重写。

#### 实现结果（F1a，已完成）

1. **先按计划走 BIOS VBE，失败并放弃**：stage2 里 `int 0x10/4F00` 返回成功（AX=0x4F），
   但信息块里签名读出来是 `VSTA` 而不是 `VESA`/`VBE2`，`VideoModePtr` 指向的列表
   也没有一项能通过校验。预填 0xAA 再读证明了 BIOS 确实写了那块内存——只是字段与
   我们读的偏移对不上。继续猜偏移没有价值，这条路停在这里。
2. **改走 Bochs/QEMU dispi 接口**：IO 端口 0x1CE（索引）/ 0x1CF（数据）。
   新增 `kernel/drivers/vbe.c` + `kernel/include/vbe.h`：
   - `vbe_probe()` 读索引 0 的 ID，`0xB0C0..0xB0CF` 才算有接口（QEMU 给 `0xB0C5`）；
   - `vbe_set_mode(w,h,bpp)` 已经写好但 **F1a 不调用**：先关、改尺寸/色深、再带
     LFB 位打开。开着改分辨率会让 QEMU 用旧 pitch 扫，画面撕成斜条；
   - `vbe_framebuffer()` / `vbe_pitch()` 供 F1b 取基址与行宽。
3. **引导器回到原职责**：`boot.asm` 只做 E820 + A20 + GDT；`boot_info` 仍是四个字段，
   不做 VBE 布局断言（`check_layout.py` 不用改）。
4. 启动行：`[ ok ] vbe: bochs dispi id 0xb0c5 (available, not set)`；没有 dispi 时
   `[warn] vbe: no dispi interface (text only)`，显示留在文本模式。
5. 回归：新增 `boot_vbe`（142 → **143 项**），并加进 `-Fast` 的跳过名单。

**代价/边界**：dispi 是 Bochs/QEMU/VirtualBox 的扩展，不是标准 BIOS VBE 接口。
真实硬件上需要回到 `int 0x10/4F0x`（或 VGA 硬件寄存器）——本项目以 QEMU 为准，
这条留作已知限制。

#### 实现结果（F1b，已完成）

1. **新增 `kernel/drivers/display.c` + `include/display.h`**：接口只有"字符单元"和
   "一屏 2000 个单元"——`display_blit/blit_line/put_cell/clear/set_cursor`，外加
   `display_kind()`。`console.c` 里再没有一处直接触碰 0xB8000 或 CRTC。
2. **两种后端**：`text` 就是原来那套 VGA 逻辑搬过去；`framebuffer` 用 dispi 切
   1024×768×32，把 8×16 字形画成 640×400 居中（左 192、上 184），颜色查标准 16 色
   → 0x00RRGGBB 的映射表。
3. **LFB 基址必须从 PCI 配置空间取**（class 0x0300 的 BAR0）。dispi 的 0x0A 索引
   在 QEMU 上返回的是 framebuffer **大小**（16 MiB），当基址用会写到 0x01000000，
   屏幕全黑——这是 F1b 卡得最久的一处。
4. **字符网格镜像是测试接口**：0xB8000 在 VBE 模式下不再是普通内存，所以镜像由
   内核自己维护。现行实现是 `.bss` 符号 `g_display_mirror`（早期曾用固定地址
   0x80000/0x83000，后因保留区被 `.bss` 长进来而废弃，见阶段 25 的镜像重叠坑），
   两种后端都写。`tools/smoke_test.ps1` 的 `Save-Screen` 从 `build/layout.json`
   读符号地址，143 项用例因此**一套断言跑两种后端**。
5. 启动自检新增 `[ ok ] display: text 80x25` / `[ ok ] display: framebuffer 1024x768x32,
   80x25 cells`；`vbe` 那行顺带报 LFB 基址。
6. 切换时机在 `paging_init()` 之后（framebuffer 要映射），切完 `console_redraw()`
   用 shadow 重画，所以开机横幅不会丢。

**已知局限（F1c 已解决）**：F1b 交付时像素模式没有光标、滚屏是整屏重画。

#### 实现结果（F1c，已完成）

- **块状光标**：`display_set_cursor()` 在像素后端把整格反色（`invert_cell()` 对调属性
  前后景），`display_tick()`（`time.c` 每拍调用）每 50 拍（500 ms）翻转一次。文本后端
  仍是 CRTC 硬件光标。反色只画像素、**不写镜像**，所以回归脚本读到的屏幕里没有光标。
- **按行滚屏**：新增 `display_scroll_up(rows, fill)`。像素后端逐行 `memcpy` 字符区
  （400 行 × 2560 字节）再把最后 `rows` 行填底色，文本后端搬 0xB8000 的单元，两者都
  同步搬镜像。`console.c` 的 `scroll_one_line()` 不再 `blit_shadow()`（整屏 2000 格重画）。
- **状态条**：反色属性本来就有（浅灰底），F1c 修的是另一处——`draw_status_line()` 按
  80 列去读一个 64 字节的缓冲，字符串结尾之后读到栈上的残留字节，状态条右端会冒出
  随机字符（像素模式下看得特别清楚）。
- **自检**：`display_selftest(&checks)`（新文件 `display_test.c`）在**真实后端**上存下
  镜像 → 画图案 → 滚一行 → 整屏滚出 → 恢复原样，共 52 条断言，启动打印
  `[ ok ] display selftest: 52 checks`；回归用例 `boot_display`。
- 验收：回归 144 项（新增 1）；像素模式下光标连拍可见（1.7 s 实心块、1.9 s 空格）；
  回看状态条满宽反色且无杂字符。

**F1d 两种后端的回归矩阵**

- `tools/smoke_test.ps1` 新增 `-Mode text|vbe`（默认 `vbe`）：`vbe` 起 QEMU 时加
  `-vga std`（有 dispi，内核切 1024x768 像素模式），`text` 用 `-vga cirrus`
  （没有 dispi，`vbe_probe()` 失败，内核留在 80x25 文本）。
- 新增用例 `boot_mode`：按模式断言 `display: text` 或 `display: framebuffer`。
  其余 144 条两种模式通用——读屏走的是内核字符网格镜像 `g_display_mirror`（地址
  由 `build/layout.json` 提供），与后端无关，这也是 F1b 把"镜像"和"显存"分开的回报。
- 验收：**145 项在 vbe 与 text 两种模式下都绿**（FAT32 盘）。

#### 实现结果（F1d，已完成）

- 只动测试脚本与文档，内核零改动。
- 踩到的点：`-vga cirrus` 上 dispi 端口读回来不是 `0xB0C5`，`vbe_probe()` 如实
  返回失败，内核安静地留在文本后端——这条路径此前从未被回归覆盖过（F1b 之前它
  是唯一路径，之后就没人走了）。
- 用法写进 `AGENTS.md` §2：改过 `display.c` / `console.c` 就两种模式各跑一遍。

### 阶段 23 — G1：卷一致性与磁盘等待（G1a + G1b）✅ 已完成

原本是"并发与稳健性"的一个想法，动手时拆成两段：先做只读的一致性检查（零风险、
可断言），再动磁盘等待期间的中断状态（真并发收益，但必须先把"不许切进程"这条
不变量立住）。

#### G1a — `fsck`：卷一致性检查（只读）

新增 `kernel/fs/fsck.c` + `kernel/include/fsck.h`，shell 命令 `fsck`。检查四件事：

1. FAT 的多份副本逐字节比对（本项目读只读第 0 份，写的时候全写，所以一旦某次
   掉电就会分叉）；
2. 从根目录走完整个树，每条簇链的合法性：不越界、不循环、同一个簇不被两条链
   引用（cross-link）；
3. 文件大小与链长匹配（`ceil(size / cluster_bytes)`）；
4. 孤儿簇（FAT 里分配了、树里没人引用）与 FSInfo 的空闲计数对拍。

**只读，不修盘**：一个会在检查阶段顺手改盘的 fsck 是最难 debug 的东西。

内存：可达位图在 `.bss` 静态开 16 KiB（`FSCK_MAX_CLUSTERS 131072` 簇 = 64 MiB
数据区，正好是本项目最大的卷），超过就报 `volume too large for the bitmap`。
不能无限开——镜像末端被 0x84000 的 guard page 卡着（§6.10）。

测试：`fstest leak <n>` 故意分配 n 个簇不挂进任何目录项并落盘，`fstest unleak`
再把它们还回去。回归因此可以断言完整的链条：干净 → 漏 2 簇 → 报 2 个孤儿 →
还回去 → 又干净（`fsck_clean` / `fsck_leak` / `fsck_orphans` / `fsck_unleak` /
`fsck_after`），FAT32 与 FAT16 各跑一遍。

踩到的坑（**值回票价**）：第一版 `walk_dir()` 一边遍历父目录一边递归进子目录，
跑出来"1 个目录、8 个文件、194 个孤儿簇"。原因是 `dir.c` 的迭代器共用一份静态
`dir_buffer`——嵌套一层就把父目录的扇区覆盖了，父目录看起来提前结束。改成"先
记下子目录簇号（`FSCK_MAX_CHILDREN 32`），父目录走完再递归"。

#### G1b — 磁盘等待期间开中断 + 调度临界区

改动前：`int 0x80` 全程 IF=0，ATA 轮询也在 IF=0 里跑。一次读盘要等几百微秒到
几毫秒，这段时间键盘中断进不来——PS/2 控制器的缓冲只有十几个字节，快速输入
（或者自动化脚本连发按键）就会丢字符。

改动后：

- `ata_poll()` 用 `cpu_flags()` 保存调用者的 EFLAGS，`cpu_sti()` 打开中断再轮询，
  返回前 `cpu_restore_flags()` 恢复原状（不能假设调用者原本是 IF=1）。
- 等待期间不切进程：`proc_critical_enter()/leave()` 维护一个计数，`proc_tick`
  在计数非 0 时只记时间不切，`proc_resched` 推迟、`proc_yield` 直接返回。
  切走再回来，ATA 的 BSY/DRQ 早就对不上了——搬到的会是别人的数据。
- `ata_read/ata_write` 整体包在临界区里（发命令 → 等 DRQ → 搬扇区 → FLUSH）。
- 新观测点：`info` 里的 `disk i/o: N ticks serviced while waiting`。它为 0 就说明
  等待期间一个节拍都没进来（回到老行为）；`fstest big`（256 簇）之后通常是 7–10。

**这不影响"内核不需要锁"的结论，但改了它的依据**：原来靠 IF=0 排除抢占，现在靠
"临界区里不允许切进程"。两者都要求 0x80 是中断门（`syscall_init()` 有自检），
别改成陷阱门。

### 阶段 24 — /BIN 程序目录与 PATH（已完成）

**做了什么**

1. **程序搬进只读 `/BIN`**：`tools/mkdisk.py` 的 `--src` 支持 `NAME=PATH`（把源目录
   装到盘上的 `NAME/` 下，自动建中间目录）；`Makefile` 用 `--src BIN=$(PROGDIR)`；
   根目录只剩 `DOCS/` 与 `BIN/`。`tools/check_layout.py disk` 断言根只有这两项、
   `BIN` 是只读目录且在盘上全是 `.EXE`（断言根布局时跳过 `.`/`..`，第一版就忘了）。
2. **只读目录真正生效**：原来只检查被删/被改的**条目**自身有没有只读位，目录的
   只读位根本不看。现在 `create_entry` 前检查目标父目录、`delete_entry_by_path/
   make_directory/remove_directory/rename_entry` 检查父目录（rename 还查源父目录），
   新错误码 `FS_ERR_READONLY_DIR = -111`（FS 段排到 -110 之后，`userlib/errors.h`
   镜像与单测对拍同步）。根目录不设只读，所以 `write a.txt`、`mkdir`、`fstest` 照旧。
3. **shell PATH**：新文件 `kernel/shell/shell_path.c`。`path [dir;dir...]` 内置命令
   （打印/设置，每项必须是已存在的绝对路径目录，最多 4 项，运行期生效不落盘，
   默认 `/BIN`）；`shell_resolve_program()` 含 `/` 走路径解析，否则按 PATH 依次
   试 `name` 与 `name.exe`；`shell_run()` 的命令解析顺序变成"内置命令 → PATH 程序
   → `unknown command`"；`run`/`spawn` 也接受裸名；隐式执行与 `run` 共用
   `shell_run_program()`（内含管道拆分与校验）。`find_command` 改用 `strcasecmp`
   ——原来 `ECHO` 会答 `unknown command`，和路径的忽略大小写不一致。
4. **顺带修**：`rename_entry` 同路径（含只改大小写）直接返回成功，不再删掉再建
   （原来中途失败会丢数据）；管道校验明确报 `missing program before '|'`、
   `missing program after '|'`、`only one pipe is supported`。

**踩过的坑**

- 管道左段是否为空的不能写 `bar == start + 1`：隐式执行时 `start = 0`，
  `hello | grep` 的 `bar` 也是 1，合法的管道会被当成"缺左程序"。改成先看
  `argv[start]` 本身是不是 `"|"`。
- 只读目录的检查必须在**改动盘之前**做（`create_entry` 是提交点，但删条目的
  路径更早改盘），所以全部放在解析出 `dir_cluster` 之后、任何写操作之前。
- `fsck` 的 `mkdir`/`write` 测试用例不能放到 `/BIN` 下造错，只读目录会直接把
  它们挡掉——造错用例仍留在根目录（`fstest leak` 不经过目录项）。

**验证**：`mingw32-make -j8` 零警告；`unit` 133 条；`smoke_test.ps1 -Fast`
（168 项）两套盘全过；新增用例 `ls_bin/bin_mkdir/bin_write/bin_rm/bin_mv/
path_show/path_bad/path_rel/cmd_case/bin_bare/bin_bare_arg/bin_run/pipe_bare/
pipe_bare_status/pipe_noleft/pipe_noright/pipe_two`，`ls_count` 期望改成
`2 entries`（根目录现在 DOCS + BIN）。

### 阶段 25 — 补全用户侧 libc（已完成）

**做了什么**

1. **纯用户侧**：`string.c` 补 `memmove/memchr/strpbrk/strspn/strcspn/strtok_r`；
   `ctype.c` 补 `iscntrl/isgraph/isblank/isascii/toascii`；`stdlib.c` 补
   `rand/srand`（15 位 LCG，`RAND_MAX=0x7FFF`）；新增 `userlib/errno.h`——`E*`
   宏直接映射到负的 `ULIB_ERR_*`（**errno 变量本身早就有**，在 `errors.c`），
   并加 `ULIB_ERR_INVAL/RANGE/DOMAIN`（-501..-503）；`alloc.c` 加 `alloc_size()`，
   `malloc.c` 加 `calloc()`（溢出检查）与 `realloc()`（新块 + 拷贝 + 释放）；
   `process.c` 加 `atexit()`（32 个槽）、`getenv()`（恒 NULL）、`system()`（恒 -1，
   errno=INVAL；NULL 返回 0）、`abort()` 直接 `sys_exit(134)`；`crt0.asm` 改成
   `_exit(main(...))`，这样 main 返回也会跑 `atexit`。
2. **stdio 重写**（`userlib/file.c`，971 行）：`fopen` 支持 `r/w/a/r+/w+/a+`（`b`
   忽略，映射到 `SYS_O_*`）；`stdin/stdout/stderr` 是真正的 `FILE*`（stdin 走
   `sys_read_in` 回显，stdout 行缓冲、stderr 不缓冲）；`fseek/rewind/fgetpos/
   fsetpos/ftell`（`SEEK_SET/CUR/END`，走 `SYS_SEEK`）；`ungetc`；`setvbuf`
   （`_IOFBF/_IOLBF/_IONBF`）；`remove`/`rename`（`SYS_DELETE`/`SYS_RENAME`）；
   `tmpfile`（根目录 `TMPnnnn.TMP`，**不自动删除**）；`fread/fwrite` 的
   `size*count` 语义与溢出检查；`feof/ferror/clearerr`；`getc/putc` 是函数
   （`userlib.h` 里声明）。`printf.c` 加 `fprintf/vfprintf/perror`；`format.c`
   抽出回调式 `format_run()`，修 `%X` 大小写与 `INT_MIN` 取负。
3. **内核新系统调用**：`SYS_SEEK=12`、`SYS_DELETE=13`、`SYS_RENAME=14`、
   `SYS_TIME=15`、`SYS_TICKS=16`。`SYS_OPEN` 的 flags 变成
   `SYS_O_RDONLY/WRONLY/RDWR/ACCESS/CREAT/TRUNC/APPEND` 位组合（旧值 `1` 特判成
   WRONLY|CREAT|TRUNC 保持兼容）；`proc_file_t` 加 `readable`；
   `proc_fd_open_flags()`/`proc_fd_seek()`；读写按打开方向返回 `FS_ERR_ACCESS`。
   `rtc_unix_time()` 把 RTC 当 UTC（年份 2000..2099，>2038-01-19 返回 -1）。
4. **time**：`userlib/time.c`（纯函数：`difftime/gmtime/localtime/mktime/asctime/
   ctime/strftime`，1970..2100 UTC，无时区/DST）与 `timesys.c`（`time()`=`SYS_TIME`，
   `clock()`=`SYS_TICKS`，`CLOCKS_PER_SEC=100`）。
5. **math + FPU 上下文**：`userlib/math.c` 用 x87 实现 27 个 double 函数 + 11 个
   float 子集（无 libm/libgcc 依赖，`nm -u` 为空；0–2 ulp，大参数三角未做
   Payne–Hanek，|x|>1e9 会丢有效位）。内核 `switch.asm` 加 `fpu_save/fpu_restore/
   fpu_init_state`，进程控制块 `fpu_state[112]`，`sched_switch_to()` 每次切换
   保存/恢复；`main.c` 启动用户态前清 CR0.EM/TS、置 MP；内核编译加 `-mno-80387`
   （只加给内核，用户程序仍可用 x87）。
6. **signal**：`userlib/signal.c` 只做同步 `raise()`（同进程调用 `signal()` 注册的
   处理器；`SIG_DFL` 以 128+n 退出、`SIG_IGN` 忽略、`SIG_ERR` 表示非法）。
7. **示例程序** `programs/libctest.c`：逐项自检 string/ctype/stdlib/stdio/time/
   math/signal，最后打印 `libc failures: N`，`atexit` 打印 `atexit ran`，返回码
   42；smoke 新增 5 条用例（`libctest_run/exit/atexit/time/math`）。

**没做 / 边界**：线程、`fork`/`exec`、socket、异步信号投递、locale、浮点 printf
格式（`%f/%e/%g`）；`tmpfile` 不自动删除；`time_t` 32 位；`clock()` 是 uptime
节拍不是进程 CPU 时间；`system()` 没有子 shell。

**踩过的坑 / 注意**

- 旧的 `SYS_OPEN` 只有 bit0 = 写，写模式打开时会 `fs_create()` 清空；新位语义下
  裸 `1` 若当 `O_WRONLY` 就变成"不建不清"——所以 `flags == 1` 按旧语义特判成
  WRONLY|CREAT|TRUNC。只读的已存在文件被写模式打开返回 `FS_ERR_ACCESS(-107)`；
  `/BIN` 里新建仍是 `FS_ERR_READONLY_DIR(-111)`。
- x87 寄存器必须按进程保存：`fnsave` 写 108 字节（结构体留 112）；不打开 FPU
  （CR0.EM/TS、MP 置位）用户第一条浮点指令就 `#NM`；内核加 `-mno-80387` 防止
  内核代码悄悄改用户 x87 状态。
- `crt0` 原来直接 `int 0x80` 退出，不跑 `atexit`，改成调用 `_exit`。
- `-mno-80387` 只能给内核的 `CFLAGS`，加在全局会让 `userlib/math.c` 编不过。
- `tmpfile` 不记录 unlink 列表，`fclose` 不删文件（`userlib.h` 注释已同步）。
- `clock()` 语义是系统 uptime 而不是进程 CPU 时间（内核只记了全局节拍）。
- `raise(SIG_DFL)` 直接 `sys_exit(128+n)`，不走 `atexit`。
- `math.c` 1333 行，超出单文件 120–400 行的约定（38 个函数 + 内联汇编集中一处，
  暂未拆）。
- **显示镜像 0x80000 撞上内核 `.bss`**：`fpu_state[112]` 等新增字段让内核 `.bss`
  末端长到 0x80B24，`tick_count`（0x80B20）正好落在字符镜像 0x80000--0x80FA0 的
  第 17 行；滚屏/整屏 blit 写镜像时把 `tick_count` 写成屏幕单元，`tick` 等待循环的
  `target - time_ticks()` 变成几十万拍，`scroll_live` 卡在 `tick 40/200`（EIP 在
  `cmd_tick`/`proc_idle`，IF=1，IRQ0 仍在走）。修复分三步：第一步把镜像先迁到
  固定地址 0x83000 并加两条断言（内核末端不得超过 `DISPLAY_MIRROR_BASE`，镜像
  末端不得超过 `KERNEL_STACK_GUARD`）；第二步把镜像彻底改成普通 `.bss` 符号
  `g_display_mirror`（`display.h`/`display.c`），`check_layout.py` 从 ELF 符号表
  读地址与大小并写入 `build/layout.json`，`smoke_test.ps1` 不再写死任何地址，
  只验证符号位于 `.bss`、大小等于 `DISPLAY_MIRROR_BYTES`、末端不越过 guard；
  第三步在构建期用 objcopy 剔除扁平镜像里无用的 PE `.idata/.reloc`（连同对齐
  空隙回收约 8.7 KiB），并要求镜像末端距 guard 至少 4 KiB 余量。教训：固定地址
  保留区是隐式布局约定，迟早被 `.bss` 长进来；地址必须从符号表/布局产物生成。

**验证**：`mingw32-make -j8` 零警告；`unit` 173 条（新增 time/日期与 alloc_size
断言）；QEMU 里 `run libctest` → `libc failures: 0` / `atexit ran` / 退出码 42；
`smoke_test.ps1 -Fast`（161 项）两套盘全过；新增用例 `libctest_run/libctest_exit/
libctest_atexit/libctest_time/libctest_math`。

**布局收尾（2026-12-15）**：字符镜像改为普通 `.bss` 符号 `g_display_mirror`；
`check_layout.py` 从 ELF 符号表读取地址/大小并生成 `build/layout.json`，
`smoke_test.ps1` 从该文件取地址；构建期剔除 PE `.idata/.reloc`（回收约 8.7 KiB）
并要求镜像末端距 guard 至少 4 KiB 余量。验证：`mingw32-make -j8` 零警告，
`unit` 173 条通过；目标五条滚动用例在 vbe 与 text 两种显示后端均通过。

**管道/内置命令补丁（2026-12-16）**：内置命令以前命中后直接执行 handler，
`cat a | wc` 里的 `| wc` 被静默吞掉。现在 `shell.c` 对除 `run` 外的内置命令
检查 `|`：PATH 上有同名外部程序就转交 `shell_run_program()`，否则明确报错。
用户态 `programs/cat.c` 改名为 `programs/more.c`（`/BIN/more.exe`），避免与
内置 `cat` 同名；`wc.exe` 省略文件参数时从 stdin/管道读（用法与 `grep.exe`
一致，输出 `<stdin>`）。回归脚本里的 `cat.exe` 引用同步改为 `more.exe`。
同时修正 `SYS_READ_IN` 键盘路径的双重回显：只有 `length == 1` 的
`getchar()`/`gets()` 由内核回显并处理退格；`more` 这类批量读不再由内核回显，
否则内核回显一次、程序再写一次，无参数 `more` 会显示成 `ee`。
shell 提示符改为显示当前路径：`system:/docs> `（`cd` 后实时变化，根目录为
`system:/> `）。

## 8. 附录

### A. 程序 ABI 速查

现在（M5a-1 之后的 PE32）：

```
编译: gcc -m32 -ffreestanding -fno-pic -fno-stack-protector -nostdlib -fno-common \
          -fno-tree-loop-distribute-patterns -mno-sse -mno-mmx -O2 -fno-toplevel-reorder \
          -Ikernel/include -c myprog.c -o myprog.o
链接: ld -m i386pe --image-base=0x400000 -e _program_entry -o build/programs/myprog.exe myprog.o
运行: system> run myprog.exe
```

- 加载器只接受 `ImageBase == 0x400000` 的 PE32（不实现重定位，`.reloc` 忽略）；
  第一个节区从 `0x401000` 开始，入口由 `AddressOfEntryPoint` 给出。
- `.bss` 由 `VirtualSize > SizeOfRawData` 表达，内核补零——不再需要 objcopy 物化。
- 入口签名仍是 `void program_entry(void)`，不能 `return`；系统调用有
  `exit`/`write`/`open`/`read`/`close`。
- M5a-2 之后入口会变成 `crt0`：`_start` → `main(argc, argv)` → `sys_exit(返回值)`。

### B. 内存布局

现在（阶段 6 之后，括号里是页表中的权限）：

```
0x00400 boot_info      0x05000 E820 表
0x07C00 stage1         0x07E00 stage2
0x09000 内核镜像（含 .bss：GDT/TSS、IDT、页表、16 KiB 用户态入口栈）  supervisor rw
0x84000 内核栈 guard 页 —— 不映射
0x85000 内核栈（44 KiB，顶 0x90000 向下生长）                supervisor rw
0xB8000 VGA 文本缓冲      0xA0000 字形 plane 2 窗口           supervisor rw
0x100000 以上 —— 无页表项
0x400000 程序镜像（≤512 KiB）                                user rw
0x480000 以上 —— 无页表项（程序越界即 #PF）
0x7EF000 用户栈 guard 页 —— 不映射
0x7F0000 用户栈（64 KiB，顶 0x800000）                       user rw
```

页目录在 `0x20000`、内核页表在 `0x1F000`、用户页表在 `0x1E000`（都在 .bss 里，
`check_layout.py` 断言它们 4 KiB 对齐）。`paging` 命令打印的就是这张表，
只不过它是从页表里扫出来的，不是把上面这段抄一遍。

### C. 命令现状与目标

| 命令 | 现在 | 阶段 |
|------|------|------|
| `help` | usage 表 + `help <cmd>` | 5 ✅ |
| `ls` | 支持路径，标只读，每页 20 条 | 5 ✅（默认列 cwd 也做了） |
| `cat` | 每页 22 行，不再截断 | 5 ✅ |
| `write` | ≤511 字节 | 8：配合文件写句柄放宽 |
| `rm` | 文件，只读拒绝 | — |
| `run` | 不校验格式；1 秒时间片，超时退出码 -100 | 7 ✅；9：PE 校验 |
| `mem`/`info` | 可用；`info` 显示变体与空闲簇 | — |
| `paging` | 打印页表实况 + 24 条自检 | 6 ✅ |
| `clear`/`reboot` | 可用 | — |
| `mkdir`/`rmdir` | 可用 | 2 ✅ |
| `cd`/`pwd`/`df`/`echo` | 可用 | 5 ✅ |
| `font` | 切换 8×16 字形，可退回 ROM | 4 ✅ |
| `fstest` | 大文件 / 255 字符名 / 25 文件 / 满盘自检 | 3 ✅、5 ✅ |
| `mv`/`cp` | **无**（要 `fs_rename`） | 未排期 |
| `spawn`/`ps`/`kill`/`reap` | 后台进程、进程表、终止、回收 | 8 ✅ |
| 每进程地址空间 | **无**：共用 0x400000 一处窗口 | 未排期 |

### D. 决策记录

| 决策 | 理由 |
|------|------|
| FAT16/32 用**同一套实现 + 变体参数**，不做两份 | 目录项、LFN、路径解析完全相同，只差 4 处；双份实现会立刻发散 |
| 变体按**簇数**判定，不按分区类型码或 BPB 字符串 | 字符串是格式化工具自己写的；簇数区间是规范里唯一的硬判据 |
| 阶段 3 保留 FAT16 支持 | 旧盘可继续跑，等于免费回滚路径；也顺便验证变体抽象 |
| 盘从 16 MiB 改成 64 MiB / 512 B 簇 | FAT32 要求 ≥65525 簇，16 MiB 无论怎么切都不够 |
| 加 MBR 分区表 | Windows 把无分区表裸盘当"未初始化"；以后要分引导区也需要 |
| MBR 的引导代码是 `cli; hlt; jmp $` | 这是数据盘，万一 BIOS 先引导它，应当原地停住而不是把分区表当指令执行 |
| 只读属性而不是"把文档放进别的目录" | 换目录只降低手滑概率，属性才是强制；且是标准 FAT 语义 |
| 新目录项必须紧接最后一个有效条目 | 目录里第一个 `0x00` 是结束标记；绕过去写会让条目"隐身"（实测过） |
| 缓存一页 FAT 扇区 + 延迟写 FSInfo | 满盘 126,976 个簇 × 6 次扇区操作太慢；降到 1/3 且盘上结果不变 |
| 字体先"换字形"，不先上 VBE 帧缓冲 | 4 KiB 上传 vs 重写 console + boot_info ABI；先拿 90% 的效果 |
| VBE 帧缓冲推迟到 M2 之后 | 需要内存管理支撑，且必须保留文本模式回退 |
| 分页用**恒等映射**，不做"虚拟地址 ≠ 物理地址" | 还没有物理页分配器；恒等映射让"打开 PG 的前后"逐字节等价，风险最小 |
| 内核区只映射到 1 MiB，其余不映射 | 内核地址写错（`0x200000`）立刻变成 #PF，而不是在 32 MiB 处悄悄改掉什么 |
| 内核栈留 guard 页，把栈压到 44 KiB | 溢出从"静默踩内核数据"变成可见异常；代价是 shell/fstest 的大缓冲必须放 `.bss` |
| 页表对齐写进**构建期**断言 | CR3 错位只表现为开机三重故障，没有任何现场可查 |
| `paging` 自检断言"0 failed"而不是条数 | 以后往探针表里加条目不必回来改回归脚本 |
| 用户栈 guard 下面还有 0x7F0000 的映射语义保持 | 栈溢出越界的第一页就是 guard，位置符合"栈顶固定、向下生长"的直觉 |
| 构建用 Makefile 而不是 CMake | 步骤全是自定义命令，CMake 只多一层生成器；`-MMD` + `-j` 已够用 |
| 阶段 7 只做"超时终止"，不做完整调度 | 先消灭"挂死"这一类问题，上下文切换留到阶段 8 与进程表一起做 |
| "线程"就是一份内核栈，切换只换 esp | ring 3 的现场本来就在内核栈上（中断帧 + pushad），搬运寄存器没有意义；`switch_to` 只额外保存 eflags 与被调用者保存寄存器 |
| pid 0 是内核线程（shell），不是特殊路径 | 让 shell 也能被调度、能把 CPU 让出去；否则 `spawn` 出去的程序永远没机会跑 |
| EOI 之后才做切换（`proc_resched`） | 处理函数里切走会绕过 `isr_dispatch` 的 ack，IRQ0 会永远压在服务中且故障静默 |
| 前台 1 秒预算、后台不限 | 前台要保证 shell 一定拿得回控制权；后台是显式的"故意常驻"，用 kill 收 |
| 阻塞式 `wait` 改成非阻塞 `reap` | 没有 Ctrl+C，阻塞式 wait 会被死循环子进程永久卡死，连 kill 都敲不进去 |
| 共用镜像窗口时拒绝加载不同文件 | 静默覆盖另一个正在跑的程序的代码是最难查的一类 bug，宁可当场拒绝 |
| 时间片只统计 ring 3 里的节拍 | 中断打断内核时不检查，永远不会在系统调用中途剪掉内核栈；对死循环两种算法没有区别 |
| 到点必须在 `user_exit()` 之前自己发 EOI | `user_exit()` 直接 ret，不回 `isr_dispatch()`；漏了会让 IRQ0 永远压在服务中，而且键盘照常可用、故障静默 |
