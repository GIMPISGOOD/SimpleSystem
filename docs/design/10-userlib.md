# 用户侧 libc 与文件写入（M6a / M6b / M6c / 阶段 25 / 阶段 26 / 阶段 27 / 阶段 28a）

> 这一篇讲 `userlib/` 为什么按"能不能在主机上测"分层、`printf`/`malloc` 怎样接到
> 系统调用上、文件写入从整文件覆盖到流式 `pwrite` 的演进，阶段 25 补全的
> stdio/time/math/signal、阶段 26 的标准头/正 errno/setjmp/64 位运行时辅助函数，
> 阶段 27 的匿名 `mmap` 与大块 `malloc`，以及阶段 28a 的 stat/fd/目录/cwd 包装。
> 要加用户侧函数、改 `FILE` 流，或排查 `cp`/`grep`/`mmaptest`/`fdtest` 的行为时读它。

## 用户侧 libc：分层

`userlib/` 不是"随便几个字符串函数"，而是按**能不能在主机上测**分层的。
不碰系统调用、不碰盘的纯函数会被 `tools/unit_test.c` 直接链接进去测；
建在 `int 0x80` 上的只能靠 QEMU 端到端验证。写新函数时先问"能不能写成纯函数"。
其中 `stdlib.c` 的 `strtol`/`strtoul` 要写 `errors.c` 里的全局 `errno`，所以
主机单测链接时必须带上 `errors.c`（`Makefile` 的 `UNIT_BIN` 已经这么做），
这不是无全局状态的可重入实现。

