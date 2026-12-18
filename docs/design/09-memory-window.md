# 大内存：高内存窗口（M7）与按需分页（B2）

> 这一篇讲 M7 怎样把页框池扩到 E820 的全部可用内存、4 MiB 以上的页框为什么必须
> 经 `0xF0000000` 窗口访问，以及 B2 的按需分页怎样只预留、碰到才给。要改
> `kernel/mm/frame.c`、`paging_window_map()`/`paging_fault_in()`，或排查
> "4 MiB 以上当指针用就 #PF"时读它。

## 大内存：高内存窗口与页框池（M7）

M7 之前页框池只有 768 个（3 MiB），`PROC_MAX` 8，堆上限 512 KiB——因为内核只
恒等映射了 0–4 MiB，而且 4–8 MiB 那 4 MiB 是每进程的程序窗口，不能拿来做恒等映射。

### 池子扩到 E820 的全部（≤256 MiB）

`frame_init()` 不再"找一段 1–4 MiB"，而是遍历 E820、把**所有** 1 MiB 以上的
可用段都收进池（跳过 0xA0000 图形区、PCI 空洞这类保留段）。两张位图分别表示
"这段属于可用内存"和"已经分配出去"——分开才能让 `frame_free()` 区分"还给池子"
和"这地址根本不存在"。QEMU 默认 128 MiB 下：**32480 个页框**。

### 高内存窗口

4 MiB 以上的页框没有恒等映射，于是开了一个 4 MiB 的窗口：

```
0xF0000000 + slot*4096  ←→  任意物理页框（slot 0..1023）
```

`paging_window_map(slot, frame)` 改一项 PTE + `invlpg`，`paging_window_unmap()`
抹掉。窗口的页表在内核 `.bss` 里（4 KiB，1024 项），**所有地址空间共用**——
用户进程的页目录建的时候会把这一项一起拷过去。

用法只有两句：

```c
uint32_t *page = paging_window_map(0, frame);
memset(page, 0, PAGE_BYTES);
paging_window_unmap(0);
```

### 一条不能越过的界线

**页目录/页表必须从低池拿**（`frame_alloc_low()`，只扫 1–4 MiB）。原因很实在：
内核是直接拿页框号当指针写 PTE 的（`pt[index] = frame | flags`），页表要是住在
4 MiB 以上，这句就 #PF 了。数据页（程序镜像、用户栈、堆）可以住在任何地方，
因为它们只通过窗口或用户映射访问。

所以 `paging` 的自检里加了一条：**先占住低池，直到拿到一个 4 MiB 以上的页框**，
然后在窗口里写图案、解除映射、再映射回来读——这是"内核真的用上了高内存"的唯一
直接证据。

### 顺带的三个上限

| 项 | 之前 | 现在 |
|----|------|------|
| 页框池 | 768（3 MiB） | 32480（127 MiB，上限 256 MiB） |
| 进程槽 | 8 | 16 |
| 每进程堆 | 512 KiB | 阶段 26 前 3.4 MiB（`0x7E0000`）；阶段 27 起可到 `0x7FFEF000`，另有匿名 mmap |

## 按需分页（B2）

栈和堆以前是**创建时一次性映射**的：16 个栈页、每次 `brk` 把新页全分配掉。
结果是 `spawn` 一个只压了几层栈帧的程序也要占满 64 KiB 栈 + 堆的每一页。

现在改成**只预留、碰到才给**：

- 预留的 PTE 只有软件位 `PAGE_SOFT_RESERVED`（bit 9）和 USER，没有 PRESENT。
- `#PF` 先问 `paging_fault_in()`：这是不是一页合法的预留区？是就分配页框、
  经窗口清零、把 PTE 改成 `present|rw|user`，然后**让那条指令重跑**。
- 不是预留区（野指针、越界）照旧终止程序；内核态踩到别处照旧停机。

```
ps
  pid state    ticks status frames name
    0 running      0     -      0 shell
    1 exited       7     0      8 cat.exe      <- 8 个页框，之前是 22
```

### 为了让这条成立，改了两处结构

1. **异常处理函数现在返回 int**：`isr_dispatch` 以前处理完异常一律"用户态杀程序 /
   内核态停机"，处理器没有机会说"我修好了"。现在 `page_fault` 返回 1，派发器
   直接 `return`，iret 回去重跑那条指令。
2. **区间检查要看原始 PTE**：`paging_user_range_ok()` 依赖 `paging_lookup()`，
   而它对"不存在"的页直接返回 0——预留页会被一刀切判死。加了 `raw_entry()`
   （不要求 PRESENT），预留页按"合法、内核碰它时会先兑现"处理。

### 一个必须处理的情况

`sys_read` 会把文件数据**直接写进用户缓冲**，而那页可能用户还没碰过（`malloc`
只预留）。所以内核态也会遇到预留页的 `#PF`——`paging_fault_in()` 因此不区分
CPL，只要地址是预留区就兑现。预留位只存在于用户窗口的 PTE 上，内核别处的
`#PF` 仍然 panic，不会被这条掩盖。

### 阶段 27 之后

用户区扩到 `0x400000`–`0x80000000`，堆（`0x480000` 起）与匿名 mmap 区到
`0x7FFEF000` guard；不再有 `0x7E0000` 的固定堆上限。PTE 预留时带权限位
（`PAGE_PROT_*`），`#PF` 兑现后保留读写权限；`PAGE_SOFT_COW` 页在写 `#PF` 时由
`paging_cow_break()` 复制，页框引用计数（`frame_get()`/`frame_free()`）保证共享页
不被提前回收。匿名 mmap 与堆都由每进程 VMA 记录，`munmap`/`mprotect` 只操作 ANON
区间；LIFO 的页表在区间为空时归还低池（`paging_destroy_user_space` 与
`paging_unmap_user_range`）。

---

相关：页表基础与 `paging` 自检见 [04-paging.md](04-paging.md)；进程地址空间与
页框回收见 [06-processes.md](06-processes.md)；内核栈/低池约束见 `AGENTS.md` §4。
