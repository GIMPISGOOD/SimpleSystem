/* proc.c — 进程表、调度与上下文切换
 *
 * 模型（详见 proc.h）：
 *   pid 0        内核线程 = shell 本身，栈是引导栈 0x90000，永不进 ring 3
 *   pid 1..7     用户进程，各有一块 4 KiB 内核栈，第一次执行从 proc_bootstrap 开始
 *
 * 三种切走的情形，走的是同一个 switch_to：
 *   1. 时间片用完（IRQ0）—— proc_current 变 READY，切给下一个 READY
 *   2. pid 0 主动让出（等键盘、等子进程）—— proc_current 变 BLOCKED，切给别人；
 *      被叫醒后从 switch_to 返回，接着跑
 *   3. 进程退出（sys_exit / 异常 / 预算超了 / 被 kill）—— proc_current 变 EXITED，
 *      切给下一个；它再也不会被调度到，PCB 留到 wait 回收
 *
 * 一个必须记住的约束：**所有用户进程共用 0x400000 这一处 512 KiB 镜像窗口**
 * （分页是单张静态表，没有物理页分配器）。所以"窗口里同时只能装一个程序"：
 * proc_spawn() 会拒绝加载与存活进程不同的文件。每进程地址空间是 M4b 的事。
 */
#include "proc.h"
#include "pipe.h"
#include "proc_internal.h"
#include "console.h"
#include "fat16.h"
#include "frame.h"
#include "gdt.h"
#include "io.h"
#include "loader.h"
#include "paging.h"
#include "program.h"
#include "string.h"
#include "types.h"

/* kernel/arch/switch.asm */
extern void switch_to(uint32_t *save_esp, uint32_t load_esp);
extern void proc_bootstrap(void);
/* x87 上下文原语：fnsave/frstor 的 108 字节镜像，见 switch.asm 顶部注释 */
extern void fpu_save(void *state);
extern void fpu_restore(const void *state);
extern void fpu_init_state(void *state);


static process_t  table[PROC_MAX];
process_t *proc_current;
static int        proc_started;
static int        resched_needed;

/* ------------------------------------------------------------ 小工具 */

static const char *state_text(int state)
{
    switch (state) {
    case PROC_READY:   return "ready";
    case PROC_RUNNING: return "running";
    case PROC_BLOCKED: return "blocked";
    case PROC_EXITED:  return "exited";
    default:           return "free";
    }
}

/* 路径的最后一个 '/' 之后就是名字（ps 里显示用） */
static const char *path_basename(const char *path)
{
    const char *base = path;

    for (const char *cursor = path; *cursor != '\0'; cursor++) {
        if (*cursor == '/') {
            base = cursor + 1;
        }
    }
    return base;
}

/* ------------------------------------------------------------ 调度 */

/* 从 proc_current 的下一个开始轮转，找第一个 READY。不含 proc_current 自己：
 * "只此一个可运行进程"由调用者单独处理（那时不该发生切换）。 */
static process_t *sched_pick(void)
{
    int start = (proc_current != NULL) ? proc_current->pid : 0;

    for (int step = 1; step <= PROC_MAX; step++) {
        process_t *p = &table[(start + step) % PROC_MAX];
        if (p->state == PROC_READY) {
            return p;
        }
    }
    return NULL;
}

static int sched_has_runnable(void)
{
    for (int i = 0; i < PROC_MAX; i++) {
        if (table[i].state == PROC_READY) {
            return 1;
        }
    }
    return 0;
}

static void sched_activate(process_t *next)
{
    proc_current = next;
    next->state = PROC_RUNNING;
    next->slice = PROC_SLICE_TICKS;
    /* 用户进程从 ring 3 进来时压到它自己的栈顶；pid 0 用引导栈顶。
     * 这一句必须在 switch_to 之前：切换完成后的第一条中断就可能要用它。 */
    gdt_set_kernel_stack(next->stack_top);
    /* 地址空间也跟着换：不换的话两个进程会看到同一份 0x400000。 */
    paging_activate(next->directory);
}

