# SYSTEM 实现方案与路线图

> **状态：阶段 0--3 已实施，其余为计划。** 本文汇总 M1 完成后的现状评估、最近三轮
> 讨论的结论，以及 M1.5 → M5 的完整实施方案（设计、改动文件、验收标准、风险）。
> 已实施的阶段都在开头补了"实现结果"一节，记录实际做法与计划的偏差、以及踩到的坑。
> 最后更新：2026-12-12

---

## 0. 一页速览

| 阶段 | 内容 | 主要产出 | 工作量 | 完成判定 |
|------|------|----------|--------|----------|
| **0** | 构建增量化 ✅ | `Makefile` + `tools/check_layout.py` + `tools/mkiso.py` | 已完成 | 改一个 `.c` 只重编一个 TU；改 `.h` 相关 TU 全重编 |
| **1** | 文件系统结构重构 ✅ | `kernel/fs/` 拆成 5 个文件 + 内部头 + 卷几何 | 已完成 | 25 项回归全过，数据盘字节不变 |
| **2** | 文件系统能力 ✅ | 只读属性、`mkdir`/`rmdir`、目录归整 | 已完成 | 随盘文件删不掉；能建/删空目录 |
| **3** | FAT32 + MBR ✅ | 64 MiB 盘、分区表、FAT16/32 双变体、255 字符名 | 已完成 | 7-Zip 报 FAT32；两套盘都过 43 项回归 |
| **4** | 字体 | 上传 Terminus 8×16 字形 | 0.5 天 | 截屏对比确认字形更换且可回退 |
| **5** | 命令与帮助 | `help <cmd>`、`cat` 分页、`cd`/`pwd`、`df` | 1 天 | 回归增到 ~55 项 |
| **6** | **M2 分页** | 页表、用户地址空间、guard page、`#PF` 诊断 | 3–5 天 | ring 3 写内核地址 → 只杀程序 |
| **7** | **M3 定时器/抢占** | PIT 100 Hz、时间片、超时终止 | 2–3 天 | `run` 死循环程序 1 秒内被终止 |
| **8** | **M4 进程** | PCB、上下文切换、每进程内核栈、阻塞 IO | 3–4 天 | `spawn`/`ps`/`wait` 可用 |
| **9** | **M5 ELF32** | ELF 加载器、crt0、最小 libc | 4–6 天 | ELF 程序与平铺二进制并存 |

合计约 21–24 个工作日。阶段 0–5 是"把 M1 做扎实"，阶段 6–9 是 M2–M5 本体。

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
| 中断 | 稳定 | 48 桩 + 0x80 用户门；除 IRQ1 外全屏蔽 |
| 键盘 | 可用 | 扫描码集 1，256 项环形缓冲，满了丢弃 |
| 磁盘 | 可用 | ATA PIO 28 位 LBA，轮询上限 2×10⁶ |
| 文件系统 | **FAT16 + FAT32 读写完整** | 单卷；见 §1.3 与阶段 3 |
| 用户态 | 可用 | 单任务、无抢占、无内存隔离 |
| 控制台 | 稳定 | VGA 文本 80×25，CP437 ROM 字形，仅 ASCII |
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
| ring 3 能读写内核内存 | 无分页，只有特权隔离 |
| 程序死循环 | 无定时器，整机挂死（已实测） |
| 内核自身异常 | 打印现场后停机，无栈溢出检测 |
| 并发 | 无任何锁；键盘 IRQ 与主循环靠"单 CPU + 原子写"侥幸正确 |
| `cat` | 静默截断在 2047 字节（`SHELL_READ_MAX-1`），无分页 |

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
| | 无 `cd`/`pwd`、`cat` 不分页、无 `df`/`echo`/`mv`/`cp` | 5 |
| | 程序不能访问文件、不能带参数、格式不校验 | 8、9 |
| **鲁棒性缺口** | 无分页 / 无内存隔离 / 无 guard page | 6 |
| | 无定时器 / 无抢占 / 死循环挂机 | 7 |
| | 无进程模型 / 无并发原语 | 8 |
| **体验缺口** | 字形 80 年代、根目录杂乱、`help` 太薄 | 4、5 |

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

### 阶段 4 — 字体（0.5 天）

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

### 阶段 5 — 命令与帮助（1 天）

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

### 阶段 6 — M2 分页（3–5 天）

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

### 阶段 7 — M3 定时器与时间片（2–3 天）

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

### 阶段 8 — M4 进程与阻塞 IO（3–4 天）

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

### 阶段 9 — M5 ELF32 与 libc（4–6 天）

**前置条件**：交叉工具链。当前 `ld` 只支持 `i386pe`/`i386pep`，**需要
`i686-elf-gcc`（或 `clang --target=i686-elf`）**，这是本阶段唯一的硬依赖。

**设计**

- 加载器按 `e_ident` 分派：ELF → 解析 `PT_LOAD`（`p_vaddr`/`p_filesz`/`p_memsz`、
  清零 bss、入口 `e_entry`）；否则退回平铺二进制（保持兼容）。
- 链接脚本：用户程序链到 `0x400000`，段按 4 KiB 对齐，`crt0.o` 第一段。
- `crt0`：设栈、调用 `main(argc, argv)`、`sys_exit`。
- 最小 libc：`printf`（格式化解耦自内核 `kprintf`）、`malloc`（基于 `SYS_BRK`）、
  `string.h` 若干函数。
- 配置 `-fno-pic -fno-stack-protector -nostdlib` 等与现在一致。

