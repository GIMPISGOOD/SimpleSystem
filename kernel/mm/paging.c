/* paging.c — 页表、恒等映射与用户地址空间
 *
 * 这里只有两件事：把页表搭出来并打开 CR0.PG，以及回答"这个地址可不可用"。
 * 没有按需分页、没有换出、没有物理页分配器——映射表是静态的，搭一次用到底。
 *
 * 一个必须先说清楚的前提：**分页是恒等映射**。虚拟地址 == 物理地址，所以
 * 打开 CR0.PG 的那条指令之后，紧接着要取的下一条指令地址仍然有效。这也意味着
 * 这份实现不能用来"把某段物理内存搬到别处"，只能用来**限制谁能看见哪一段**。
 */
#include "paging.h"
#include "console.h"
#include "frame.h"
#include "program.h"
#include "string.h"
#include "types.h"

/* ---- 控制寄存器 ---- */
#define CR0_PG 0x80000000u
#define CR0_WP 0x00010000u

static inline uint32_t read_cr0(void)
{
    uint32_t value;
    __asm__ __volatile__("mov %%cr0, %0" : "=r"(value));
    return value;
}

static inline void write_cr0(uint32_t value)
{
    __asm__ __volatile__("mov %0, %%cr0" : : "r"(value) : "memory");
}

static inline uint32_t read_cr2(void)
{
    uint32_t value;
    __asm__ __volatile__("mov %%cr2, %0" : "=r"(value));
    return value;
}

static inline uint32_t read_cr3(void)
{
    uint32_t value;
    __asm__ __volatile__("mov %%cr3, %0" : "=r"(value));
    return value;
}

static inline void write_cr3(uint32_t value)
{
    __asm__ __volatile__("mov %0, %%cr3" : : "r"(value) : "memory");
}

/* ---- 页目录索引与页表索引 ---- */
#define PD_INDEX(address) (((address) >> 22) & 0x3FFu)
#define PT_INDEX(address) (((address) >> 12) & 0x3FFu)

/* pid 0 的页目录与内核页表。必须 4 KiB 对齐：CR3 的低 12 位是标志位，
 * 错位的页目录会被硬件当成"带了一堆奇怪的标志"。check_layout.py 在构建期
 * 断言这两个符号的地址对齐，因为运行期错位只会表现为莫名其妙的 #PF。
 *
 * 用户页表不在这里：M4b 之后它们是**每进程**的，由 frame_alloc() 从页框池里拿
 * （见 paging_create_user_space）。这份内核页表则被所有页目录共用。 */
static uint32_t page_directory[1024] __attribute__((aligned(4096)));
static uint32_t kernel_table[1024] __attribute__((aligned(4096)));

/* 高内存窗口的页表：所有地址空间共用（用户页目录会把这个 PDE 一起拷过去）。
 * 放在 .bss 而不是从页框池拿：窗口是用来访问页框池的，不能自己依赖页框池。 */
static uint32_t window_table[WINDOW_SLOTS] __attribute__((aligned(4096)));

#define WINDOW_INDEX (WINDOW_BASE >> 22)

/* 用户区分 511 个页目录项：1..511 覆盖 0x00400000--0x7FFFFFFF。
 * 0x80000000 以上（除 0xF0000000 窗口）一个页表都不该有。 */
#define USER_PD_FIRST  1u
#define USER_PD_LAST   ((PROGRAM_STACK_TOP - 1u) >> 22)

static int paging_active;

/* 编译期断言：用户区必须从页目录 1 开始、到 511 结束（2 GiB 上界），并且
 * 程序/栈/guard 都页对齐；否则下面的索引计算会静默映射到错误地址。 */
typedef char paging_user_top_check[
    (PD_INDEX(PROGRAM_BASE) == USER_PD_FIRST &&
     PD_INDEX(PROGRAM_STACK_TOP - 1u) == USER_PD_LAST &&
     USER_PD_LAST == 511u) ? 1 : -1];

typedef char paging_user_align_check[
    ((PROGRAM_BASE % PAGE_BYTES) == 0u &&
     (PROGRAM_STACK_BASE % PAGE_BYTES) == 0u &&
     (PROGRAM_STACK_TOP % PAGE_BYTES) == 0u &&
     (PROGRAM_STACK_GUARD % PAGE_BYTES) == 0u) ? 1 : -1];

