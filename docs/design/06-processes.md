# 进程、调度与每进程地址空间（M4 / M4b）

> 这一篇讲进程表怎样取代"一次嵌套函数调用"、只换 `esp` 为什么够、空闲即让出，
> 以及 M4b 怎样把程序窗口和用户栈变成每进程一份。要改 `kernel/proc/proc.c`、
> `kernel/arch/switch.asm`，或排查 `spawn`/`ps`/`reap`/页框回收时读它。

## 进程与调度（M4）

M4 把"用户程序 = 一次嵌套函数调用"换成真正的进程表：

| pid | 是什么 | 内核栈 |
|-----|--------|--------|
| 0 | 内核线程，就是 shell 自己（永不进 ring 3） | 引导栈 `0x90000`，44 KiB |
| 1–7 | 用户进程，各一份 | 4 KiB，静态数组在 `.bss` |

（后来 `PROC_MAX` 扩到 16，见 [09-memory-window.md](09-memory-window.md)。）

调度的全部机制是一个函数：

```c
switch_to(&old->esp, new->esp);   /* 只换内核栈指针 */
```

为什么只换 `esp` 就够：用户程序在 ring 3 被中断时，CPU 已经把 `eip/cs/eflags/
esp/ss` 压在**它自己的**内核栈上（`TSS.esp0` 指过去），`isr_common` 又压了
`pushad`。那一段栈就是完整现场。切走时把 `esp` 存进 PCB；切回来时换回去，
代码接着从 `switch_to` 里出来，一路 `ret` 到 `popad` / `iretd`——现场自己就恢复了，
不需要手工搬运任何寄存器。`switch_to` 额外保存 `eflags` 与被调用者保存寄存器
（`ebx/esi/edi/ebp`），`eax/ecx/edx` 由 C 编译器负责。

新进程第一次执行走另一条路：`proc_spawn()` 在它的内核栈上手工摆出一个
"刚被 `switch_to` 切进来"的布局，`ret` 落到 `proc_bootstrap`，那里换上用户数据段
再 `iretd`——见 `kernel/arch/switch.asm` 顶部的栈布局图。

```
system> spawn spin.exe
spawned pid 1 in the background
system> spinning forever in ring 3 (no syscalls)...
spawn spin.exe
spawned pid 2 in the background
system> spinning forever in ring 3 (no syscalls)...
ps
  pid state    ticks status  name
    0 running      0      -  shell
    1 ready      190      -  spin.exe
    2 ready       30      -  spin.exe
processes: 3 alive, 0 exited
system> _
```

这张表本身就是证据：两个死循环都还活着（`ready`，被时间片切下来），shell 仍然
能拿到 CPU 敲命令，`ticks` 说明 CPU 确实被分给了它们。

### 切走的三种情形

| 情形 | 谁触发 | current 变成 |
|------|--------|--------------|
| 时间片用完 | IRQ0 每 10 拍（100 ms） | READY，轮转给下一个 |
| 主动阻塞 | pid 0 等键盘 / 等子进程退出 | BLOCKED，被叫醒后从 `switch_to` 返回接着跑 |
| 进程结束 | `sys_exit` / `#GP` / `#PF` / CPU 预算 / `kill` | EXITED（僵尸），留到 `reap` 回收 |

节奏是两级：**轮转时间片 100 ms**（多进程时能看出交错），**前台 CPU 预算 1 秒**
（`run` 的程序超了就终止，退出码 `-100`；后台 `spawn` 没有预算，靠 `kill` 收掉）。
预算是**累计** CPU 时间，不会被"切出去又切回来"重置——否则两个死循环互相轮转就
永远死不了。

### 空闲即让出

整个系统只有一个"空闲点"：`keyboard_getc()` 里那个等按键的循环。它在 `hlt` 之前
调 `proc_idle()`——有可运行的用户进程就把 CPU 借给它，按键到了再轮转回来。所以
"shell 在等输入"和"后台程序在跑"可以同时成立，不需要额外的 idle 线程。

### 一个必须说清楚的限制

**没有阻塞式 `wait` 命令。** 没有 Ctrl+C，阻塞式 `wait` 会被一个死循环子进程
永久卡住、连 `kill` 都敲不进去。所以命令叫 `reap`（非阻塞回收），阻塞等待只发生在
`run` 内部——它自己知道在等哪个 pid。

## 每进程地址空间与文件调用（M4b）

M4 的进程表有一个明显的窟窿：所有进程共用 `0x400000` 那 512 KiB 窗口，两个不同的
程序不能同时活着——第二个 `spawn` 会被拒绝。M4b 把它补上：页表变成每进程一份，
程序窗口和用户栈都从**物理页框池**里现分配。

![两个不同程序同时活着，各自的页框数](../screenshots/08-two-programs.png)

```
system> ps
  pid state    ticks status frames name
    0 running      0      -      0 shell
    1 ready      210      -     22 spin.exe
    2 exited       5      0     22 cat.exe
processes: 2 alive, 1 exited
system> kill 1
killed pid 1
system> reap
reaped 2 processes
system> info
...
memory: 0 of 768 frames used (0 KiB of 3072 KiB pool)
```