/* 真正的切走：x87 状态 + 内核栈一起换。
 *
 * 顺序必须是"先存 prev、再装 next、最后才 switch_to"：
 *   - fpu_save 把当前 x87 存进 prev 的 PCB 并复位 x87；
 *   - fpu_restore 把 next 的镜像装进 CPU。必须在 switch_to 之前，因为新进程
 *     第一次被切进来时 switch_to 的 ret 直接落到 proc_bootstrap，不会回到这里；
 *     被恢复的进程则是从 switch_to 的 ret 接着往下跑，之后到 iretd 之间也没有
 *     浮点指令，所以装好的状态会原样留到用户态；
 *   - switch_to 自己只换栈、eflags 和被调用者保存寄存器，不碰 x87。
 *
 * 这一段用 cli 包住：fpu_save/fpu_restore 必须成对且原子地完成——pid 0 从
 * proc_idle 里切走时 IF=1，如果在中间被中断再调度一次，就会把 A 的 x87 存进
 * B 的槽。切回来之后把调用者原来的 IF 还回去，和 switch_to 原本"保存/恢复
 * eflags"的语义一致。内核的 x87 状态只在这个调度切换点保存一次，中断/异常
 * 路径不重复保存。 */
static void sched_switch_to(process_t *prev, process_t *next)
{
    uint32_t flags = cpu_flags();

    cpu_cli();
    sched_activate(next);
    fpu_save(&prev->fpu_state);
    fpu_restore(&next->fpu_state);
    switch_to(&prev->esp, next->esp);
    cpu_restore_flags(flags);
}

/* 主动让出：proc_current 变 READY，切给下一个；没有别人就原地继续（续满时间片） */
static void sched_switch(void)
{
    process_t *prev = proc_current;
    process_t *next = sched_pick();

    if (next == NULL) {
        prev->state = PROC_RUNNING;
        prev->slice = PROC_SLICE_TICKS;
        return;
    }
    prev->state = PROC_READY;
    sched_switch_to(prev, next);
}

/* proc_current 已经不可运行（BLOCKED / EXITED）：必须切走，没有可运行的就是内核 bug */
static void sched_switch_away(void)
{
    process_t *prev = proc_current;
    process_t *next = sched_pick();

    if (next == NULL) {
        console_set_color(VGA_WHITE, VGA_RED);
        kprintf("\n *** sched: nothing runnable (pid %d left) ***\n", prev->pid);
        console_set_color(VGA_LIGHT_GREY, VGA_BLACK);
        cpu_cli();
        for (;;) {
            cpu_hlt();
        }
    }
    /* EXITED 的 prev 不会再回来；BLOCKED 的 pid 0 被叫醒后会从这个 switch_to 返回 */
    sched_switch_to(prev, next);
}

/* 叫醒可能在 wait 里的 pid 0 */
static void wake_shell(void)
{
    if (table[0].state == PROC_BLOCKED) {
        table[0].state = PROC_READY;
    }
}

/* 把进程从它正在等的队列里摘掉（退出/回收时用） */
static void wait_detach(process_t *p)
{
    if (p->waiting != NULL) {
        p->waiting->mask &= ~(1u << p->pid);
        p->waiting = NULL;
    }
    p->wait_ticks = 0;
}

/* ------------------------------------------------------------ 等待队列 */

void waitq_wake_all(waitq_t *q)
{
    uint32_t mask;

    if (q == NULL) {
        return;
    }
    mask = q->mask;
    q->mask = 0;
    for (int i = 0; i < PROC_MAX; i++) {
        if ((mask & (1u << i)) == 0) {
            continue;
        }
        process_t *p = &table[i];
        if (p->state == PROC_BLOCKED && p->waiting == q) {
            p->waiting = NULL;
            p->wait_ticks = 0;
            p->wait_timedout = 0;
            p->state = PROC_READY;
        }
    }
}

void waitq_wake_one(waitq_t *q)
{
    if (q == NULL) {
        return;
    }
    for (int i = 0; i < PROC_MAX; i++) {
        if ((q->mask & (1u << i)) == 0) {
            continue;
        }
        q->mask &= ~(1u << i);
        process_t *p = &table[i];
        if (p->state == PROC_BLOCKED && p->waiting == q) {
            p->waiting = NULL;
            p->wait_ticks = 0;
            p->wait_timedout = 0;
            p->state = PROC_READY;
            return;
        }
    }
}