/* 栈下方必须留得出一页 guard，且 guard 不能和栈顶重叠 */
typedef char paging_user_guard_check[
    ((PROGRAM_STACK_BASE - PROGRAM_STACK_GUARD) == PAGE_BYTES &&
     (PROGRAM_STACK_GUARD > PROGRAM_BASE)) ? 1 : -1];

/* ------------------------------------------------------------ 建表 */

/* 把 table 里 [first, last] 这些页表项填成"恒等映射到 base + i * 4 KiB"。
 * 页框地址就是页面起始地址本身——恒等映射的全部内容。 */
static void map_run(uint32_t *table, uint32_t base, uint32_t first, uint32_t last,
                    uint32_t flags)
{
    for (uint32_t index = first; index <= last; index++) {
        table[index] = (base + index * PAGE_BYTES) | flags;
    }
}

/* 在页目录 pd 里找 address 对应的 PTE（create=1 时按需从低池分配一张用户
 * 页表）。address 必须在用户区 [PROGRAM_BASE, PROGRAM_STACK_TOP) 内；内核区、
 * guard 与保留的 0x80000000 以上都返回 NULL。 */
static uint32_t *user_entry_in(uint32_t *pd, uint32_t address, int create)
{
    uint32_t pd_index;
    uint32_t pde;
    uint32_t pt_phys;

    if (address < PROGRAM_BASE || address >= PROGRAM_STACK_TOP) {
        return NULL;
    }
    pd_index = PD_INDEX(address);
    if (pd_index < USER_PD_FIRST || pd_index > USER_PD_LAST) {
        return NULL;
    }
    pde = pd[pd_index];
    if ((pde & PAGE_PRESENT) == 0) {
        if (!create) {
            return NULL;
        }
        pt_phys = frame_alloc_low();
        if (pt_phys == 0) {
            return NULL;
        }
        memset((void *)(uintptr_t)pt_phys, 0, PAGE_BYTES);
        pd[pd_index] = pt_phys | PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
        pde = pd[pd_index];
    }
    if ((pde & PAGE_USER) == 0 || (pde & PAGE_SIZE_4M) != 0) {
        return NULL;
    }
    return (uint32_t *)(uintptr_t)(pde & PAGE_FRAME_MASK) + PT_INDEX(address);
}

static const uint32_t *active_directory(void);

static uint32_t *active_pd(void)
{
    return (uint32_t *)(uintptr_t)active_directory();
}

static uint32_t *user_entry(uint32_t address, int create)
{
    return user_entry_in(active_pd(), address, create);
}

/* 预留页的 PTE：PRESENT=0；PROT_NONE 清 USER；可写时置 WRITE。 */
static uint32_t reserved_flags(uint32_t prot)
{
    uint32_t flags = PAGE_SOFT_RESERVED;

    if ((prot & (PAGE_PROT_READ | PAGE_PROT_WRITE | PAGE_PROT_EXEC)) != 0) {
        flags |= PAGE_USER;
    }
    if ((prot & PAGE_PROT_WRITE) != 0) {
        flags |= PAGE_WRITE;
    }
    return flags;
}

/* present 页的 PTE（不含帧地址）：同样按 prot 决定 U/W；PROT_NONE 只给内核。 */
static uint32_t present_flags(uint32_t prot)
{
    uint32_t flags = PAGE_PRESENT;

    if ((prot & (PAGE_PROT_READ | PAGE_PROT_WRITE | PAGE_PROT_EXEC)) != 0) {
        flags |= PAGE_USER;
    }
    if ((prot & PAGE_PROT_WRITE) != 0) {
        flags |= PAGE_WRITE;
    }
    return flags;
}