`spin.exe` 在跑、`cat.exe` 已经退出（status 0），两个**不同**的程序同时在进程表里；
每个占 22 个页框（4 页镜像 + 16 页栈 + 页目录 + 用户页表）；`reap` 之后页框回到 0
——回收路径没有漏。

### 页框池

`kernel/mm/frame.c`：位图，768 个 4 KiB 页框，范围 **1–4 MiB**。两头都是硬约束：
下面是内核镜像、`boot_info`、VGA 和内核栈；上面 4 MiB 是恒等映射窗口的尽头
（页目录 0 号项只覆盖 0–4 MiB）。想用更多物理内存得先有一个"高空窗口"把 4 MiB
以上的页临时映射进来，这个规模不值得。

池子的范围用 E820 核对过：只有 BIOS 说"可用"的那一段才会进来，不假设
"1 MiB 以上都是 RAM"。页框的物理地址等于虚拟地址，所以内核可以直接 `memset`
一个刚分配的页框——这是恒等映射省下来的那一步。

### 建一个进程

```
paging_create_user_space(image_bytes)   页目录 + 用户页表 + ceil(image/4K) 页镜像 + 16 页栈
paging_activate(child_directory)        切 CR3
program_load(path)                      fs_read 写进 0x400000 —— 落在子进程自己的页框里
paging_activate(kernel_directory)       切回来
```

第三行是关键：`fs_read` 的目标地址是 `0x400000`，只有**切了 CR3** 之后它才指向
子进程的页框。内核区在所有地址空间里都映射着，所以切换期间内核照常运行、中断也
照常处理。

调度时同样要换：`sched_activate()` 里跟着 `TSS.esp0` 一起 `paging_activate`。
回收时 `paging_destroy_user_space()` 遍历用户页表把页框全还回去，最后还页表和页目录。

一个副作用是**程序变严了**：窗口里现在只映射文件真正占用的页，跑到自己镜像之外
立刻 `#PF`，而不是像以前那样静静读到零。

### 文件系统调用

新增三个调用，每个进程有自己的文件表（最初 4 个 fd，阶段 28a 起 16 个）：

| 调用 | 号 | ebx | ecx | edx | 返回 |
|------|----|-----|-----|-----|------|
| `SYS_OPEN` | 3 | 路径指针 | flags（`SYS_O_*`） | — | fd，或负错误码 |
| `SYS_READ` | 4 | fd | 缓冲区 | 长度 | 读到的字节数，0 = EOF |
| `SYS_CLOSE` | 5 | fd | — | — | 0 |
| `SYS_BRK` | 6 | 新堆末尾（0 = 查询） | — | — | 新的堆末尾 |
| `SYS_FWRITE` | 7 | 路径指针 | 数据 | 长度 | 0，或负错误码 |
| `SYS_PWRITE` | 8 | fd | 数据 | 长度 | 写入字节数，或负错误码 |
| `SYS_PIPE` | 9 | — | — | — | 管道号 |
| `SYS_PIPE_CLOSE` | 10 | 管道号 | side（0 读/1 写） | — | 0 |
| `SYS_READ_IN` | 11 | 缓冲区 | 长度 | — | 字节数，0 = 暂无，-1 = 管道 EOF |
| `SYS_SEEK` | 12 | fd | 偏移 | whence（0/1/2） | 新偏移 |
| `SYS_DELETE` | 13 | 路径指针 | — | — | 0 |
| `SYS_RENAME` | 14 | 旧路径 | 新路径 | — | 0 |
| `SYS_TIME` | 15 | — | — | — | Unix 秒（UTC） |
| `SYS_TICKS` | 16 | — | — | — | 开机以来的节拍 |
| `SYS_MMAP` | 17 | 期望地址（0 = 自动） | 长度 | prot（esi=flags） | 映射地址，或负错误码 |
| `SYS_MUNMAP` | 18 | 地址 | 长度 | — | 0，或负错误码 |
| `SYS_MPROTECT` | 19 | 地址 | 长度 | prot | 0，或负错误码 |
| `SYS_STAT` | 20 | 路径指针 | 输出 `sys_stat_t` | — | 0，或负错误码 |
| `SYS_FSTAT` | 21 | fd | 输出 `sys_stat_t` | — | 0，或负错误码 |
| `SYS_DUP` | 22 | fd | — | — | 新 fd |
| `SYS_DUP2` | 23 | 旧 fd | 新 fd | — | 新 fd |
| `SYS_FCNTL` | 24 | fd | 命令 | 参数 | 命令相关 |
| `SYS_GETDENTS` | 25 | 目录 fd | 输出数组 | 最大条目数 | 条目数（0 = 结束） |
| `SYS_CHDIR` | 26 | 路径指针 | — | — | 0，或负错误码 |
| `SYS_GETCWD` | 27 | 缓冲区 | 大小 | — | 0，或负错误码 |

`SYS_OPEN` 的 flags（阶段 25 之后）是位组合：`SYS_O_RDONLY/WRONLY/RDWR` +
`SYS_O_CREAT/TRUNC/APPEND`，阶段 28a 加 `SYS_O_DIRECTORY=32`；裸 `1` 兼容旧的
"新建/清空后写"。fd 记录读/写方向（在共享文件对象的 flags 里），读/写方向不对返回
`FS_ERR_ACCESS`。

