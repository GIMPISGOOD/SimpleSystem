/* gdt.c — 安装完整的 GDT 与 TSS
 *
 * 段描述符是运行期拼出来的（不是静态字节表），因为 TSS 描述符里要填 TSS 结构
 * 的地址，那个地址只有链接器才知道。拼装逻辑集中在 gdt_set_entry() 一处，
 * 其余都是常量参数。
 */
#include "gdt.h"
#include "types.h"

#define GDT_ENTRY_COUNT 6

/* 描述符访问权限字节 */
#define ACCESS_KERNEL_CODE 0x9A   /* P=1 DPL=0 S=1 代码，可读 */
#define ACCESS_KERNEL_DATA 0x92   /* P=1 DPL=0 S=1 数据，可写 */
#define ACCESS_USER_CODE   0xFA   /* P=1 DPL=3 S=1 代码，可读 */
#define ACCESS_USER_DATA   0xF2   /* P=1 DPL=3 S=1 数据，可写 */
#define ACCESS_TSS         0x89   /* P=1 DPL=0 S=0 类型 9：32 位可用 TSS */

/* 粒度/标志字节的高 4 位 */
#define FLAGS_4K_32BIT     0xC0   /* G=1（限长单位 4 KiB）+ D/B=1（32 位） */
#define FLAGS_BYTE_GRAN    0x00   /* TSS 的限长按字节算 */

typedef struct PACKED {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_middle;
    uint8_t  access;
    uint8_t  granularity;        /* 限长高 4 位 + 标志位 */
    uint8_t  base_high;
} gdt_entry_t;

typedef struct PACKED {
    uint16_t limit;
    uint32_t base;
} gdt_ptr_t;

/* 32 位 TSS。这里只需要 esp0/ss0：其它字段是给硬件任务切换用的，
 * 本项目不用硬件任务（不 ljmp 到 TSS），保持为 0 即可。 */
typedef struct PACKED {
    uint32_t prev_tss;
    uint32_t esp0, ss0;
    uint32_t esp1, ss1;
    uint32_t esp2, ss2;
    uint32_t cr3;
    uint32_t eip, eflags;
    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi;
    uint32_t es, cs, ss, ds, fs, gs;
    uint32_t ldt;
    uint16_t trap;
    uint16_t iomap_base;
} tss_t;

static gdt_entry_t gdt[GDT_ENTRY_COUNT];
static gdt_ptr_t   gdt_descriptor;
static tss_t       tss;

/* 见 gdt.h 里的说明：这块栈专供 ring 3 -> ring 0 的栈切换。
 * 放在 .bss，由镜像的零填充保证初始状态；对齐到 16 字节只是为了让栈帧好读。 */
static uint8_t user_entry_stack[USER_ENTRY_STACK_BYTES] __attribute__((aligned(16)));

extern void gdt_flush(const gdt_ptr_t *descriptor);
extern void tss_flush(uint16_t selector);

static void gdt_set_entry(uint32_t index, uint32_t base, uint32_t limit,
                          uint8_t access, uint8_t flags)
{
    gdt[index].limit_low   = (uint16_t)(limit & 0xFFFFu);
    gdt[index].base_low    = (uint16_t)(base & 0xFFFFu);
    gdt[index].base_middle = (uint8_t)((base >> 16) & 0xFFu);
    gdt[index].access      = access;
    gdt[index].granularity = (uint8_t)(((limit >> 16) & 0x0Fu) | (flags & 0xF0u));
    gdt[index].base_high   = (uint8_t)((base >> 24) & 0xFFu);
}

void gdt_init(void)
{
    /* TSS 本体在 .bss 里，镜像已经把它清零，这里只填真正会被 CPU 读的字段。 */
    tss.ss0 = GDT_SEL_KERNEL_DATA;
    tss.esp0 = (uint32_t)(uintptr_t)(user_entry_stack + USER_ENTRY_STACK_BYTES);

    /* 偏移超过限长 = 没有 I/O 位图 = ring 3 的 in/out 一律 #GP。
     * 用户程序想碰硬件只能走系统调用，这正是我们要的。 */
    tss.iomap_base = (uint16_t)sizeof(tss_t);

    gdt_set_entry(0, 0, 0, 0, 0);                                     /* 空描述符 */
    gdt_set_entry(1, 0, 0xFFFFFu, ACCESS_KERNEL_CODE, FLAGS_4K_32BIT);
    gdt_set_entry(2, 0, 0xFFFFFu, ACCESS_KERNEL_DATA, FLAGS_4K_32BIT);
    gdt_set_entry(3, 0, 0xFFFFFu, ACCESS_USER_CODE,   FLAGS_4K_32BIT);
    gdt_set_entry(4, 0, 0xFFFFFu, ACCESS_USER_DATA,   FLAGS_4K_32BIT);
    gdt_set_entry(5, (uint32_t)(uintptr_t)&tss, sizeof(tss_t) - 1,
                  ACCESS_TSS, FLAGS_BYTE_GRAN);

    gdt_descriptor.limit = (uint16_t)(sizeof(gdt) - 1);
    gdt_descriptor.base  = (uint32_t)(uintptr_t)gdt;

    gdt_flush(&gdt_descriptor);
    tss_flush(GDT_SEL_TSS);
}

void gdt_set_kernel_stack(uint32_t esp0)
{
    tss.esp0 = esp0;
}
