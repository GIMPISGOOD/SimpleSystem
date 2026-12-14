# 用户侧 libc 与文件写入（M6a / M6b / M6c）

> 这一篇讲 `userlib/` 为什么按"能不能在主机上测"分层、`printf`/`malloc` 怎样接到
> 系统调用上，以及文件写入从整文件覆盖到流式 `pwrite` 的演进。要加用户侧函数、
> 改 `FILE` 流，或排查 `cp`/`grep` 的行为时读它。

## 用户侧 libc（M6c 第一批）

`userlib/` 不是"随便几个字符串函数"，而是按**能不能在主机上测**分层的。
格式化核心（`format.c`）是个纯函数：它只认一个"输出回调"，`printf` 传的是
"攒够一块就 sys_write"，`snprintf` 传的是"塞进定长数组并按标准截断"。

| 文件 | 内容 | 主机侧单测 |
|------|------|------------|
| `string.c` | `memset/memcpy/memcmp`、`strlen/strnlen`、`strcmp/strncmp/strcasecmp/strncasecmp`、`strcpy/strncpy/strcat/strncat`、`strchr/strrchr/strstr`、`strtok` | ✅ |
| `ctype.c` | `isdigit/isspace/isalpha/isalnum/isupper/islower/isprint/isxdigit/ispunct`、`toupper/tolower` | ✅ |
| `stdlib.c` | `atoi/atol/strtol/strtoul`（含 `0x`/八进制前缀）、`abs/labs`、`qsort`（Lomuto + 小数组插入排序）、`bsearch` | ✅ |
| `format.c` | 格式化核心（`%d %i %u %x %c %s %p %%`、`l` 修饰、宽度/`0`/`-`），`vsnprintf/snprintf/sprintf` | ✅ |
| `printf.c` | `printf/puts/putchar`：把格式化核心接到 `SYS_WRITE` 上（512 字节一块，流式不截断） | ❌ 要 QEMU |
| `errors.c` | `errno`、`strerror()`（内核负错误码 → 一句话） | ✅ |
| `file.c` | 带缓冲的文件流：`fopen/fclose/fgets/fputs/fgetc/fputc/fread/fwrite/fflush/ftell/feof/ferror`、`stdout/stderr` | ❌ 要系统调用 |
| `process.c` | `exit()`、`abort()`（134） | ❌ 要 `SYS_EXIT` |
| `limits.h` / `stddef.h` | 数值边界、`offsetof`、把 `types.h` 转出来 | ✅ |
| `alloc.c` | 区域分配器：首次适配 + 切分 + 相邻合并 + 重复释放检测 | ✅ |
| `malloc.c` | 把 `alloc.c` 接到 `SYS_BRK` 上（按 32 KiB 扩堆）、`strdup` | ❌ 要 `SYS_BRK` |

前三个文件刻意不 include `syscall.h`——它们是纯函数，`tools/unit_test.c` 直接链接
进去测（现在一共 133 条断言）。这条界线也是写新函数的规矩：**能用纯函数写的就别碰
系统调用**，否则只能靠几分钟一轮的端到端回归。

### 程序体积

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

`SYS_OPEN` 的 `flags` 现在有意义了：**bit0 = 写**。写模式打开时会先
`fs_create()` 把目标清空——这样"写程序"永远从空文件开始，不会读到上一次留下的
尾巴。写模式打开的文件才能 `SYS_PWRITE`，只读打开的会返回负错误码（不是静默失败）。

`SYS_PWRITE(fd, buf, len)` 按 fd 记录的位置写，写完把位置和大小一起往前推。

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

---

相关：PE32 与 `crt0`/`argv`/`SYS_BRK` 的起点见 [07-pe32.md](07-pe32.md)；系统调用
入口与用户指针检查见 [03-user-mode-syscalls.md](03-user-mode-syscalls.md)；文件流
用例见 [13-testing.md](13-testing.md)。