| 文件 | 内容 | 主机侧单测 |
|------|------|------------|
| `string.c` | `memset/memcpy/memmove/memcmp`、`memchr`、`strlen/strnlen`、`strcmp/strncmp/strcasecmp/strncasecmp`、`strcpy/strncpy/strcat/strncat`、`strchr/strrchr/strstr`、`strpbrk/strspn/strcspn/strtok/strtok_r` | ✅ |
| `ctype.c` | `isdigit/isspace/isalpha/isalnum/isupper/islower/isprint/isxdigit/ispunct`、`iscntrl/isgraph/isblank/isascii/toascii`、`toupper/tolower` | ✅ |
| `stdlib.c` | `atoi/atol/strtol/strtoul`（含 `0x`/八进制前缀；非法 base 返回 0 并置 `EINVAL`；越界钳位并置 `ERANGE`，`endptr` 指向数字末尾；`atoi` 在 64 位主机上也钳到 `INT_MAX/INT_MIN`）、`abs/labs`、`qsort`（Lomuto + 小数组插入排序）、`bsearch`、`rand/srand`（15 位 LCG，`RAND_MAX=0x7FFF`） | ✅ |
| `format.c` | 格式化核心（`%d %i %u %x %X %c %s %p %%`、`l` 修饰、宽度/`0`/`-`），回调式 `format_run()`，`vsnprintf/snprintf/sprintf` | ✅ |
| `printf.c` | `printf/fprintf/vfprintf/puts/putchar/perror`：接到 `SYS_WRITE`（512 字节一块，流式不截断） | ❌ 要 QEMU |
| `errors.c` | `errno`（标准正数）、`strerror()`（正 errno 文案，也兼容负内核码）、`ulib_errno_from_kernel()`/`ulib_kernel_from_errno()`/`errno_set_kernel()` | ✅ |
| `errno.h` / `errors.h` | `errno.h` 是标准正 errno（Linux/i386 编号，含 `ENOTMOUNT` 兼容别名）；`errors.h` 保留负的 `ULIB_ERR_*`（内核 ABI 镜像）与转换函数 | ✅ |
| `stdio.h`/`stdlib.h`/`string.h`/`ctype.h`/`time.h`/`math.h`/`signal.h` | 标准头入口，全是薄包装（`#include "userlib.h"`），旧程序仍可直接用 `userlib.h` | ✅ |
| `stdarg.h`/`stdint.h`/`stdbool.h`/`stddef.h`/`limits.h`/`setjmp.h`/`assert.h` | 编译器/标准类型入口；`stddef.h` 补 `ptrdiff_t`，`limits.h` 补 `LLONG_*`，`setjmp.h` 声明 `jmp_buf`/`setjmp`/`longjmp`，`assert.h` 在非 `NDEBUG` 时展开到 `__assert_fail()` | ✅ |
| `setjmp.c` | 手写内联汇编实现 `setjmp/longjmp`（目标 i386 与主机 x86_64 Windows 两套）；主机单测会真的跳转 | ✅ |
| `assert.c` | `__assert_fail()`：`printf` 位置与断言文本后 `abort()` | ❌ 要系统调用 |
| `runtime64.c` | 替代 libgcc 的 64 位运行时辅助函数：`__udivmoddi4/__udivdi3/__umoddi3/__divdi3/__moddi3`（32 位数字对逐位长除法，避免自递归）与整数↔double/float 转换 | ✅ |
| `file.c` / `file_io.c` / `file_read.c` / `file_write.c` / `file_pos.c` | `FILE` 流：`fopen/fclose/fflush/fread/fwrite/fgets/fputs/fgetc/fputc/getc/putc/ungetc/fseek/rewind/fgetpos/fsetpos/ftell/feof/ferror/clearerr/setvbuf/remove/rename/tmpfile`、`stdin/stdout/stderr`；按池/底层、读、写、定位拆分 | ❌ 要系统调用 |
| `time.c` / `time_strftime.c` | 纯日期转换：`gmtime/localtime/mktime/asctime/ctime/difftime` 与 `strftime`（UTC，1970..2100） | ✅ |
| `timesys.c` | `time()`（`SYS_TIME`）、`clock()`（`SYS_TICKS`，`CLOCKS_PER_SEC=100`） | ❌ 要系统调用 |
| `math.c` / `math_trig.c` / `math_exp.c` / `math_hyper.c` / `math_ieee.c` / `math_x87.c` / `math_x87_trig.c` | x87 实现的 double（27 个）与 float 子集（11 个）：`sqrt/floor/ceil/trunc/round/fmod/modf/frexp/ldexp/sin/cos/tan/asin/acos/atan/atan2/sinh/cosh/tanh/exp/log/log10/pow/hypot/fabs/fmin/fmax`；按基本/三角/指数/双曲、IEEE 位操作、x87 原语拆分 | ❌ x87 |
| `signal.c` | 同步 `signal()/raise()`（`SIG_DFL` 以 128+n 退出、`SIG_IGN` 忽略、`SIG_ERR` 非法） | ❌ 要 `SYS_EXIT` |
| `process.c` | `_exit()/exit()/abort()`、`atexit()`（32 槽，`exit` 逆序跑）、`getenv()`（恒 NULL）、`system()`（恒 -1） | ❌ 要系统调用 |
| `limits.h` / `stddef.h` | 数值边界、`offsetof`、把 `types.h` 转出来 | ✅ |
| `alloc.c` | 区域分配器：首次适配 + 切分 + 相邻合并 + 重复释放检测、`alloc_size()` | ✅ |
| `malloc.c` | 小块把 `alloc.c` 接到 `SYS_BRK` 堆上（按 32 KiB 扩堆）；`>=128 KiB` 走匿名 `mmap`（16 字节头、魔数 `0x4D4D4150`）；`malloc/calloc/realloc/free/strdup` | ❌ 要 `SYS_BRK`/`SYS_MMAP` |
| `mmap.c` / `sys/mman.h` | `mmap/munmap/mprotect` 包装（`SYS_MMAP/MUNMAP/MPROTECT`）；`PROT_NONE/READ/WRITE/EXEC`、`MAP_PRIVATE/ANONYMOUS/FIXED/SHARED` | ❌ 要系统调用 |
| `stat.c` / `sys/stat.h` | `stat/fstat` 包装（`SYS_STAT/FSTAT`）；`struct stat` 与内核 `sys_stat_t` 同布局（6 个 uint32_t） | ❌ 要系统调用 |

**阶段 25 补全的边界**（这些是刻意不做或做不到的，不是遗漏）：

- 没有线程、`fork`/`exec`、socket、异步信号投递——都要内核改（共享地址空间、
  进程复制、网络协议栈），用户侧 stub 只会骗人；