/* 把当前进程挂到队列上并切走；返回 1 = 被唤醒，0 = 超时。
 * 调用者通常在循环里检查条件：醒来后重新读一次，再看是否超时。 */
int waitq_sleep(waitq_t *q, uint32_t timeout_ticks)
{
    uint32_t flags;
    process_t *p;
    int timedout;

    if (q == NULL || !proc_started || proc_current == NULL) {
        return 1;
    }
    flags = cpu_flags();
    cpu_cli();
    p = proc_current;
    if (p->pid < 0 || p->pid >= PROC_MAX) {
        cpu_restore_flags(flags);
        return 1;
    }
    q->mask |= (1u << p->pid);
    p->waiting = q;
    p->wait_ticks = timeout_ticks;
    p->wait_timedout = 0;
    p->state = PROC_BLOCKED;
    sched_switch_away();
    /* 被唤醒后（或被超时标 READY 后）从这里继续 */
    if (p->waiting == q) {
        q->mask &= ~(1u << p->pid);
        p->waiting = NULL;
    }
    timedout = p->wait_timedout;
    p->wait_ticks = 0;
    p->wait_timedout = 0;
    cpu_restore_flags(flags);
    return timedout ? 0 : 1;
}

/* 阻塞 pid 0 并让出 CPU。调用者负责 cli：从"检查有没有事可做"到"真正切换"
 * 之间不能让中断插进来，否则会丢掉叫醒（经典的 lost wakeup）。 */
static void block_current(void)
{
    proc_current->state = PROC_BLOCKED;
    sched_switch_away();
}

/* 把一个进程槽彻底还给系统：地址空间（含堆）、fd 表、堆游标。
 *
 * 僵尸的内核栈（PCB 里那块 4 KiB）留着不要紧，**页框**必须还回去——否则每跑
 * 一个程序就漏掉它那一份。收尾只有一个出口，所以 proc_run_file 与 reap_zombies
 * 都走这里；M5a-2 第一次实现时 proc_run_file 自己写了 half 步（只置 FREE），
 * 结果 `run hello.exe` 每次漏 48 个页框，被新加的 frames_clean 断言抓到。 */
static void release_slot(process_t *p)
{
    wait_detach(p);
    proc_fd_close_all(p);
    if (p->cwd != NULL) {
        frame_free((uint32_t)(uintptr_t)p->cwd);
        p->cwd = NULL;
    }
    vma_destroy(&p->vmas);
    p->vmas = NULL;
    paging_destroy_user_space(p->directory);
    p->directory = 0;
    p->frames = 0;
    p->brk = 0;
    memset(p->fds, 0, sizeof(p->fds));
    p->pipe_in = -1;
    p->pipe_out = -1;
    p->state = PROC_FREE;
}

/* 回收所有僵尸，返回个数 */
static int reap_zombies(void)
{
    int reaped = 0;

    for (int i = 1; i < PROC_MAX; i++) {
        if (table[i].state == PROC_EXITED) {
            release_slot(&table[i]);
            reaped++;
        }
    }
    return reaped;
}

/* ------------------------------------------------------------ 对外 */

void proc_init(void)
{
    memset(table, 0, sizeof(table));

    for (int i = 0; i < PROC_MAX; i++) {
        table[i].pid = i;
        table[i].state = PROC_FREE;
        table[i].pipe_in = -1;
        table[i].pipe_out = -1;
    }

    /* pid 0：当前执行流（shell）登记成内核线程。它的 esp 会在第一次 switch_to
     * 时被存下来，所以这里不用初始化。 */
    table[0].state = PROC_RUNNING;
    table[0].user = 0;
    table[0].stack_top = KERNEL_STACK_TOP;
    table[0].slice = PROC_SLICE_TICKS;
    copy_text(table[0].name, "shell", PROC_NAME_MAX);

    /* pid 0 的 x87 初始镜像：内核线程不做浮点，但每次切走都要 fnsave 一份、
     * 切回来要 frstor，所以先用 fninit 造一份合法的默认状态。必须在 proc_init
     * 之前把 CR0.EM/TS 清掉（见 main.c 的 fpu_enable）。 */
    fpu_init_state(&table[0].fpu_state);

    proc_current = &table[0];
    gdt_set_kernel_stack(KERNEL_STACK_TOP);
    table[0].directory = paging_kernel_directory();
    proc_started = 1;
}

