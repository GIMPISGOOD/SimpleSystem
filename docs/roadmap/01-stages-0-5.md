# 路线图：阶段 0–5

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
