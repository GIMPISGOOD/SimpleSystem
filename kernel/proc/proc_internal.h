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
#include "proc.h"
#include "types.h"
#include "vma.h"

/* 进程内打开的文件：只有路径、偏移和长度。内核不缓存数据，
 * 每次 SYS_READ 都走 fs_read_at（单卷、顺序读，够用）。
 * readable/writable 是 fopen 模式翻译出来的两个独立方向（"r+" 两个都是 1）。 */
typedef struct {
    int      used;
    int      readable;                   /* 0 = 只写打开 */
    int      writable;                   /* 0 = 只读打开 */
    uint32_t offset;
    uint32_t size;
    char     path[FS_PATH_MAX];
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

#endif /* KERNEL_PROC_INTERNAL_H */