/* 在子进程的栈顶摆 argc/argv，返回新的用户 esp。调用时 CR3 必须已经指向子进程。
 *
 * 布局（从高到低）：
 *     [字符串…]                      <- 贴着栈顶 0x800000 往下放
 *     [NULL][argv[n-1]]…[argv[0]][argc]   <- 返回的 esp（16 字节对齐）
 *
 * 字符串必须放在**指针数组之上**：栈是从 esp 往下长的，把字符串放在 esp 下面
 * 会被程序自己的第一个栈帧踩掉（第一次实现就是这样，argv 里全是空串）。
 * 结构化部分的起点向下取整到 16，这样 main 一进来 esp+4 是 16 的倍数，
 * 符合 i386 的调用约定。 */
static uint32_t build_user_stack(int argc, char **argv)
{
    uint32_t pointers[PROC_MAX_ARGS];
    uint32_t cursor = PROGRAM_STACK_TOP;
    uint32_t block;

    if (argc <= 0) {
        argc = 1;
    }
    if (argc > PROC_MAX_ARGS) {
        argc = PROC_MAX_ARGS;
    }

    /* 字符串：从栈顶往下依次摆，argv[0] 在最上面 */
    for (int i = argc - 1; i >= 0; i--) {
        const char *text = (argv != NULL && argv[i] != NULL) ? argv[i] : "";
        uint32_t length = strlen(text) + 1u;

        if (cursor - length < PROGRAM_STACK_BASE + 4096u) {
            pointers[i] = cursor;               /* 参数太长：指向空串，不再往下写 */
            continue;
        }
        cursor -= length;
        memcpy((void *)(uintptr_t)cursor, text, length);
        pointers[i] = cursor;
    }

    /* 指针数组 + argc 紧接在字符串下面 */
    block = (cursor - (uint32_t)(argc + 2) * 4u) & ~15u;

    uint32_t *slots = (uint32_t *)(uintptr_t)block;
    slots[0] = (uint32_t)argc;
    for (int i = 0; i < argc; i++) {
        slots[1 + i] = pointers[i];
    }
    slots[1 + argc] = 0;

    return block;
}