- `tmpfile` 在根目录建 `TMPnnnn.TMP`，**不会在 `fclose` 时自动删除**（要手动 `remove`）；
  `fopen` 支持 `r/w/a/r+/w+/a+`（`b` 忽略），只读文件以写模式打开返回 `EACCES`；
- `time_t` 是 32 位，`time()` 在 2038-01-19 之后返回 -1；`clock()` 是系统 uptime
  节拍而不是进程 CPU 时间；`system()` 没有子 shell；
- `math*.c` 没有 libm/libgcc 依赖，精度 0–2 ulp；大参数三角只做 80 位 `2π` 的
  `fprem1` 归约（无 Payne–Hanek），`|x|>1e9` 开始丢有效位；不设 `errno`；
- printf 没有浮点格式（`%f/%e/%g`）；
- `FILE` 只有 4 个槽（静态池，不是 malloc），`stdin` 在管道模式下读管道、否则读键盘
  （`SYS_READ_IN`）；后台进程不要读 stdin。

## 程序体积

libc 是整份静态链接进每个 PE 的。开 `-ffunction-sections` + `--gc-sections` 之后
只保留真正用到的函数：`cat.exe` 8.7 KiB、`hello.exe` 11.7 KiB、`grep.exe` 9.8 KiB
——比不开裁剪时小 5 KiB 左右。

## 程序侧写文件：`cp`（M6a）

新增 `SYS_FWRITE(path, buf, len)`（整文件覆盖写），于是用户程序能存东西了。
`programs/cp.c` 是第一个例子：读源文件进 `malloc` 出来的缓冲，再一次性写出去，
上限 256 KiB（堆一共 512 KiB；`malloc` 用 `alloc.c` 的空闲链表，释放的块可复用）。

```
system> run cp.exe b.txt c.txt
cp: b.txt -> c.txt (9 bytes)
program exited with status 0
```

## 流式文件写入（M6b）

### 增量写：`fs_write_at()`

以前写文件只有两条路：`write` 命令（≤511 字节）和 `SYS_FWRITE`（整个文件一次性
塞进去）。现在有了按偏移写：

```
fs_create(path)                          新建，或清空（释放簇链、大小归零）
fs_write_at(path, offset, data, length)  offset 必须 <= 当前大小
```

`offset == 大小` 就是追加，`offset < 大小` 就是覆盖，两者都不需要在中间挖洞——
FAT 没有 sparse，中间的空洞得真的分配簇写零，所以这里直接拒绝（返回
`FS_ERR_BAD_NAME`），而不是悄悄写出一堆零。需要时会一路扩簇并更新目录项里的大小。

底层是扇区粒度的读-改-写：一次调用可以跨扇区、跨簇，`write_in_cluster()`
负责拆分。

### fd 的读写位

`SYS_OPEN` 的 `flags` 阶段 25 之后是位组合：`SYS_O_RDONLY=0`、`SYS_O_WRONLY=1`、
`SYS_O_RDWR=2`、`SYS_O_CREAT=4`、`SYS_O_TRUNC=8`、`SYS_O_APPEND=16`；`fopen` 把
`r/w/a/r+/w+/a+` 映射到它们（`w/r+/w+` 带 `CREAT|TRUNC`，`a/a+` 带 `APPEND`，打开后
位置在文件尾）。**兼容坑**：旧代码用裸 `1` 表示"新建/清空后写"，所以内核把
`flags == SYS_O_WRONLY` 特判成 WRONLY|CREAT|TRUNC。fd 记录读/写方向，方向不对的
`SYS_READ`/`SYS_PWRITE` 返回 `FS_ERR_ACCESS(-107)`。

`SYS_PWRITE(fd, buf, len)` 按 fd 记录的位置写，写完把位置和大小一起往前推；
`SYS_SEEK(fd, offset, whence)`（0 SET / 1 CUR / 2 END）改位置，不越界也不清缓冲
（用户侧的 `FILE` 负责先 flush/丢读缓冲）。

### 两个程序

| 程序 | 做什么 |
|------|--------|
| `run cp.exe <src> <dst>` | 4 KiB 一块地流式复制；**不再受堆大小限制**，只受磁盘空间限制 |
| `run grep.exe <pattern> <file>` | 按行过滤，打印命中的行（退出码 0 = 有命中）；行缓冲 256 字节 |