static void build_tables(void)
{
    const uint32_t supervisor = PAGE_PRESENT | PAGE_WRITE;
    const uint32_t guard_index = KERNEL_STACK_GUARD / PAGE_BYTES;

    memset(page_directory, 0, sizeof(page_directory));
    memset(kernel_table, 0, sizeof(kernel_table));

    /* 内核区：0--4 MiB 恒等映射，但把 guard 那一页（0x84000）空出来。
     * 空出来之后内核栈只有 0x85000--0x90000 这 44 KiB 可用。
     * 1--4 MiB 也在这里：它是物理页框池，内核要能直接读写刚分配的页框。 */
    map_run(kernel_table, 0, 0, guard_index - 1u, supervisor);
    map_run(kernel_table, 0, guard_index + 1u, KERNEL_MAP_LIMIT / PAGE_BYTES - 1u,
            supervisor);

    /* 页目录只装 0 号项（内核区）。1..511 号项（0x00400000--0x7FFFFFFF）
     * 留给用户进程：pid 0 自己**没有**用户窗口，每进程的页表由
     * paging_create_user_space() 按需建。其余项全为零 —— 任何别的地址都
     * 没有页表，访问即 #PF。 */
    page_directory[0] = (uint32_t)(uintptr_t)kernel_table | PAGE_PRESENT | PAGE_WRITE;

    /* 高内存窗口：4 MiB 的 VA 对应 1024 个可换的物理页。初始全部不映射。 */
    memset(window_table, 0, sizeof(window_table));
    page_directory[WINDOW_INDEX] =
        (uint32_t)(uintptr_t)window_table | PAGE_PRESENT | PAGE_WRITE;
}

/* 装载 CR3 之前先核一遍最容易写错的那几条。
 * 一旦打开分页，内核自己就跑在页表上；映射错了只会看到黑屏或三重故障，
 * 所以宁可在这里返回 -1，让 report() 打出一行 [fail] 并停在那里。 */
static int tables_sane(void)
{
    const uint32_t guard_index = KERNEL_STACK_GUARD / PAGE_BYTES;

    if ((page_directory[0] & (PAGE_PRESENT | PAGE_USER)) != PAGE_PRESENT) {
        return 0;                                  /* 内核区不能给用户 */
    }

    /* pid 0 不该有任何用户页表；PD[512..] 除窗口外也必须为空。 */
    for (uint32_t index = 1; index < 1024u; index++) {
        if (index == WINDOW_INDEX) {
            if ((page_directory[index] & (PAGE_PRESENT | PAGE_USER)) != PAGE_PRESENT) {
                return 0;
            }
            continue;
        }
        if (page_directory[index] != 0) {
            return 0;
        }
    }

    if (kernel_table[0] != (0u | PAGE_PRESENT | PAGE_WRITE)) {
        return 0;                                  /* 恒等映射：第 0 页 -> 0x0000 */
    }
    if ((kernel_table[guard_index] & PAGE_PRESENT) != 0) {
        return 0;
    }
    if ((kernel_table[KERNEL_MAP_LIMIT / PAGE_BYTES - 1u] & PAGE_PRESENT) == 0) {
        return 0;
    }

    /* 页表自己必须在内核映射范围内（否则 paging_lookup 会踩到未映射的地址） */
    if (!paging_lookup((uint32_t)(uintptr_t)page_directory, NULL)) {
        return 0;
    }
    return 1;
}

int paging_init(void)
{
    if (paging_active) {
        return 0;
    }

    /* 先挂 #PF 处理函数，再打开分页：万一映射有问题，至少还有一行诊断 */
    page_fault_init();

    build_tables();
    if (!tables_sane()) {
        return -1;
    }

    write_cr3((uint32_t)(uintptr_t)page_directory);

    /* WP=1：内核也不能写只读页。现在没有只读页，但这条位子留着——
     * 以后把内核 .text 标成只读时，它才是真的保护，而不是"内核想写就能写"。 */
    write_cr0(read_cr0() | CR0_PG | CR0_WP);

    paging_active = 1;
    return 0;
}

int paging_enabled(void)
{
    return paging_active;
}

uint32_t paging_directory(void)
{
    return read_cr3();
}

uint32_t paging_cr0(void)
{
    return read_cr0();
}

uint32_t paging_fault_address(void)
{
    return read_cr2();
}

/* ------------------------------------------------------------ 查询 */

/* 当前生效的页目录。分页还没打开时（init 过程中）用静态的那份；
 * 打开之后以 CR3 为准——用户进程的系统调用里，CR3 指向的就是它自己的空间，
 * 这个函数因此自动回答了"这个地址在**当前进程**里可不可用"。 */
static const uint32_t *active_directory(void)
{
    if (!paging_active) {
        return page_directory;
    }
    return (const uint32_t *)(uintptr_t)(read_cr3() & PAGE_FRAME_MASK);
}