内核不缓存文件内容：fd 只指向文件对象（路径、偏移、大小、读写方向、append、
`dir_index`、打开 flags），每次 `SYS_READ` 走 `fs_read_at()`。

### 阶段 28a：文件对象、目录与等待队列

- **文件对象**：`kernel/include/file.h` + `kernel/proc/file.c`。`file_obj_t` 分配在低池
  页框（`frame_alloc_low`），普通文件与目录共用，引用计数；每个 fd 槽是
  `{file_obj_t *obj; uint32_t flags;}`（`proc_file_t`），fd 表 4 → 16 个。
  `dup`/`dup2` 共享同一个对象，所以偏移/append/`dir_index` 也共享；`fcntl` 的
  `GETFL/SETFL` 改对象 flags，`GETFD/SETFD` 改 per-fd 的 `SYS_FD_CLOEXEC`。
- **目录与 cwd**：`kernel/proc/proc_dir.c` 先把用户路径按词法归一化（合并 `//`、
  消掉 `.`/`..`，相对路径拼上当前目录），再交给 FAT 层。每进程 `cwd` 用低池一页
  存路径（NULL 表示根）；`proc_spawn` 接收 shell 给的 cwd，子进程继承。
  `open` 只允许带 `SYS_O_DIRECTORY` 打开目录；`getdents` 按 `dir_index` 逐批取条目；
  `stat/fstat` 把 FAT 属性映射成 mode（文件 0444/0644、目录 0555/0755；之后的
  chmod/chown 属阶段 28b）；根目录 `/` 不是 FAT 目录项，`stat/chdir/open` 单独特判。
- **阻塞等待**：`kernel/include/wait.h` 提供 `waitq_t`（`mask` 位图）与
  `waitq_init/wake_all/wake_one/sleep`，实现和进程状态在 `proc.c`
  （`waiting/wait_ticks/wait_timedout`）。管道示例：读写前 `waitq_sleep` 睡眠并
  设置超时（1000 拍），对方 `pipe_write`/`pipe_read` 唤醒；`proc_tick` 扫描超时后
  摘掉等待位图并标记超时。旧 `proc_yield` 轮询仍保留作兜底，但不再走 10000 次空转。
`SYS_READ` 是内核**写**用户内存，所以缓冲区检查要 `need_write = 1`——比 `SYS_WRITE`
（只读）更严。路径字符串也逐字符查页表，必须在内核缓冲装满前遇到 `\0`。

`programs/cat.c` 是第一个真正读文件的程序，也正是 M4 欠下的那条验收。

### paging 自检变成 26 条

M4b 之后有两种地址空间要验：pid 0 的内核地图（0–4 MiB + guard、没有用户窗口），
以及**现造一个用户空间**再逐条探针（镜像页、镜像之后、栈、guard），最后销毁并断言
页框一个不少地回来。后一半顺带把 `frame_alloc`/`paging_destroy_user_space` 也测了。

### 阶段 27：VMA、匿名 mmap 与 COW

- 用户区扩到 `0x400000`–`0x80000000`，程序镜像、堆/匿名 mmap、栈 guard、栈
  （`0x7FFEF000` / `0x7FFF0000`–`0x80000000`）都在每进程页目录项 1–511 下。
- `process_t` 增加 `vmas`（`vma_t *`）：`proc_spawn` 建 IMAGE+STACK，`proc_brk` 维护
  HEAP（可收缩），`proc_mmap` 自顶向下找洞建 ANON；`release_slot` 调 `vma_destroy`
  释放节点。VMA 节点来自低池页框支撑的 32 字节对象池，不进 `.bss`。
- `paging_create_user_space()` 改为用 `paging_map_user/reserve_user` 建镜像页、栈预留页
  （16 页、带写权限），页表按需分配；`paging_destroy_user_space()` 按 PTE 释放帧并归还
  空页表。COW 页与共享页靠 `frame.c` 引用计数安全回收。
- 堆不再固定 3.4 MiB：`PROC_HEAP_LIMIT = PROGRAM_STACK_GUARD`，由 VMA/mmap 与物理
  页框池共同限制；`SYS_MMAP/MUNMAP/MPROTECT` 只支持匿名私有映射。
- `paging_selftest` 后来扩到 **63** 条（VMA/COW/mprotect/OOM），M4b 时是 26 条。
- `proc_spawn` 的签名在阶段 28a 变成带 `const char *cwd`（被 shell 的
  `shell_current_dir` 调用）；子进程 cwd 页在 `release_slot` 里 `frame_free`。
  fd 表扩大后 `.bss` 余量从约 7.5 KiB 回到约 31 KiB。

---

相关：页表与 guard page 的基础见 [04-paging.md](04-paging.md)；M7 之后页框池扩到
E820 全部可用内存、堆上限提高，见 [09-memory-window.md](09-memory-window.md)；
PE32 加载与 `argv`/`SYS_BRK` 的程序侧见 [07-pe32.md](07-pe32.md)。