```
system> run cp.exe docs/notes.txt copy.txt
cp: docs/notes.txt -> copy.txt (2889 bytes)
program exited with status 0
system> run grep.exe identity copy.txt
  * identity mapped: virtual == physical for the kernel region
grep: 1 line matched
```

还有一个只有断言才看得出来的细节：**写模式必须真的截断**。否则 `cp` 一个更小的
文件到旧文件上，旧内容的尾巴还在——`trunc_cp`/`trunc_size` 两条用例就是盯这个的
（300 字节的文件被 3 字节覆盖后，`ls` 必须是 `3 bytes`）。

## 阶段 25：stdio / time / math / signal

### 新的内核支撑

| 调用 | 号 | 用途 |
|------|----|------|
| `SYS_SEEK` | 12 | `fseek/rewind/ftell`：`whence` 0 SET / 1 CUR / 2 END，越界返回负错误码 |
| `SYS_DELETE` | 13 | `remove()` → `fs_delete()` |
| `SYS_RENAME` | 14 | `rename()` → `fs_rename()`（同路径 no-op） |
| `SYS_TIME` | 15 | `time()`：`rtc_unix_time()`，RTC 当 UTC，年份 2000..2099，>2038-01-19 返回 -1 |
| `SYS_TICKS` | 16 | `clock()`：PIT 节拍（100 Hz） |

内核对 fd 增加了 `readable` 标记（原来只管写了）；`SYS_OPEN` 的 flags 见上一节。

### x87 与每进程 FPU 状态

`math*.c` 直接用 x87（`fsqrt/fprem1/fsin/fptan/fpatan/fyl2x/f2xm1/fscale/...`），
没有 libm，也不用 libgcc 的双精度辅助函数（`nm -u` 为空）。代价是**FPU 状态必须
按进程保存**：`process_t.fpu_state[112]` 存 `fnsave` 的 108 字节，`switch.asm` 的
`fpu_save/fpu_restore/fpu_init_state` 在 `sched_switch_to()` 里每次切换做；
`main.c` 在启动用户态前清 `CR0.EM/TS`、置 `MP`（`0x80010011 → 0x80010013`）。
内核自己编译时加 `-mno-80387`（只加内核，用户程序仍须能用 x87），免得内核代码
悄悄改掉用户的状态。数学模块的每个 x87 helper 进入时保存控制字 → 置 `0x037F`（就近
舍入、64 位精度、异常屏蔽）→ 退出恢复，所以用户自己的浮点代码不受影响。

### signal

只有同步 `raise()`：在**本进程**调用 `signal()` 注册的处理器（`SIG_DFL` 以
`128+n` 退出，`SIG_IGN` 忽略，非法信号/无处理器返回 `SIG_ERR`）。没有内核态
异步信号投递（没有 `kill` 注入、没有信号栈）。

## 阶段 26：ABI 与运行库基座

### 内核仍返回负码，errno 只转一次

`kernel/include/syscall.h` 的返回值约定不变：文件系统仍是 `FS_ERR_*`（-101..-111）、
系统调用 -201..-203、进程 -301..-304、程序加载 -401，内核不引入第二套错误码。
转换只发生在用户侧内联包装（`sys_write/sys_open/sys_read/...`）失败时：它们调
`errno_set_kernel(result)`，由 `userlib/errors.c` 的同一张表把负码转成标准正
`errno`（`ULIB_ERR_NOT_FOUND → ENOENT`、`ULIB_ERR_INVALID → ENOSYS`、
`ULIB_ERR_NO_SLOT → EAGAIN`、`ULIB_ERR_LOAD/ULIB_ERR_FORMAT → ENOEXEC` 等），
未知负码兜底 `EIO`。`ulib_kernel_from_errno()` 做反向转换（`ENOEXEC` 的歧义取
`ULIB_ERR_FORMAT`），`ULIB_ERR_*` 名字保留给需要比较系统调用原始返回值的程序。
`strerror()` 接受正 errno，也仍接受旧负内核码；`errno_set_kernel(0)` 与任何非负码
都不改 `errno`——成功调用不清错，保持旧语义。

