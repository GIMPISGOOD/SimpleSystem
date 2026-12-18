# 用户态与系统调用（M1）

> 这一篇讲程序怎样第一次真正跑进 ring 3、`int 0x80` 的 ABI 与用户指针检查，以及
> M1 的边界（还没有分页）。要改系统调用入口、用户态异常处理，或理解
> `hello.exe`/`crash.exe` 的行为时读它。

`run hello.exe` 现在真的把程序扔进 ring 3：内核装好带 DPL=3 段的 GDT 和 TSS，
用 `iret` 切特权级，程序的所有输出都必须经过 `int 0x80`。

```
system> run hello.exe
Hello from ring 3!
my cs = 0x001b, cpl = 3

Every line here went through int 0x80: no direct access
to the VGA buffer, the disk, or any I/O port.

sum of squares 1..10 = 385
payload
sys_write() returned 8 bytes
write to kernel memory rejected: yes
calling sys_exit(0)
program exited with status 0
```

`cs = 0x001b` 的低两位就是 CPL，3 表示这段代码确实跑在用户态——这个数字是
程序自己用 `mov %cs` 读出来打印的，不是内核替它说的。

## 系统调用 ABI

参数全走寄存器（照 Linux i386 的习惯），返回值放 `eax`：

| 调用 | 号 | ebx | ecx | edx | 返回 |
|------|----|-----|-----|-----|------|
| `SYS_EXIT` | 1 | 退出码 | — | — | 不返回 |
| `SYS_WRITE` | 2 | 缓冲区 | 长度 | — | 写入的字节数 |
| `SYS_OPEN` | 3 | 路径 | flags（`SYS_O_*`） | — | fd，或负错误码 |
| `SYS_READ` | 4 | fd | 缓冲区 | 长度 | 字节数，0 = EOF |
| `SYS_CLOSE` | 5 | fd | — | — | 0 |
| `SYS_BRK` | 6 | 新堆末尾（0 = 查询） | — | — | 堆末尾 |
| `SYS_FWRITE` | 7 | 路径 | 数据 | 长度 | 0，或负错误码 |
| `SYS_PWRITE` | 8 | fd | 数据 | 长度 | 字节数，或负错误码 |
| `SYS_PIPE` | 9 | — | — | — | 管道号 |
| `SYS_PIPE_CLOSE` | 10 | 管道号 | side（0 读/1 写） | — | 0 |
| `SYS_READ_IN` | 11 | 缓冲区 | 长度 | — | 字节数，0 = 暂无，-1 = 管道 EOF |
| `SYS_SEEK` | 12 | fd | 偏移 | whence（0/1/2） | 新偏移 |
| `SYS_DELETE` | 13 | 路径 | — | — | 0 |
| `SYS_RENAME` | 14 | 旧路径 | 新路径 | — | 0 |
| `SYS_TIME` | 15 | — | — | — | Unix 秒（UTC），或 -1 |
| `SYS_TICKS` | 16 | — | — | — | 开机以来的节拍（100 Hz） |
| `SYS_MMAP` | 17 | 期望地址（0 = 自动） | 长度 | prot（esi=flags） | 映射起的页地址，或负错误码 |
| `SYS_MUNMAP` | 18 | 地址 | 长度 | — | 0，或负错误码 |
| `SYS_MPROTECT` | 19 | 地址 | 长度 | prot | 0，或负错误码 |
| `SYS_STAT` | 20 | 路径 | 输出 `sys_stat_t` | — | 0，或负错误码 |
| `SYS_FSTAT` | 21 | fd | 输出 `sys_stat_t` | — | 0，或负错误码 |
| `SYS_DUP` | 22 | fd | — | — | 新 fd，或负错误码 |
| `SYS_DUP2` | 23 | 旧 fd | 新 fd | — | 新 fd，或负错误码 |
| `SYS_FCNTL` | 24 | fd | 命令 | 参数 | 命令相关（失败为负错误码） |
| `SYS_GETDENTS` | 25 | 目录 fd | 输出数组 | 最大条目数 | 读到的条目数（0 = 结束） |
| `SYS_CHDIR` | 26 | 路径 | — | — | 0，或负错误码 |
| `SYS_GETCWD` | 27 | 缓冲区 | 大小 | — | 0，或负错误码；缓冲里是 NUL 结尾路径 |