int paging_lookup_in(uint32_t directory, uint32_t address, uint32_t *entry)
{
    const uint32_t *pd = (const uint32_t *)(uintptr_t)(directory & PAGE_FRAME_MASK);
    uint32_t directory_entry = pd[PD_INDEX(address)];
    const uint32_t *table;
    uint32_t item;

    if ((directory_entry & PAGE_PRESENT) == 0) {
        return 0;
    }
    if ((directory_entry & PAGE_SIZE_4M) != 0) {
        /* 本项目一张 4 MiB 页都没用。真遇到了说明页目录被人改过，
         * 与其猜，不如当成"没命中"。 */
        return 0;
    }

    /* 恒等映射的副作用：页表的物理地址就是它的虚拟地址，可以直接当下标用。
     * 内核页表与进程页表都在 0--4 MiB 里，这一点由 frame_init() 的范围保证。 */
    table = (const uint32_t *)(uintptr_t)(directory_entry & PAGE_FRAME_MASK);
    item  = table[PT_INDEX(address)];
    if ((item & PAGE_PRESENT) == 0) {
        return 0;
    }
    if (entry != NULL) {
        *entry = item;
    }
    return 1;
}

/* 取原始页表项，**不要求 present**。
 *
 * 区间检查需要这个：按需分页的预留页 PRESENT=0，但它是合法缓冲，
 * 用 paging_lookup() 会在第一道门就被判死。 */
static int raw_entry(uint32_t address, uint32_t *entry)
{
    const uint32_t *pd = active_directory();
    uint32_t directory_entry = pd[PD_INDEX(address)];

    if ((directory_entry & PAGE_PRESENT) == 0 || (directory_entry & PAGE_SIZE_4M) != 0) {
        return 0;
    }
    const uint32_t *table = (const uint32_t *)(uintptr_t)(directory_entry & PAGE_FRAME_MASK);
    *entry = table[PT_INDEX(address)];
    return 1;
}

int paging_lookup(uint32_t address, uint32_t *entry)
{
    return paging_lookup_in((uint32_t)(uintptr_t)active_directory(), address, entry);
}

/* 让 TLB 忘掉这一页（改了页表项之后必须做） */
static void invalidate_page(uint32_t address)
{
    __asm__ __volatile__("invlpg (%0)" : : "r"(address) : "memory");
}

void *paging_window_map(uint32_t slot, uint32_t frame)
{
    if (slot >= WINDOW_SLOTS) {
        return 0;
    }
    window_table[slot] = (frame & PAGE_FRAME_MASK) | PAGE_PRESENT | PAGE_WRITE;
    invalidate_page(WINDOW_BASE + slot * PAGE_BYTES);

    return (void *)(uintptr_t)(WINDOW_BASE + slot * PAGE_BYTES);
}

void paging_window_unmap(uint32_t slot)
{
    if (slot >= WINDOW_SLOTS) {
        return;
    }
    window_table[slot] = 0;
    invalidate_page(WINDOW_BASE + slot * PAGE_BYTES);
}

int paging_map_user(uint32_t address, uint32_t frame, uint32_t prot)
{
    uint32_t *pte = user_entry(address, 1);

    if (pte == NULL || (frame & (PAGE_BYTES - 1u)) != 0u) {
        return -1;
    }
    if (*pte != 0) {
        return -1;                             /* 已经映射/预留过了 */
    }
    *pte = (frame & PAGE_FRAME_MASK) | present_flags(prot);
    invalidate_page(address);
    return 0;
}

int paging_reserve_user(uint32_t address, uint32_t prot)
{
    uint32_t *pte = user_entry(address, 1);

    if (pte == NULL) {
        return -1;
    }
    if (*pte != 0) {
        return -1;                             /* 已经映射/预留过了 */
    }
    *pte = reserved_flags(prot);
    invalidate_page(address);
    return 0;
}

int paging_map_cow_user(uint32_t address, uint32_t frame)
{
    uint32_t *pte;
    uint32_t value;

    if ((frame & (PAGE_BYTES - 1u)) != 0u || !frame_get(frame)) {
        return -1;
    }
    pte = user_entry(address, 1);
    if (pte == NULL || *pte != 0) {
        frame_free(frame);
        return -1;
    }
    value = (frame & PAGE_FRAME_MASK) | PAGE_PRESENT | PAGE_USER | PAGE_SOFT_COW;
    *pte = value;
    invalidate_page(address);
    return 0;
}

