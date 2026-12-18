/* proc.h — 进程表、调度与上下文切换（M4）
 *
 * M1 到 M3，模型是"用户程序 = 一次嵌套函数调用"：user_enter() 用 iret 掉进
 * ring 3，sys_exit 把 esp 拔回调用点再 ret。那个模型只能有一个程序，而且
 * "杀掉它"和"回到 shell"是同一条路径。
 *
 * M4 换成真正的进程表：
 *
 *   pid 0  内核线程（就是 shell 本身，跑在引导栈 0x90000 上，永不进 ring 3）
 *   pid 1..PROC_MAX-1  用户进程，每个有独立的 4 KiB 内核栈
 *
 * 调度的唯一机制是 switch_to(&old->esp, new->esp)：它只保存/恢复**内核栈指针**
 * 和被调用者保存寄存器 + eflags。用户进程的 ring 3 现场本来就在它自己的内核栈上
 * （中断帧），所以"换 esp"就等于"换线程"，不需要额外的 TSS 任务切换。
 *
 * 每个 CPU 时刻只有一个 RUNNING；pid 0 在等键盘或等子进程退出时让出 CPU，
 * 用户进程在时间片用完时被轮转。
 */
#ifndef KERNEL_PROC_H
#define KERNEL_PROC_H

#include "idt.h"
#include "program.h"
#include "types.h"

#define PROC_MAX          16   /* 8 -> 16（M7 之后页框池够大了） */
#define PROC_MAX_FDS      16   /* 阶段 28：4 -> 16；槽位只存对象指针，不再吃 .bss */
#define PROC_MAX_ARGS     8

/* 堆：镜像窗口（0x400000--0x480000）之后、mmap 区之前的一段，SYS_BRK 从这里往上推。
 * 上限到用户栈 guard 之下（阶段 27 把用户地址空间从 4--8 MiB 扩成 0x400000--
 * 0x80000000），M7 之后页框池够大，堆也能大。 */
#define PROC_HEAP_BASE    0x00480000u
#define PROC_HEAP_LIMIT   PROGRAM_STACK_GUARD     /* 0x7FFEF000 */
#define PROC_NAME_MAX     16
#define PROC_STACK_BYTES  (4u * 1024u)

/* 轮转时间片：100 ms。小于 CPU 预算（1 秒），所以多进程时能看出交错 */
#define PROC_SLICE_TICKS  10u

/* 前台程序（run）的 CPU 预算，单位是节拍。后台（spawn）为 0 = 不限。
 * 预算是**累计** CPU 时间，不会被"切换出去又切回来"重置——否则两个死循环
 * 互相轮转就永远死不了。 */
#define PROC_FOREGROUND_TICKS 100u

/* 进程状态 */
#define PROC_FREE     0
#define PROC_READY    1
#define PROC_RUNNING  2
#define PROC_BLOCKED  3     /* 只有 pid 0 会用到：等键盘 / 等子进程退出 */
#define PROC_EXITED   4     /* 僵尸：等 wait 回收 */

/* 初始化进程表，把当前执行流登记成 pid 0（内核线程）。必须在 gdt_init() 之后。 */
void proc_init(void);

/* 创建一个用户进程：建它自己的地址空间、把文件读进去、摆好内核栈。
 * 返回 pid；<0 是错误码（见下面的 PROC_ERR_*）。 */
int proc_spawn(const char *path, int argc, char **argv, uint32_t budget,
               const char *cwd, int *load_error);
#define PROC_ERR_SLOT -301     /* 进程表满了 */
#define PROC_ERR_MEM -302     /* 页框不够（3 MiB 池子用完） */
#define PROC_ERR_LOAD -303     /* 读文件失败：*load_error 是 FS 错误码 */
#define PROC_ERR_NO_FD -304     /* 文件描述符用完了 */

/* ---- 进程内的文件表（SYS_OPEN / SYS_READ / SYS_CLOSE / SYS_SEEK）----
 * fd 是本进程 fds[] 的下标（0..PROC_MAX_FDS-1）；阶段 28 起 fd 指向引用计数的
 * 文件对象（file_obj_t），dup/dup2 共享对象的偏移，close 按引用计数回收。
 *
 * 错误码约定（-201..-203 是 SYS_ERR_*，-101..-111 是 FS_ERR_*，-304 是
 * PROC_ERR_NO_FD；syscall.c 原样返回给用户）：
 *   proc_fd_open_flags / proc_fd_open_mode / proc_fd_open：
 *       成功 = fd；路径/文件系统错误原样返回 FS_ERR_*（-101..-111），
 *       fd 表满 = PROC_ERR_NO_FD(-304)。
 *   proc_fd_read / proc_fd_write：
 *       fd 越界或无当前进程 = FS_ERR_IO(-104)，槽位未打开 = PROC_ERR_NO_FD(-304)
 *       （历史行为，保持不变）；方向不对 = FS_ERR_ACCESS(-107)；成功 = 字节数。
 *   proc_fd_seek：
 *       成功 = 新位置（>= 0，允许越过 size）；fd 无效（越界/未打开/无当前进程）
 *       = SYS_ERR_NO_FD(-203)；未知 whence 或结果为负/溢出 = SYS_ERR_INVALID(-201)。
 *   proc_fd_close：
 *       fd 越界 = FS_ERR_IO(-104)，未打开 = PROC_ERR_NO_FD(-304)；成功 = 0。 */