int proc_spawn(const char *path, int argc, char **argv, uint32_t budget,
               const char *cwd, int *load_error)
{
    const char *base;

    if (load_error != NULL) {
        *load_error = 0;
    }
    if (!proc_started) {
        return PROC_ERR_SLOT;
    }

    base = path_basename(path);

    int pid = -1;
    for (int i = 1; i < PROC_MAX; i++) {
        if (table[i].state == PROC_FREE) {
            pid = i;
            break;
        }
    }
    if (pid < 0) {
        return PROC_ERR_SLOT;
    }

    /* 先按文件大小建地址空间：镜像只映射真正用到的页，窗口其余部分保持未映射。
     * 然后**切到新空间**再读文件——fs_read 写的是 0x400000，切了 CR3 之后
     * 它才落在这个进程自己的页框里（内核区在所有空间里都映射着，所以切换期间
     * 内核照常运行，中断也没问题）。 */
    uint32_t image_size = 0;
    int result = program_probe(path, &image_size);
    if (result != 0) {
        if (load_error != NULL) {
            *load_error = result;
        }
        return PROC_ERR_LOAD;
    }

    uint32_t frames_before = frame_used();
    uint32_t directory = 0;
    vma_t *vmas = NULL;

    if (paging_create_user_space(image_size, &directory) != 0) {
        return PROC_ERR_MEM;
    }
    uint32_t image_end = PROGRAM_BASE +
        (((image_size + PAGE_BYTES - 1u) / PAGE_BYTES) * PAGE_BYTES);
    if (vma_add(&vmas, PROGRAM_BASE, image_end,
                VMA_PROT_READ | VMA_PROT_WRITE | VMA_PROT_EXEC,
                VMA_KIND_IMAGE) != 0 ||
        vma_add(&vmas, PROGRAM_STACK_BASE, PROGRAM_STACK_TOP,
                VMA_PROT_READ | VMA_PROT_WRITE, VMA_KIND_STACK) != 0) {
        vma_destroy(&vmas);
        paging_destroy_user_space(directory);
        return PROC_ERR_MEM;
    }

    paging_activate(directory);
    /* 现在问的就是**这个进程**的空间：窗口里那几页是不是真的 ring 3 可写 */
    if (!paging_user_range_ok(PROGRAM_BASE, image_size, 1) ||
        !paging_user_range_ok(PROGRAM_STACK_BASE, PROGRAM_STACK_BYTES, 1)) {
        paging_activate(paging_kernel_directory());
        vma_destroy(&vmas);
        paging_destroy_user_space(directory);
        return PROC_ERR_MEM;
    }
    uint32_t entry = PROGRAM_BASE;
    result = program_load(path, &entry);

    /* 参数也摆在子进程的栈上——同样要在它的地址空间里做 */
    uint32_t user_esp = build_user_stack(argc, argv);

    paging_activate(paging_kernel_directory());

    if (result != 0) {
        vma_destroy(&vmas);
        paging_destroy_user_space(directory);
        if (load_error != NULL) {
            *load_error = result;
        }
        return PROC_ERR_LOAD;
    }
    /* 镜像可能按需建表/页框，栈的 argv 也会兑现页；等全部建完再统计页框。 */
    uint32_t frames_used = frame_used() - frames_before;

    process_t *p = &table[pid];
    uint32_t *sp = p->stack + (PROC_STACK_BYTES / 4);

    /* 手工搭出"刚被 switch_to 切进来"的栈，布局见 kernel/arch/switch.asm：
     *   edi esi ebx ebp  eflags  ret=bootstrap  eip cs eflags esp ss
     * popfd 那个 eflags 故意不给 IF：中断由 iretd 打开，切换过程中不会被
     * 一个提前到来的中断打断。 */
    *--sp = 0x23;                                   /* ss  = USER_DS */
    *--sp = user_esp;                               /* 用户 esp（argc/argv 之上） */
    *--sp = 0x202;                                  /* iretd 的 eflags：IF=1 */
    *--sp = 0x1B;                                   /* cs  = USER_CS */
    *--sp = entry;                                  /* eip = PE 的入口 */
    *--sp = (uint32_t)(uintptr_t)proc_bootstrap;    /* switch_to 的 ret 目标 */
    *--sp = 0x002;                                  /* popfd 的 eflags */
    *--sp = 0;                                      /* ebp */
    *--sp = 0;                                      /* ebx */
    *--sp = 0;                                      /* esi */
    *--sp = 0;                                      /* edi */

    p->esp = (uint32_t)(uintptr_t)sp;
    p->stack_top = (uint32_t)(uintptr_t)(p->stack + (PROC_STACK_BYTES / 4));
    p->directory = directory;
    p->frames = frames_used;
    p->brk = 0;
    p->vmas = vmas;
    memset(p->fds, 0, sizeof(p->fds));
    p->pipe_in = -1;
    p->pipe_out = -1;
    p->cwd = NULL;
    /* 继承 shell 的当前目录：cwd 是每进程状态，不能只在 shell 里记着。
     * "/" 用 NULL 表示，省一页。 */
    if (cwd != NULL && !(cwd[0] == '/' && cwd[1] == '\0')) {
        uint32_t cwd_page = frame_alloc_low();
        if (cwd_page == 0) {
            vma_destroy(&vmas);
            paging_destroy_user_space(directory);
            return PROC_ERR_MEM;
        }
        copy_text((char *)(uintptr_t)cwd_page, cwd, FS_PATH_MAX);
        p->cwd = (char *)(uintptr_t)cwd_page;
    }
    p->waiting = NULL;
    p->wait_ticks = 0;
    p->wait_timedout = 0;
    /* 新进程第一次被调度前必须有一份合法的 x87 镜像（fninit 的默认状态）：
     * 必须在 p->state = PROC_READY 之前——READY 之后调度器就可能把 CPU 切给它。
     * proc_spawn 只在 pid 0（shell）里调用；fpu_init_state 会把当前 CPU 的 x87
     * 复位成默认值，而 pid 0 不做浮点，所以不会丢任何用户状态。 */
    fpu_init_state(&p->fpu_state);
    p->state = PROC_READY;
    p->user = 1;
    p->status = 0;
    p->cpu_ticks = 0;
    p->budget = budget;
    p->slice = PROC_SLICE_TICKS;
    copy_text(p->name, base, PROC_NAME_MAX);

    return pid;
}