int paging_protect_cow(uint32_t address)
{
    uint32_t *pte = user_entry(address, 0);
    uint32_t entry;
    uint32_t frame;

    if (pte == NULL) {
        return -1;
    }
    entry = *pte;
    if ((entry & (PAGE_PRESENT | PAGE_USER)) != (PAGE_PRESENT | PAGE_USER) ||
        (entry & PAGE_SOFT_COW) != 0) {
        return -1;
    }
    frame = entry & PAGE_FRAME_MASK;
    if (frame_refcount(frame) <= 1u) {
        return -1;                             /* 没共享的页不需要 COW */
    }
    *pte = (entry & ~PAGE_WRITE) | PAGE_SOFT_COW;
    invalidate_page(address);
    return 0;
}

int paging_cow_break(uint32_t address)
{
    uint32_t *pte = user_entry(address, 0);
    uint32_t entry;
    uint32_t frame;
    uint32_t refs;
    uint32_t fresh;
    void *old_window;
    void *new_window;

    if (pte == NULL) {
        return 0;
    }
    entry = *pte;
    if ((entry & (PAGE_PRESENT | PAGE_USER | PAGE_SOFT_COW)) !=
        (PAGE_PRESENT | PAGE_USER | PAGE_SOFT_COW)) {
        return 0;
    }
    frame = entry & PAGE_FRAME_MASK;
    refs = frame_refcount(frame);
    if (refs <= 1u) {
        /* 只剩这一份映射了：不用复制，直接把只读的 COW 页升级成可写。 */
        *pte = (entry & ~(PAGE_SOFT_COW | PAGE_WRITE)) | PAGE_WRITE;
        invalidate_page(address);
        return 1;
    }

    fresh = frame_alloc();
    if (fresh == 0) {
        return 0;
    }
    old_window = paging_window_map(1, frame);
    new_window = paging_window_map(0, fresh);
    if (old_window == NULL || new_window == NULL) {
        if (old_window != NULL) {
            paging_window_unmap(1);
        }
        if (new_window != NULL) {
            paging_window_unmap(0);
        }
        frame_free(fresh);
        return 0;
    }
    memcpy(new_window, old_window, PAGE_BYTES);
    paging_window_unmap(0);
    paging_window_unmap(1);

    frame_free(frame);                         /* 放弃旧页的一个引用（别的映射还在） */
    *pte = (fresh & PAGE_FRAME_MASK) | PAGE_PRESENT | PAGE_USER | PAGE_WRITE;
    invalidate_page(address);
    return 1;
}

/* 按需分页的核心：检查 PTE，如果是预留区就兑现成真页框。
 * 返回 1 = 已处理（调用者重试那条指令）；0 = 不是预留区，交给上层报错。 */
int paging_fault_in(uint32_t address)
{
    uint32_t *pte = user_entry(address, 0);
    uint32_t entry;
    uint32_t frame;

    if (pte == NULL) {
        return 0;
    }
    entry = *pte;
    if ((entry & (PAGE_PRESENT | PAGE_SOFT_RESERVED)) != PAGE_SOFT_RESERVED) {
        return 0;                              /* 没预留过：这是真的越界/野指针 */
    }
    /* 预留但 PROT_NONE（没有 USER 位）：页不兑现，交给上层按真错误处理。 */
    if ((entry & PAGE_USER) == 0) {
        return 0;
    }

    frame = frame_alloc();
    if (frame == 0) {
        return 0;                              /* 页框没了：按真错误处理，杀掉进程 */
    }
    memset(paging_window_map(0, frame), 0, PAGE_BYTES);
    paging_window_unmap(0);

    /* 保留预留页是否可写：堆/栈预留时写了 WRITE，PAGE_PROT_WRITE 之外的读页
     * 兑现后也不该突然变得可写。 */
    *pte = (frame & PAGE_FRAME_MASK) | PAGE_PRESENT | PAGE_USER |
           (entry & PAGE_WRITE);
    invalidate_page(address);
    return 1;
}

/* 批量设置一个页区的权限。调用者（mprotect）已经用 VMA 保证覆盖；
 * 这里碰到 PTE 为 0（未映射）就失败，不主动造页。 */
