/* proc_internal.h — 进程层内部契约
 *
 * process_t 放在这里而不是 proc.c，是因为进程层被拆成了两个文件：
 *   proc.c       调度、创建/退出/回收、tick
 *   proc_file.c  每进程的文件表（open/read/close）与堆（SYS_BRK）
 * 两个文件都要碰 PCB，所以把结构体和"当前进程"指针暴露在这个内部头里，
 * 对外仍然只有 proc.h 那一套接口。
 */
#ifndef KERNEL_PROC_INTERNAL_H
#define KERNEL_PROC_INTERNAL_H

#include "fat16.h"
#include "file.h"
#include "proc.h"
#include "types.h"
#include "vma.h"
#include "wait.h"

/* fd 槽位只放文件对象指针与 fd 标志；路径、偏移、大小都在引用计数的
 * file_obj_t 里（dup/dup2 共享同一个对象，close 按引用计数回收）。
 * 阶段 28 之前这里内嵌 path[512]，4 个槽 × 16 进程就吃掉三十多 KiB 的 .bss。 */
typedef struct {
    file_obj_t *obj;
    uint32_t    flags;                   /* FD_CLOEXEC 等 fd 标志 */
} proc_file_t;

typedef struct {
    int      state;
    int      pid;
    int      user;           /* 1 = ring 3，0 = 内核线程 */
    uint32_t esp;            /* 保存的内核栈指针 —— 这个就是"上下文" */
    uint32_t stack_top;      /* TSS.esp0 用：中断从 ring 3 进来时压栈的位置 */
    uint32_t directory;      /* 这个进程的 CR3（pid 0 = 内核那份） */
    uint32_t frames;         /* 它为镜像与栈占了多少页框（ps 里显示） */
    uint32_t brk;            /* 堆末尾（0 = 还没用过堆） */
    vma_t   *vmas;           /* 用户地址空间布局（堆/映射/栈/镜像），阶段 27 */
    int      pipe_in;        /* 标准输入接的管道号；-1 = 没有 */
    int      pipe_out;       /* 标准输出接的管道号；-1 = 控制台 */
    char    *cwd;            /* 当前目录（低池一页 512 字节），NULL = "/" */
    waitq_t *waiting;        /* 正在等的队列；NULL = 没在等 */
    uint32_t wait_ticks;     /* 剩余超时节拍；0 = 无限等 */
    int      wait_timedout;  /* waitq_sleep 返回前记录是否超时 */
    int      status;         /* 退出码（EXITED 时有效） */
    uint32_t cpu_ticks;      /* 累计用户态节拍 */
    uint32_t budget;         /* 0 = 不限；到点就终止 */
    uint32_t slice;          /* 本轮还剩多少节拍 */
    char     name[PROC_NAME_MAX];
    proc_file_t fds[PROC_MAX_FDS];
    /* x87 状态（fnsave 的 108 字节镜像）：进程切换时换出去/换回来。
     * 用户程序可以做浮点，内核自己不做，但内核进出中断也会碰 x87 控制字吗？
     * 不会——只要内核代码里没有浮点指令，切换点保存/恢复就足够。 */
    uint8_t  fpu_state[112] __attribute__((aligned(16)));
    uint32_t stack[PROC_STACK_BYTES / 4];
} process_t;

/* 当前在跑的进程。调度器负责更新它；系统调用进来时它就是发起者。 */
extern process_t *proc_current;

/* 有界字符串拷贝：目标容量由调用者给（进程名 16 字节，文件路径 512 字节） */
static inline void copy_text(char *dst, const char *src, uint32_t capacity)
{
    uint32_t i = 0;

    while (i + 1 < capacity && src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

/* 当前进程是用户进程吗（内核线程 pid 0 不是） */
int proc_is_user(void);

/* 关掉一个进程的全部 fd（进程退出/槽位回收时调用，可重复调用）。 */
void proc_fd_close_all(process_t *p);

/* 目录与路径解析（proc_dir.c） */
int  proc_resolve_path(const char *input, char *out, uint32_t capacity);
int  proc_chdir(const char *input);
int  proc_getcwd(char *out, uint32_t capacity);
int  proc_stat_path(const char *path, void *out);
int  proc_fstat_fd(int fd, void *out);

#endif /* KERNEL_PROC_INTERNAL_H */