int proc_spawn_piped(const char *path, int argc, char **argv, uint32_t budget,
                     const char *cwd, int pipe_in, int pipe_out, int *load_error)
{
    int pid = proc_spawn(path, argc, argv, budget, cwd, load_error);

    if (pid < 0) {
        /* 子进程没建成：把管道两端还回去，否则两个引用计数永远挂着 */
        if (pipe_in >= 0) {
            pipe_release_reader(pipe_in);
        }
        if (pipe_out >= 0) {
            pipe_release_writer(pipe_out);
        }
        return pid;
    }
    /* 安全：shell 是 pid 0，定时器不会抢占它，proc_spawn 返回后到这几行之间
     * 不会切到新进程。 */
    table[pid].pipe_in = pipe_in;
    table[pid].pipe_out = pipe_out;
    return pid;
}

int proc_pipe_in(void)
{
    return (proc_current == NULL) ? -1 : proc_current->pipe_in;
}

int proc_pipe_out(void)
{
    return (proc_current == NULL) ? -1 : proc_current->pipe_out;
}

int proc_run_file(const char *path, int argc, char **argv, const char *cwd,
                  int *status, int *load_error)
{
    int pid = proc_spawn(path, argc, argv, PROC_FOREGROUND_TICKS, cwd, load_error);

    if (pid < 0) {
        return pid;
    }

    return proc_wait_pid(pid, status);
}

/* 等一个子进程结束并回收它的槽位。管道两边要用它等两个 pid。 */
int proc_wait_pid(int pid, int *status)
{
    if (pid <= 0 || pid >= PROC_MAX) {
        return -1;
    }
    for (;;) {
        cpu_cli();
        if (table[pid].state == PROC_EXITED) {
            if (status != NULL) {
                *status = table[pid].status;
            }
            release_slot(&table[pid]);
            cpu_sti();
            return 0;
        }
        block_current();
        cpu_sti();
    }
}

int proc_kill(int pid)
{
    process_t *p;

    if (pid <= 0 || pid >= PROC_MAX) {
        return -1;
    }
    p = &table[pid];
    if (p->state == PROC_FREE || p->state == PROC_EXITED) {
        return -1;                          /* 已经死了或者从来没活过 */
    }

    /* 只有 pid 0 会执行到这里，所以 p 不可能是当前进程：直接标成僵尸即可，
     * 它保存的上下文再也不会被恢复。 */
    p->status = PROGRAM_STATUS_KILLED;
    p->state = PROC_EXITED;
    wake_shell();
    return 0;
}

int proc_reap_all(void)
{
    cpu_cli();
    int reaped = reap_zombies();      /* 与进程退出的唤醒在同一个临界区里 */
    cpu_sti();
    return reaped;
}

/* 调度临界区（G1b）：depth > 0 时照样响应中断，但不切进程。
 * 磁盘命令序列（发命令 -> 等 DRQ -> 搬扇区）必须整段跑完，中途切走再回来
 * ATA 的 BSY/DRQ 早就变了，搬到的会是别的命令的数据。 */
static uint32_t critical_depth;

void proc_critical_enter(void)
{
    critical_depth++;
}

void proc_critical_leave(void)
{
    if (critical_depth > 0) {
        critical_depth--;
    }
}

uint32_t proc_critical_depth(void)
{
    return critical_depth;
}