int paging_protect_user_range(uint32_t start, uint32_t end, uint32_t prot)
{
    if ((start & (PAGE_BYTES - 1u)) != 0u || (end & (PAGE_BYTES - 1u)) != 0u ||
        start > end) {
        return -1;
    }
    if (start < PROGRAM_BASE || end > PROGRAM_STACK_TOP) {
        return -1;
    }

    int want_user = (prot & (PAGE_PROT_READ | PAGE_PROT_WRITE | PAGE_PROT_EXEC)) != 0;
    int want_write = (prot & PAGE_PROT_WRITE) != 0;

    for (uint32_t page = start; page < end; page += PAGE_BYTES) {
        uint32_t *pte = user_entry(page, 0);
        uint32_t entry;
        uint32_t value;

        if (pte == NULL) {
            return -1;
        }
        entry = *pte;
        if (entry == 0) {
            return -1;
        }
        if ((entry & PAGE_PRESENT) != 0) {
            value = entry;
            if (want_user) {
                value |= PAGE_USER;
            } else {
                value &= ~PAGE_USER;
            }
            if (!want_write) {
                value &= ~(PAGE_WRITE | PAGE_SOFT_COW);
            } else if ((entry & PAGE_SOFT_COW) != 0 ||
                       frame_refcount(entry & PAGE_FRAME_MASK) > 1u) {
                value |= PAGE_SOFT_COW;
                value &= ~PAGE_WRITE;
            } else {
                value &= ~PAGE_SOFT_COW;
                value |= PAGE_WRITE;
            }
        } else if ((entry & PAGE_SOFT_RESERVED) != 0) {
            value = PAGE_SOFT_RESERVED |
                    (want_user ? PAGE_USER : 0u) |
                    (want_write ? PAGE_WRITE : 0u);
        } else {
            return -1;
        }
        if (value != entry) {
            *pte = value;
            invalidate_page(page);
        }
    }
    return 0;
}

static int table_empty(const uint32_t *pt)
{
    for (uint32_t index = 0; index < 1024u; index++) {
        if (pt[index] != 0) {
            return 0;
        }
    }
    return 1;
}

void paging_unmap_user_range(uint32_t start, uint32_t end)
{
    if ((start & (PAGE_BYTES - 1u)) != 0u || (end & (PAGE_BYTES - 1u)) != 0u ||
        start >= end) {
        return;
    }
    if (start < PROGRAM_BASE || end > PROGRAM_STACK_TOP) {
        return;
    }

    uint32_t *pd = active_pd();

    for (uint32_t page = start; page < end; page += PAGE_BYTES) {
        uint32_t pd_index = PD_INDEX(page);
        uint32_t pde = pd[pd_index];
        uint32_t *pt;
        uint32_t index;
        uint32_t entry;

        if (pd_index < USER_PD_FIRST || pd_index > USER_PD_LAST ||
            (pde & PAGE_PRESENT) == 0 || (pde & PAGE_USER) == 0 ||
            (pde & PAGE_SIZE_4M) != 0) {
            continue;
        }
        pt = (uint32_t *)(uintptr_t)(pde & PAGE_FRAME_MASK);
        index = PT_INDEX(page);
        entry = pt[index];
        if (entry == 0) {
            continue;
        }
        if ((entry & PAGE_PRESENT) != 0) {
            frame_free(entry & PAGE_FRAME_MASK);
        }
        pt[index] = 0;
        invalidate_page(page);

        if (table_empty(pt)) {
            pd[pd_index] = 0;
            frame_free(pde & PAGE_FRAME_MASK);
        }
    }
}

uint32_t paging_kernel_directory(void)
{
    return (uint32_t)(uintptr_t)page_directory;
}

void paging_activate(uint32_t directory)
{
    if ((read_cr3() & PAGE_FRAME_MASK) != (directory & PAGE_FRAME_MASK)) {
        write_cr3(directory & PAGE_FRAME_MASK);
    }
}