### 标准头与兼容层

`userlib.h` 仍是伞头（旧程序一行 include 不变，`gets`/`getchar` 等旧接口保留）；
新增的 `<stdio.h>` `<stdlib.h>` `<string.h>` `<ctype.h>` `<time.h>` `<math.h>`
`<signal.h>` 只是 `#include "userlib.h"` 的薄入口，不做两套声明。真正有内容的
头是纯类型/宏层：`stdarg.h`（`__builtin_va_*` 定义 `va_list`/`va_copy` 等）、
`stdint.h`（固定宽度与 `INT*/UINT*_MIN/MAX`）、`stdbool.h`、`stddef.h`
（`offsetof`/`ptrdiff_t`）、`limits.h`（含 `LLONG_*`）、`setjmp.h`、`assert.h`。

### setjmp / longjmp：为什么手写汇编

**主机侧不能用 `__builtin_setjmp` 测**：Windows x86_64 的 GCC 15 把它优化成恢复
函数入口地址，`longjmp` 回去后原地重进函数 → 无限栈溢出。所以在 `userlib/setjmp.c`
里用内联汇编自己写：目标 i386 分支保存 ebx/esi/edi/ebp、入口 esp 与返回地址（6 个
32 位字），`longjmp` 恢复后把 `val==0` 改成 1 再跳到保存的 eip；主机 x86_64
Windows 分支按 ABI 保存 rbx/rbp/rdi/rsi/r12-r15、rsp/rip 与 xmm6-xmm15（30 个
qword）。`setjmp` 带 `returns_twice`、`longjmp` 带 `noreturn` 属性，主机单测因此能
真正跨函数跳转。`assert` 失败路径 `__assert_fail()` 打印文件/行/函数/表达式后
`abort()`。

### 64 位运行时辅助函数

用户程序仍用 `-nostdlib` 链接，不链 libgcc。`userlib/runtime64.c` 提供 GCC 在
i386 上为 64 位除法/取模生成的 `__udivdi3` 等符号，核心只用 32 位（hi,lo）对做
逐位长除法，文件自身在 i386 上不产生会递归回自己的 64 位运算；整数↔double/float
的 `__floatdidf`/`__fixdfdi` 等转换辅助函数用 C 强转提供（GCC 15 i386 实测内联
x87，但显式提供以防换编译选项后缺符号）。构建后 `nm -u build/obj/userlib/runtime64.o`
为空，表示对象没有额外外部依赖。

### 一个构建坑：userlib 头文件依赖

Makefile 的 `-include` 原先只挂了 `$(KERNEL_OBJ:.o=.d)` 与 `$(PROG_OBJ:.o=.d)`，
没有 `$(USERLIB_OBJ:.o=.d)`。改了 `userlib/` 的头（尤其是 `errno.h`/`userlib.h`/
`syscall.h`）时 userlib 的 `.o` 不会重编，程序会静默链到旧语义——阶段 26 就出现过：
`libctest` 的 `fopen` 失败断言仍看到负的 errno。现在三组 `.d` 全部 include。

## 阶段 27：匿名 mmap 与大块 malloc

- 新头 `userlib/sys/mman.h`（含 `PROT_NONE/READ/WRITE/EXEC`、`MAP_SHARED/PRIVATE/
  FIXED/ANONYMOUS`），新包装 `userlib/mmap.c` 调 `SYS_MMAP 17`/`SYS_MUNMAP 18`/
  `SYS_MPROTECT 19`；失败经标准 errno 返回 `MAP_FAILED`（-1）。只支持匿名私有映射，
  `mprotect`/`munmap` 只作用于 ANON VMA。参数/越界错误是 `EINVAL`（内核 `-501`），
  内存不足是 `ENOMEM`（`-302`）。
