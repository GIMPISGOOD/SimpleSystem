/* proc.c — 进程表、调度与上下文切换
 *
 * 模型（详见 proc.h）：
 *   pid 0        内核线程 = shell 本身，栈是引导栈 0x90000，永不进 ring 3
 *   pid 1..7     用户进程，各有一块 4 KiB 内核栈，第一次执行从 proc_bootstrap 开始
 *
 * 三种切走的情形，走的是同一个 switch_to：
 *   1. 时间片用完（IRQ0）—— current 变 READY，切给下一个 READY
 *   2. pid 0 主动让出（等键盘、等子进程）—— current 变 BLOCKED，切给别人；
 *      被叫醒后从 switch_to 返回，接着跑
 *   3. 进程退出（sys_exit / 异常 / 预算超了 / 被 kill）—— current 变 EXITED，
 *      切给下一个；它再也不会被调度到，PCB 留到 wait 回收
 *
 * 一个必须记住的约束：**所有用户进程共用 0x400000 这一处 512 KiB 镜像窗口**
 * （分页是单张静态表，没有物理页分配器）。所以"窗口里同时只能装一个程序"：
 * proc_spawn() 会拒绝加载与存活进程不同的文件。每进程地址空间是 M4b 的事。
 */
#include "proc.h"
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

/* 进程内打开的文件：只有路径、偏移和长度。内核不缓存数据，
 * 每次 SYS_READ 都走 fs_read_at（单卷、顺序读，够用）。 */
typedef struct {
    int      used;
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
    int      status;         /* 退出码（EXITED 时有效） */
    uint32_t cpu_ticks;      /* 累计用户态节拍 */
    uint32_t budget;         /* 0 = 不限；到点就终止 */
    uint32_t slice;          /* 本轮还剩多少节拍 */
    char     name[PROC_NAME_MAX];
    proc_file_t fds[PROC_MAX_FDS];
    uint32_t stack[PROC_STACK_BYTES / 4];
} process_t;

static process_t  table[PROC_MAX];
static process_t *current;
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