int paging_create_user_space(uint32_t image_bytes, uint32_t *directory)
{
    uint32_t pd_phys;
    uint32_t *pd;
    uint32_t image_pages;
    uint32_t index;

    if (image_bytes == 0) {
        image_bytes = 1;
    }
    image_pages = (image_bytes + PAGE_BYTES - 1u) / PAGE_BYTES;
    if (image_pages > PROGRAM_MAX_BYTES / PAGE_BYTES) {
        return -1;
    }

    /* 页目录与页表必须住在恒等映射区（< 4 MiB）：内核直接把它们当指针写 */
    pd_phys = frame_alloc_low();
    if (pd_phys == 0) {
        return -1;
    }
    pd = (uint32_t *)(uintptr_t)pd_phys;
    memset(pd, 0, PAGE_BYTES);
    pd[0] = page_directory[0];                 /* 内核区：与 pid 0 共用一个页表 */
    pd[WINDOW_INDEX] = page_directory[WINDOW_INDEX];   /* 高内存窗口也共用 */

    /* 程序镜像：只映射文件真正占用的页。用户页表在 user_entry_in() 里按需
     * 分配；镜像跨过 4 MiB 边界时会用到第二张表。 */
    for (index = 0; index < image_pages; index++) {
        uint32_t address = PROGRAM_BASE + index * PAGE_BYTES;
        uint32_t frame = frame_alloc();
        uint32_t *pte;

        if (frame == 0) {
            paging_destroy_user_space(pd_phys);
            return -1;
        }
        pte = user_entry_in(pd, address, 1);
        if (pte == NULL) {
            frame_free(frame);
            paging_destroy_user_space(pd_phys);
            return -1;
        }
        *pte = (frame & PAGE_FRAME_MASK) | PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
        memset(paging_window_map(0, frame), 0, PAGE_BYTES);
    }

    /* 用户栈：16 页，独立于镜像；下面那一页不映射 = 栈溢出 guard。
     * B2 之后只**预留**不分配：真正压到哪页，由 #PF 兑现（16 页 -> 常常只用 1 页）。 */
    for (uint32_t address = PROGRAM_STACK_BASE; address < PROGRAM_STACK_TOP;
         address += PAGE_BYTES) {
        uint32_t *pte = user_entry_in(pd, address, 1);
        if (pte == NULL) {
            paging_destroy_user_space(pd_phys);
            return -1;
        }
        *pte = reserved_flags(PAGE_PROT_READ | PAGE_PROT_WRITE);
    }
    paging_window_unmap(0);

    *directory = pd_phys;
    return 0;
}

void paging_destroy_user_space(uint32_t directory)
{
    uint32_t *pd = (uint32_t *)(uintptr_t)(directory & PAGE_FRAME_MASK);

    if (directory == 0 || directory == paging_kernel_directory()) {
        return;                                /* 内核那份不归这里管 */
    }
    for (uint32_t pd_index = USER_PD_FIRST; pd_index <= USER_PD_LAST; pd_index++) {
        uint32_t pde = pd[pd_index];

        if ((pde & PAGE_PRESENT) == 0 || (pde & PAGE_USER) == 0 ||
            (pde & PAGE_SIZE_4M) != 0) {
            continue;
        }
        uint32_t *pt = (uint32_t *)(uintptr_t)(pde & PAGE_FRAME_MASK);
        for (uint32_t index = 0; index < 1024u; index++) {
            if ((pt[index] & PAGE_PRESENT) != 0) {
                frame_free(pt[index] & PAGE_FRAME_MASK);
            }
        }
        frame_free((uint32_t)(uintptr_t)pt);
        pd[pd_index] = 0;
    }
    frame_free(directory);
}

int paging_user_range_ok(uint32_t address, uint32_t length, int need_write)
{
    uint32_t page;
    uint32_t last;

    if (length == 0) {
        return 1;                                  /* 空区间：不用碰页表 */
    }
    if (address + length < address) {
        return 0;                                  /* 32 位地址回绕 */
    }

    /* 两端都换算成"页起始地址"再比较。这里一开始写成 page >= address+length-1
     * （页地址与字节地址比大小），那段区间终止在映射区末尾时就会多查一页：
     * 0x400000 + 512 KiB 的最后一项会去查 0x480000，然后被正确拒绝——
     * 于是"整个程序窗口可写"这条自检失败，而真正的原因在比较的两边不对齐。 */
    page = address & PAGE_FRAME_MASK;
    last = (address + length - 1u) & PAGE_FRAME_MASK;

    for (;;) {
        uint32_t entry;

        if (!raw_entry(page, &entry)) {
            return 0;
        }
        if ((entry & PAGE_PRESENT) == 0 && (entry & PAGE_SOFT_RESERVED) != 0) {
            /* 预留页（只有软件位、没有 present）也是合法缓冲：内核写它之前
             * #PF 会先把它兑现成真页框。PROT_NONE 的预留页没有 USER，不算。 */
            if ((entry & PAGE_USER) == 0) {
                return 0;
            }
            if (need_write && (entry & PAGE_WRITE) == 0) {
                return 0;
            }
        } else {
            if ((entry & (PAGE_PRESENT | PAGE_USER)) != (PAGE_PRESENT | PAGE_USER)) {
                return 0;
            }
            /* COW 只读页对用户来说是可写的：写故障会先复制再放行。 */
            if (need_write && (entry & PAGE_WRITE) == 0 &&
                (entry & PAGE_SOFT_COW) == 0) {
                return 0;
            }
        }
        if (page >= last) {
            return 1;
        }
        page += PAGE_BYTES;
    }
}