`SYS_OPEN` 的 flags 是位组合：`SYS_O_RDONLY/WRONLY/RDWR`（低 2 位模式）、
`SYS_O_CREAT=4`、`SYS_O_TRUNC=8`、`SYS_O_APPEND=16`、`SYS_O_DIRECTORY=32`（阶段 28a
起打开目录必须带它，否则打开目录返回 `FS_ERR_IS_DIR`）；旧程序用的裸 `1` 特判成
WRONLY|CREAT|TRUNC。`SYS_FCNTL` 的命令是 `SYS_F_GETFD/SETFD/GETFL/SETFL`
（`SYS_FD_CLOEXEC=1` 存在 per-fd 标志位里；`GETFL` 返回 access + append 位）。
`SYS_GETDENTS` 的输出元素是 `sys_dirent_t`（`name[256]/size/attr`），一次最多
32 条，目录偏移保存在共享文件对象的 `dir_index` 里。
错误码分段：系统调用自身 -201（未知调用/非法参数）、-202（用户地址非法）、
-203（打开时 fd 表满）、-501（mmap/munmap/mprotect/目录参数非法）、FS -101..-111、进程
-301..-304（-302 也用于分配失败/ENOMEM，-304 是坏 fd/无此 fd，dup/dup2/fcntl/
getdents/read 等在阶段 28a 起多用它）、加载 -401。阶段 26 起用户侧 `errno` 是
标准正数（`userlib/errno.h`），系统调用内联包装在失败时经 `errno_set_kernel()` 把
负码转一次，见 [10-userlib.md](10-userlib.md)；直接看原始返回值的程序仍可按 `< 0` 判断。
内核不会直接相信用户指针：缓冲区那段必须逐页合法（阶段 27 起是程序自己的
`0x400000`–`0x80000000` 用户区，镜像/栈/堆/匿名 mmap VMA 内且写出时页可写；
`0x7FFEF000` guard 仍被拒），否则拒绝——`write to kernel memory rejected: yes`
那一行就是拿内核地址 `0x9000` 试出来的。

程序侧不需要任何库，`kernel/include/syscall.h` 里的两个 `static inline` 包装
各自只有一条 `int $0x80`：

```c
sys_write("Hello from ring 3!\n", 20);   /* 一条 int 0x80，没有 printf */
sys_exit(0);
```

## 程序侧的约束

1. PE32 可执行文件，`ImageBase` 必须是 `0x400000`（构建脚本会断言）；入口由 PE 的
   `AddressOfEntryPoint` 决定，内核不再信"文件第一个字节"；
2. 入口签名是 `void program_entry(void)`，并且**不能 return**：用户栈上没有返回
   地址，`ret` 只会跳到垃圾地址。结束程序只能调用 `sys_exit()`；
3. 系统调用有 exit/write/open/read/close/brk/fwrite/pwrite/pipe/read_in/seek/
   delete/rename/time/ticks/mmap/munmap/mprotect/stat/fstat/dup/dup2/fcntl/
   getdents/chdir/getcwd；用户侧 libc 在 `userlib/`（阶段 25 补全、阶段 27 加 mmap、
   阶段 28a 加 stat/fd/目录/cwd，见 10-userlib.md）；
4. `.bss` 由 PE 的 `VirtualSize > SizeOfRawData` 表达，内核加载时补零。

## 用户态出错会怎样

`run crash.exe` 在 ring 3 执行 `cli`（特权指令，IOPL=0 时不允许），CPU 抛 `#GP`：

```
system> run crash.exe
about to execute 'cli' in ring 3...
[user] program terminated: General Protection (#13) at eip=0x00400012
program exited with status -14
system> ls
```

内核只终止这一个程序，shell 继续可用：异常处理看到 `cs` 的 CPL=3，就把当前进程
标成僵尸（退出码 `-(向量号 + 1)`）再切到别的进程——M4 之前是"把栈恢复到 `program_run`
的调用点"，现在走的是进程表。

**这个阶段（M1）的边界**：`#GP` 挡的是"特权指令"，不是"内存"。M1 没有分页，
ring 3 的指针仍然指向与内核同一份物理内存——只是因为"程序不去写"，`0x9000`
才没有被改掉。内存隔离是 [04-paging.md](04-paging.md) 的事；程序死循环会卡住
整机则留到 [05-scheduler.md](05-scheduler.md)。

---

相关：进程表与上下文切换见 [06-processes.md](06-processes.md)；PE32 加载器与
用户侧运行时见 [07-pe32.md](07-pe32.md) 和 [10-userlib.md](10-userlib.md)。