/* 有界拷贝：目标容量由调用者给（进程名 16 字节，文件路径 512 字节） */
static void copy_text(char *dst, const char *src, uint32_t capacity)
{
    uint32_t i = 0;

    while (i + 1 < capacity && src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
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

/* 从 current 的下一个开始轮转，找第一个 READY。不含 current 自己：
 * "只此一个可运行进程"由调用者单独处理（那时不该发生切换）。 */
static process_t *sched_pick(void)
{
    int start = (current != NULL) ? current->pid : 0;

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
    current = next;
    next->state = PROC_RUNNING;
    next->slice = PROC_SLICE_TICKS;
    /* 用户进程从 ring 3 进来时压到它自己的栈顶；pid 0 用引导栈顶。
     * 这一句必须在 switch_to 之前：切换完成后的第一条中断就可能要用它。 */
    gdt_set_kernel_stack(next->stack_top);
    /* 地址空间也跟着换：不换的话两个进程会看到同一份 0x400000。 */
    paging_activate(next->directory);
}

/* 主动让出：current 变 READY，切给下一个；没有别人就原地继续（续满时间片） */
static void sched_switch(void)
{
    process_t *prev = current;
    process_t *next = sched_pick();

    if (next == NULL) {
        prev->state = PROC_RUNNING;
        prev->slice = PROC_SLICE_TICKS;
        return;
    }
    prev->state = PROC_READY;
    sched_activate(next);
    switch_to(&prev->esp, next->esp);
}

/* current 已经不可运行（BLOCKED / EXITED）：必须切走，没有可运行的就是内核 bug */
static void sched_switch_away(void)
{
    process_t *prev = current;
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
    sched_activate(next);
    switch_to(&prev->esp, next->esp);       /* 永不返回：prev 不会再被调度 */
}

/* 叫醒可能在 wait 里的 pid 0 */
static void wake_shell(void)
{
    if (table[0].state == PROC_BLOCKED) {
        table[0].state = PROC_READY;
    }
}

/* 阻塞 pid 0 并让出 CPU。调用者负责 cli：从"检查有没有事可做"到"真正切换"
 * 之间不能让中断插进来，否则会丢掉叫醒（经典的 lost wakeup）。 */
static void block_current(void)
{
    current->state = PROC_BLOCKED;
    sched_switch_away();
}

/* 回收所有僵尸，返回个数 */
static int reap_zombies(void)
{
    int reaped = 0;

    for (int i = 1; i < PROC_MAX; i++) {
        if (table[i].state == PROC_EXITED) {
            /* 僵尸的内核栈留着不要紧，地址空间必须还回去——否则退出的程序
             * 会把页框池一点点吃掉。 */
            paging_destroy_user_space(table[i].directory);
            table[i].directory = 0;
            table[i].frames = 0;
            table[i].state = PROC_FREE;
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
    }

    /* pid 0：当前执行流（shell）登记成内核线程。它的 esp 会在第一次 switch_to
     * 时被存下来，所以这里不用初始化。 */
    table[0].state = PROC_RUNNING;
    table[0].user = 0;
    table[0].stack_top = KERNEL_STACK_TOP;
    table[0].slice = PROC_SLICE_TICKS;
    copy_text(table[0].name, "shell", PROC_NAME_MAX);

    current = &table[0];
    gdt_set_kernel_stack(KERNEL_STACK_TOP);
    table[0].directory = paging_kernel_directory();
    proc_started = 1;
}

int proc_spawn(const char *path, uint32_t budget, int *load_error)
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
    if (paging_create_user_space(image_size, &directory) != 0) {
        return PROC_ERR_MEM;
    }
    uint32_t frames_used = frame_used() - frames_before;

    paging_activate(directory);
    /* 现在问的就是**这个进程**的空间：窗口里那几页是不是真的 ring 3 可写 */
    if (!paging_user_range_ok(PROGRAM_BASE, image_size, 1) ||
        !paging_user_range_ok(PROGRAM_STACK_BASE, PROGRAM_STACK_BYTES, 1)) {
        paging_activate(paging_kernel_directory());
        paging_destroy_user_space(directory);
        return PROC_ERR_MEM;
    }
    uint32_t entry = PROGRAM_BASE;
    result = program_load(path, &entry);
    paging_activate(paging_kernel_directory());

    if (result != 0) {
        paging_destroy_user_space(directory);
        if (load_error != NULL) {
            *load_error = result;
        }
        return PROC_ERR_LOAD;
    }

    process_t *p = &table[pid];
    uint32_t *sp = p->stack + (PROC_STACK_BYTES / 4);

    /* 手工搭出"刚被 switch_to 切进来"的栈，布局见 kernel/arch/switch.asm：
     *   edi esi ebx ebp  eflags  ret=bootstrap  eip cs eflags esp ss
     * popfd 那个 eflags 故意不给 IF：中断由 iretd 打开，切换过程中不会被
     * 一个提前到来的中断打断。 */
    *--sp = 0x23;                                   /* ss  = USER_DS */
    *--sp = PROGRAM_STACK_TOP;                      /* 用户 esp */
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
    memset(p->fds, 0, sizeof(p->fds));
    p->state = PROC_READY;
    p->user = 1;
    p->status = 0;
    p->cpu_ticks = 0;
    p->budget = budget;
    p->slice = PROC_SLICE_TICKS;
    copy_text(p->name, base, PROC_NAME_MAX);

    return pid;
}

int proc_run_file(const char *path, int *status, int *load_error)
{
    int pid = proc_spawn(path, PROC_FOREGROUND_TICKS, load_error);

    if (pid < 0) {
        return pid;
    }

    for (;;) {
        cpu_cli();
        if (table[pid].state == PROC_EXITED) {
            if (status != NULL) {
                *status = table[pid].status;
            }
            table[pid].state = PROC_FREE;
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

void proc_tick(registers_t *regs)
{
    process_t *p = current;

    if (!proc_started || !p->user) {
        return;
    }
    /* 中断打断的是内核（程序正在 int 0x80 里）：这一拍不算用户态时间 */
    if ((regs->cs & 3u) != 3u) {
        return;
    }

    p->cpu_ticks++;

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
    resched_needed = 0;

    if (current->state == PROC_EXITED) {
        sched_switch_away();                /* 不返回 */
    }
    sched_switch();                         /* 没别人可运行就原地续时间片 */
}

void proc_idle(void)
{
    if (!proc_started) {
        return;
    }
    /* 只有内核线程会"空闲"：有可运行的用户进程就把 CPU 借给它。
     * 键盘中断会把 pid 0 变回 READY，最迟在一个轮转周期后重新被调度。 */
    if (current->pid != 0) {
        return;
    }
    if (!sched_has_runnable()) {
        return;
    }
    sched_switch();
}

void proc_exit(int status)
{
    current->status = status;
    current->state = PROC_EXITED;
    if (current->pid != 0) {
        wake_shell();
    }
    sched_switch_away();                    /* 不返回 */
    for (;;) {
        cpu_hlt();
    }
}

int proc_current_pid(void)
{
    return (current != NULL) ? current->pid : -1;
}

/* ------------------------------------------------------------ 文件表 */

/* 所有 fd 操作都作用在 current 上：系统调用进来时 current 就是发起者。 */

int proc_fd_open(const char *path)
{
    process_t *p = current;
    fs_entry_t entry;
    int slot = -1;

    if (!proc_started || p == NULL || p->pid == 0) {
        return FS_ERR_IO;                  /* 内核线程没有用户内存，也不该开文件 */
    }
    if (strlen(path) >= FS_PATH_MAX) {
        return FS_ERR_BAD_NAME;
    }

    int result = fs_stat(path, &entry);
    if (result != FS_OK) {
        return result;
    }
    if ((entry.attr & FS_ATTR_DIR) != 0) {
        return FS_ERR_IS_DIR;
    }

    for (int i = 0; i < PROC_MAX_FDS; i++) {
        if (!p->fds[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        return PROC_ERR_NO_FD;
    }

    p->fds[slot].used = 1;
    p->fds[slot].offset = 0;
    p->fds[slot].size = entry.size;
    copy_text(p->fds[slot].path, path, FS_PATH_MAX);

    return slot;
}

int proc_fd_read(int fd, void *buffer, uint32_t length)
{
    process_t *p = current;

    if (!proc_started || p == NULL || fd < 0 || fd >= PROC_MAX_FDS) {
        return FS_ERR_IO;
    }
    proc_file_t *file = &p->fds[fd];
    if (!file->used) {
        return PROC_ERR_NO_FD;
    }
    if (file->offset >= file->size) {
        return 0;                          /* 到文件末尾了 */
    }

    uint32_t remaining = file->size - file->offset;
    if (length > remaining) {
        length = remaining;
    }

    int result = fs_read_at(file->path, file->offset, buffer, length);
    if (result < 0) {
        return result;
    }
    file->offset += (uint32_t)result;

    return result;
}

int proc_fd_close(int fd)
{
    process_t *p = current;

    if (!proc_started || p == NULL || fd < 0 || fd >= PROC_MAX_FDS) {
        return FS_ERR_IO;
    }
    if (!p->fds[fd].used) {
        return PROC_ERR_NO_FD;
    }
    memset(&p->fds[fd], 0, sizeof(p->fds[fd]));

    return 0;
}

/* ------------------------------------------------------------ ps */

static void pad(const char *text, int width)
{
    console_write(text);
    for (int i = (int)strlen(text); i < width; i++) {
        console_putc(' ');
    }
}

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
        pad(state_text(p->state), 8);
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