int proc_fd_open(const char *path);              /* 只读打开（= open_mode(path, 0)） */
int proc_fd_open_mode(const char *path, int writable);  /* writable = 新建/清空后写，兼容旧接口 */
/* 完整 SYS_OPEN flags（SYS_O_* 语义见 kernel/include/syscall.h）：access 位决定
 * readable/writable，CREAT/TRUNC/APPEND 是动作位；flags 恰为 1 时兼容旧语义
 * （WRONLY|CREAT|TRUNC）。返回 fd，<0 = 错误。 */
int proc_fd_open_flags(const char *path, uint32_t flags);
int proc_fd_write(int fd, const void *buffer, uint32_t length);  /* 返回写入字节数，<0 = 错误 */
int proc_fd_read(int fd, void *buffer, uint32_t length);         /* 返回读到的字节数 */
int proc_fd_seek(int fd, int32_t offset, int whence);            /* 见上面的返回值约定 */
int proc_fd_close(int fd);
int proc_fd_dup(int fd);
int proc_fd_dup2(int oldfd, int newfd);
int proc_fd_fcntl(int fd, int command, uint32_t argument);
int proc_fd_getdents(int fd, void *entries, int max_entries);

/* 目录与路径解析（阶段 28a） */
int proc_resolve_path(const char *input, char *out, uint32_t capacity);
int proc_chdir(const char *input);
int proc_getcwd(char *out, uint32_t capacity);
int proc_stat_path(const char *path, void *out);
int proc_fstat_fd(int fd, void *out);

/* 堆末尾（SYS_BRK）：address == 0 时只查询。返回新的末尾，<0 表示失败。 */
int proc_brk(uint32_t address);

/* 匿名映射（阶段 27，SYS_MMAP/SYS_MUNMAP/SYS_MPROTECT）：地址与长度按页对齐，
 * 成功返回映射/解除的地址（mmap）/0，失败返回 SYS_ERR_INVALID 或 PROC_ERR_MEM。 */
int proc_mmap(uint32_t address, uint32_t length, uint32_t prot, uint32_t flags);
int proc_munmap(uint32_t address, uint32_t length);
int proc_mprotect(uint32_t address, uint32_t length, uint32_t prot);

/* 前台执行：spawn 然后用当前线程等它退出，*status 拿到退出码。
 * 返回 0 或 PROC_ERR_*（此时 *load_error 是 loader 透传的 FS 错误码）。 */
/* 带管道的 spawn：pipe_in/pipe_out 是管道号（-1 = 不接）。
 * 成功时管道的两端引用计数已经转交给子进程，失败由这里释放。 */
int proc_spawn_piped(const char *path, int argc, char **argv, uint32_t budget,
                     const char *cwd, int pipe_in, int pipe_out, int *load_error);

/* 当前进程接的管道号（-1 = 没有） */
int proc_pipe_in(void);
int proc_pipe_out(void);

int proc_run_file(const char *path, int argc, char **argv, const char *cwd,
                  int *status, int *load_error);

/* 杀掉一个进程（只对用户进程有效），退出码 PROGRAM_STATUS_KILLED */
int proc_kill(int pid);

/* 回收所有已退出的子进程，返回回收个数。**不阻塞**：有子进程还活着就返回 0。
 * 这里刻意不做"阻塞式 wait"——没有 Ctrl+C，一个死循环子进程会把 shell 永久
 * 卡在 wait 里，连 kill 都敲不进去。阻塞等待只发生在 run 内部（它自己知道
 * 在等哪个 pid）。 */
int proc_wait_pid(int pid, int *status);
int proc_reap_all(void);

/* IRQ0 每拍调用（由 kernel/core/time.c 转进来）：累计 CPU、判断预算与轮转，
 * 只做标记，真正的切换在 proc_resched() 里、EOI 之后发生。 */
void proc_tick(registers_t *regs);

/* 由 idt.c 在发完 EOI 之后调用：如果 tick 记了"该换了/该杀了"，在这里切 */
void proc_resched(void);

/* pid 0 空闲时调用：有别的可运行进程就让出 CPU（键盘中断会把它重新唤醒） */
void proc_idle(void);
void proc_yield(void);

/* 调度临界区（G1b）：进入后允许中断进来（键盘、时钟照常服务），但**不允许
 * 切进程**。磁盘命令序列必须整段跑完——切到别的进程再回来，ATA 的 DRQ/BSY
 * 状态早就对不上了。用法：proc_critical_enter(); ...; proc_critical_leave(); */
void proc_critical_enter(void);
void proc_critical_leave(void);
uint32_t proc_critical_depth(void);

/* 结束当前进程并切走。不返回。 */
void proc_exit(int status) __attribute__((noreturn));

/* 打印进程表（ps 命令） */
void proc_list(void);

/* 当前进程的 pid（给诊断用） */
int proc_current_pid(void);

#endif /* KERNEL_PROC_H */