**验收**：`run hello-elf` 与 `run hello.bin` 并存；ELF 里 `main` 的返回值成为退出码；
`malloc` 能分配 >64 KiB 并读写校验。

---

## 5. 测试策略

| 层次 | 手段 | 何时 |
|------|------|------|
| 构建断言 | `check_layout.py`：链接地址、`kernel.bin` 覆盖、栈顶、分区表自洽 | 每次构建 |
| 静态检查 | `check_ascii.py`（阶段 6 之后可放宽）、`-Wall -Wextra` 零警告 | 每次构建 |
| 单元测试 | 把 8.3 派生、LFN 校验和、路径解析抽成无硬件依赖的函数，用主机 `gcc` 跑一个 `tools/unit_test.c` | 阶段 1 开始引入 |
| 端到端 | `smoke_test.ps1`，25 → 35 → 43 → 55 项；阶段 3 起**两套盘**各跑一遍 | 每阶段 |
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
| 5 | `feat(console): 启动时上传 Terminus 8x16 字形` | 4 |
| 6 | `feat(shell): help <cmd>、cat 分页、cd/pwd、df` | 5 |
| 7 | `feat(mm): 分页与用户地址空间，加 guard page (M2)` | 6 |
| 8 | `feat(time): PIT 定时器与用户程序时间片 (M3)` | 7 |
| 9 | `feat(proc): 进程表、上下文切换与阻塞 IO (M4)` | 8 |
| 10 | `feat(loader): ELF32 加载与最小 libc (M5)` | 9 |

---

## 7. 风险登记

| # | 风险 | 影响 | 缓解 |
|---|------|------|------|
| R1 | Makefile 迁移丢失构建断言 | 高（静默出错） | 断言抽到单一 Python 实现 + "故意破坏"测试 |
| R2 | FAT32 写坏 28 位保留位 | 中（盘不可读） | 先只读、后开写；7-Zip 与 Windows 双验证 |
| R3 | 分区偏移错位 | 高（全部 LBA 错） | `check_layout.py` 解析自己的分区表并断言自洽 |
| R4 | 字体上传在 VMware/真机行为不同 | 低（外观） | 保留备份与开关，先 QEMU 验证 |
| R5 | 分页后漏映射 VGA/键盘相关区域 | 高（黑屏/卡死） | 恒等映射 0–1 MiB，先只加用户区再收紧 |
| R6 | M5 缺少交叉工具链 | 中（阻塞） | 阶段 9 前先装 `i686-elf-gcc` 并验证 `ld -m elf_i386` |
| R7 | 重构期改动叠加导致回归难定位 | 中 | 阶段 1 只搬代码不改行为，行为改动单独提交 |

---

## 8. 附录

### A. 程序 ABI 速查（现状与阶段 9 后）

现在（平铺二进制）：

```
编译: gcc -m32 -ffreestanding -fno-pic -fno-stack-protector -nostdlib -fno-common \
          -fno-tree-loop-distribute-patterns -mno-sse -mno-mmx -O2 -fno-toplevel-reorder \
          -Ikernel/include -c myprog.c -o myprog.o
链接: ld -m i386pe --image-base=0x3FF000 -e _program_entry -o myprog.elf myprog.o
物化: objcopy --set-section-flags .bss=alloc,load,contents myprog.elf
输出: objcopy -O binary myprog.elf build/programs/myprog.bin
运行: system> run myprog.bin
```

约束：`void program_entry(void)` 必须是第一个函数、不能 `return`、只能
`sys_exit`/`sys_write`。阶段 9 之后增加 ELF 形态（`main` + crt0 + libc）。

### B. 内存布局

现在：

```
0x00400 boot_info      0x05000 E820 表
0x07C00 stage1         0x07E00 stage2
0x09000 内核镜像（含 .bss：GDT/TSS、IDT、16 KiB 用户态入口栈）
0x90000 内核栈顶（向下）    0xB8000 VGA 文本
0x400000 程序镜像（≤512 KiB）  0x7F0000 用户栈（64 KiB，顶 0x800000）
```

阶段 6 之后：上表的三段各自有独立页表项，其余地址不映射（访问即 `#PF`）；
内核栈与用户栈各加一页 guard。

### C. 命令现状与目标

| 命令 | 现在 | 阶段 |
|------|------|------|
| `help` | usage 表 | 5：加 `help <cmd>` |
| `ls` | 支持路径，标只读 | 5：默认列 cwd |
| `cat` | 静默截断 2047 字节 | 5：分页 + `fs_read_at` |
| `write` | ≤511 字节 | 8：配合文件写句柄放宽 |
| `rm` | 文件，只读拒绝 | — |
| `run` | 不校验格式 | 7：超时；9：ELF |
| `mem`/`info` | 可用；`info` 显示变体与空闲簇 | 5：并入 `df` |
| `clear`/`reboot` | 可用 | — |
| `mkdir`/`rmdir` | 可用 | 2 ✅ |
| `fstest` | 大文件 / 255 字符名 / 满盘自检 | 3 ✅ |
| `cd`/`pwd` | **无** | 5 |
| `df`/`echo`/`mv`/`cp` | **无** | 5 |
| `spawn`/`ps`/`wait` | **无** | 8 |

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
| 构建用 Makefile 而不是 CMake | 步骤全是自定义命令，CMake 只多一层生成器；`-MMD` + `-j` 已够用 |
| 阶段 7 只做"超时终止"，不做完整调度 | 先消灭"挂死"这一类问题，上下文切换留到阶段 8 与进程表一起做 |