void proc_tick(registers_t *regs)
{
    process_t *p = proc_current;

    if (!proc_started) {
        return;
    }
    /* 等待队列超时：不管当前跑的是谁，所有阻塞进程的剩余节拍都要减 */
    for (int i = 0; i < PROC_MAX; i++) {
        process_t *w = &table[i];

        if (w->state == PROC_BLOCKED && w->waiting != NULL && w->wait_ticks > 0) {
            w->wait_ticks--;
            if (w->wait_ticks == 0) {
                w->waiting->mask &= ~(1u << i);
                w->waiting = NULL;
                w->wait_timedout = 1;
                w->state = PROC_READY;
                resched_needed = 1;
            }
        }
    }
    if (!p->user) {
        return;
    }
    /* 中断打断的是内核（程序正在 int 0x80 里）：这一拍不算用户态时间 */
    if ((regs->cs & 3u) != 3u) {
        return;
    }

    p->cpu_ticks++;

    if (critical_depth != 0) {
        return;                             /* 内核正卡在磁盘命令里：这一拍不切 */
    }

    if (p->budget != 0 && p->cpu_ticks >= p->budget) {
        console_set_color(VGA_YELLOW, VGA_BLACK);
        kprintf("[user] cpu budget exceeded (%u ticks), terminating pid %d\n",
                p->cpu_ticks, p->pid);
        console_set_color(VGA_LIGHT_GREY, VGA_BLACK);
        p->status = PROGRAM_STATUS_TIMEOUT;
        p->state = PROC_EXITED;
        wake_shell();
        resched_needed = 1;                 /* 真正切走在 EOI 之后（proc_resched） */
        return;
    }

    if (p->slice > 0) {
        p->slice--;
    }
    if (p->slice == 0 && sched_has_runnable()) {
        resched_needed = 1;
    }
}

void proc_resched(void)
{
    if (!resched_needed) {
        return;
    }
    if (critical_depth != 0) {
        return;                             /* 保留 resched_needed，等临界区结束 */
    }
    resched_needed = 0;

    if (proc_current->state == PROC_EXITED) {
        sched_switch_away();                /* 不返回 */
    }
    sched_switch();                         /* 没别人可运行就原地续时间片 */
}

/* 协作让出：把自己标成 READY、切到下一个可运行进程，回来再继续。
 * 管道读空/写满时用它——不给 D1c 引入新的进程状态，最小改动。 */
void proc_yield(void)
{
    if (!proc_started || proc_current == NULL) {
        return;
    }
    if (critical_depth != 0) {
        return;
    }
    if (sched_has_runnable()) {
        sched_switch();
    }
}

void proc_idle(void)
{
    if (!proc_started) {
        return;
    }
    /* 只有内核线程会"空闲"：有可运行的用户进程就把 CPU 借给它。
     * 键盘中断会把 pid 0 变回 READY，最迟在一个轮转周期后重新被调度。 */
    if (proc_current->pid != 0) {
        return;
    }
    if (!sched_has_runnable()) {
        return;
    }
    sched_switch();
}

void proc_exit(int status)
{
    proc_current->status = status;
    proc_current->state = PROC_EXITED;
    if (proc_current->pipe_in >= 0) {
        pipe_release_reader(proc_current->pipe_in);
        proc_current->pipe_in = -1;
    }
    if (proc_current->pipe_out >= 0) {
        pipe_release_writer(proc_current->pipe_out);
        proc_current->pipe_out = -1;
    }
    wait_detach(proc_current);
    proc_fd_close_all(proc_current);
    if (proc_current->pid != 0) {
        wake_shell();
    }
    sched_switch_away();                    /* 不返回 */
    for (;;) {
        cpu_hlt();
    }
}

int proc_is_user(void)
{
    return (proc_current != NULL) && (proc_current->user != 0);
}

int proc_current_pid(void)
{
    return (proc_current != NULL) ? proc_current->pid : -1;
}

/* ------------------------------------------------------------ ps */

void proc_list(void)
{
    int alive = 0;
    int exited = 0;

    kprintf("  pid state    ticks status frames name\n");
    for (int i = 0; i < PROC_MAX; i++) {
        const process_t *p = &table[i];

        if (p->state == PROC_FREE) {
            continue;
        }
        if (p->state == PROC_EXITED) {
            exited++;
        } else {
            alive++;
        }

        kprintf("  %3d ", p->pid);
        console_write_padded(state_text(p->state), 8);
        kprintf("%6u ", p->cpu_ticks);
        if (p->state == PROC_EXITED) {
            kprintf("%6d ", p->status);
        } else {
            kprintf("%6s ", "-");
        }
        kprintf("%6u %s\n", p->frames, p->name);
    }
    kprintf("processes: %d alive, %d exited\n", alive, exited);
}