- `userlib/malloc.c` 去掉固定 `HEAP_LIMIT`：`heap_extend()` 用 `sys_brk(0)` 查询当前
  堆顶再向上扩；小块仍走 `alloc.c` 空闲链表；`size >= MMAP_THRESHOLD (128 KiB)` 时
  用 `mmap` 直接分配 `size + 16` 向上取整的匿名区，头部 `mmap_header_t`
  `{magic=0x4D4D4150, total, size, reserved}`，`free/realloc` 先看头部魔数和地址是否
  落在堆段来区分两种块（`realloc` 跨阈值时拷贝旧数据、释放旧块）。这样单进程可分配
  几十 MiB，OOM 由内核页框池如实返回。
- `programs/mmaptest.c` 端到端覆盖：小块 realloc 跨 128 KiB 阈值、6 MiB malloc 逐页
  写读、48 MiB 匿名 mmap、数据保持、`mprotect` 只读→恢复写、非法参数与 `MAP_FIXED`
  的 `errno`；smoke tag 为 `mmaptest_malloc/big/protect/errors/pass`。

## 阶段 28a：stat、dup 与目录/当前目录

- 内核与用户侧新增系统调用 20–27：`SYS_STAT`（路径元数据 size/mode/uid/gid/mtime）、
  `SYS_FSTAT`（fd 元数据）、`SYS_DUP`/`SYS_DUP2`（共享文件对象偏移，dup2 先关目标）、
  `SYS_FCNTL`（`SYS_F_GETFD/SETFD/GETFL/SETFL`、`SYS_FD_CLOEXEC`）、
  `SYS_GETDENTS`（目录 fd 逐批读 `sys_dirent_t`，一次最多 32 条）、`SYS_CHDIR`、
  `SYS_GETCWD`（把当前目录 NUL 结尾路径写进用户缓冲）。fd 表 4 → 16，坏 fd 多为
  `PROC_ERR_NO_FD(-304)`。
- 新头 `userlib/sys/stat.h` 与新包装 `userlib/stat.c`：`struct stat` 与内核
  `sys_stat_t` 同布局，`stat(path, &st)` / `fstat(fd, &st)` 经
  `errno_set_kernel()` 设置标准 errno。mode 由 FAT 属性映射（只读文件 0444、
  普通文件 0644、只读目录 0555、可写目录 0755）；chmod/chown 属阶段 28b。
- fd/目录/cwd 的内联包装都在 `kernel/include/syscall.h`：`sys_dup/dup2/fcntl/
  stat/fstat/getdents/chdir/getcwd`，与旧调用一样失败时设 errno；`SYS_DUP2` 先关
  目标 fd；`SYS_FCNTL` 的命令/标志常量 `SYS_F_*`/`SYS_FD_CLOEXEC` 也在那里。
- 用户程序侧并未新增 `dirent.h`/`unistd.h` 之类更大的 POSIX 层：`fdtest.c` 直接
  用 `sys_*` 包装与 `sys_dirent_t`；`sys_glob`/通配符不在此阶段。
- 用户侧 `.c` 文件编译时不带 `-Iuserlib`（只有程序才带），所以 `userlib/stat.c`
  里的头包含要写引号形式 `"sys/stat.h"`；写 `<sys/stat.h>` 会命中 MinGW 系统头，
  把 `stat/fstat` 改名成 `_stat64i32`/`__fstat64i32`，链接时报未定义符号。
- `programs/fdtest.c` 端到端覆盖：dup/dup2 共享偏移、fcntl 的 FD/FL 标志、stat/fstat
  与 append、目录遍历与 `getdents` 批次、chdir/getcwd/相对路径与错误路径；smoke
  tag 为 `fdtest_dup/stat/dir/cwd/errors/pass`，shell 的 `cwd_inherit` 验证子进程继承 cwd。

---

相关：PE32 与 `crt0`/`argv`/`SYS_BRK` 的起点见 [07-pe32.md](07-pe32.md)；系统调用
入口与用户指针检查见 [03-user-mode-syscalls.md](03-user-mode-syscalls.md)；文件流
用例见 [13-testing.md](13-testing.md)；阶段 25 的实现结果在
[roadmap/06-stages-21-25.md](../roadmap/06-stages-21-25.md) 阶段 25；阶段 26 与阶段 27
的实现结果见 [roadmap/08-v2-plan.md](../roadmap/08-v2-plan.md) 阶段 26/27；
阶段 28a 的实现结果在同文件阶段 28a。