/* ------------------------------------------------------------ 报告 */

static const char *flags_text(uint32_t flags)
{
    if ((flags & PAGE_PRESENT) == 0) {
        return "not mapped";
    }
    if ((flags & PAGE_USER) != 0) {
        return ((flags & PAGE_WRITE) != 0) ? "user rw" : "user ro";
    }
    return ((flags & PAGE_WRITE) != 0) ? "supervisor rw" : "supervisor ro";
}

/* 只取 P/W/U 三位：报告要说的是"谁能干什么"，不是每个硬件标志位 */
static uint32_t page_flags(uint32_t address)
{
    uint32_t entry;
    uint32_t flags;

    if (!paging_lookup(address, &entry)) {
        return 0;
    }
    flags = PAGE_PRESENT;
    if ((entry & PAGE_WRITE) != 0) {
        flags |= PAGE_WRITE;
    }
    if ((entry & PAGE_USER) != 0) {
        flags |= PAGE_USER;
    }
    return flags;
}

static void report_run(uint32_t start, uint32_t end, uint32_t flags)
{
    uint32_t pages = (end - start) / PAGE_BYTES;

    kprintf("  0x%08x-0x%08x  ", start, end);
    console_write_padded(flags_text(flags), 16);
    kprintf("%5u %s\n", pages, (pages == 1) ? "page " : "pages");
}

void paging_report(void)
{
    uint32_t start = 0;

    kprintf("paging: CR3=0x%08x  CR0=0x%08x  (PG=%u, WP=%u)\n",
            read_cr3(), read_cr0(),
            (read_cr0() & CR0_PG) ? 1u : 0u,
            (read_cr0() & CR0_WP) ? 1u : 0u);

    /* 内核区 0--4 MiB 逐页报告（guard 页必须显示 not mapped）。 */
    while (start < KERNEL_MAP_LIMIT) {
        uint32_t flags = page_flags(start);
        uint32_t end   = start + PAGE_BYTES;

        while (end < KERNEL_MAP_LIMIT && page_flags(end) == flags) {
            end += PAGE_BYTES;
        }
        report_run(start, end, flags);
        start = end;
    }

    /* 用户区 0x00400000--0x80000000：页目录项为 0 的部分合成一段 not mapped；
     * 只有真正有页表的 4 MiB 段才逐页展开（每进程按需建表，通常只有一两张）。 */
    const uint32_t *pd = active_directory();
    uint32_t unmapped_start = 0;

    for (uint32_t pd_index = USER_PD_FIRST; pd_index <= USER_PD_LAST; pd_index++) {
        uint32_t base = pd_index << 22;
        uint32_t pde = pd[pd_index];

        if (pde == 0) {
            if (unmapped_start == 0) {
                unmapped_start = base;
            }
            continue;
        }
        if (unmapped_start != 0) {
            report_run(unmapped_start, base, 0);
            unmapped_start = 0;
        }
        uint32_t end = base + PAGE_BYTES;
        uint32_t flags = page_flags(base);
        while (end < base + (1024u * PAGE_BYTES)) {
            uint32_t next = page_flags(end);
            if (next != flags) {
                report_run(base, end, flags);
                base = end;
                flags = next;
            }
            end += PAGE_BYTES;
        }
        report_run(base, end, flags);
    }
    if (unmapped_start != 0) {
        report_run(unmapped_start, PROGRAM_STACK_TOP, 0);
    }

    /* 0x80000000 以上除窗口外应当一个页表都没有。真有的话就是有人在 init 之后
     * 动了页目录，这种"悄悄多映射了一段"的事必须说出来。 */
    uint32_t extra = 0;
    for (uint32_t index = PD_INDEX(PROGRAM_STACK_TOP); index < 1024u; index++) {
        if (index == WINDOW_INDEX) {
            continue;                          /* 高内存窗口是常驻的，不算异常 */
        }
        if (pd[index] != 0) {
            extra++;
        }
    }
    if (extra != 0) {
        kprintf("  WARNING: %u page-directory entries above 0x80000000 are set\n", extra);
    } else {
        kprintf("  above 0x%08x: no page tables at all\n", PROGRAM_STACK_TOP);
    }
}
