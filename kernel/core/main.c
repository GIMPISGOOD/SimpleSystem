/* main.c — 内核入口与初始化顺序
 *
 * 初始化顺序是有依赖的，不能随意调换：
 *   console  -> 其余模块都可能打印
 *   gdt      -> 装用户段和 TSS；IDT 里的门选择子也依赖它
 *   idt      -> 异常处理先就位，后面出错才能看见原因
 *   syscall  -> 在 idt 之后安装 0x80 的 DPL3 门，覆盖默认的 spurious 项
 *   paging   -> 在 idt 之后挂 #PF、再打开 CR0.PG；之后每一步都跑在页表上，
 *               所以后面这些初始化顺带就是"恒等映射没漏"的一次实测
 *   pic      -> 重映射后中断才不会和异常向量冲突
 *   keyboard -> 注册 IRQ1 处理函数并放开屏蔽
 *   time     -> PIT 100 Hz，注册 IRQ0 并放开屏蔽；此时还不能真的计时，
 *               因为中断整体是关的（最后那句 sti 才开始走表）
 *   ata/fs   -> 驱动文件系统
 *   program  -> 用 E820 确认程序窗口与用户栈确实可用，并确认它们在页表里
 *   fpu      -> 清 CR0.EM/TS、置 MP，x87 指令才真的可用；必须在 proc 之前，
 *               因为 proc_init() 就要用 fninit/fnsave 造 pid 0 的初始镜像
 *   proc     -> 把当前执行流登记成 pid 0（内核线程 = shell），后面才有"进程"可切
 *   sti      -> 最后才开中断，此时所有处理函数都已就绪
 */
#include "ata.h"
#include "console.h"
#include "display.h"
#include "fat16.h"
#include "frame.h"
#include "font.h"
#include "gdt.h"
#include "idt.h"
#include "io.h"
#include "keyboard.h"
#include "loader.h"
#include "paging.h"
#include "rtc.h"
#include "pipe.h"
#include "pic.h"
#include "proc.h"
#include "shell.h"
#include "syscall.h"
#include "time.h"
#include "types.h"
#include "vbe.h"

static void print_banner(void)
{
    console_set_color(VGA_LIGHT_CYAN, VGA_BLACK);
    kprintf("==============================================\n");
    kprintf("  x86-32 Kernel  (protected mode, no libc)\n");
    kprintf("==============================================\n");
    console_set_color(VGA_LIGHT_GREY, VGA_BLACK);
}

static void report(const char *name, int status)
{
    if (status == 0) {
        console_set_color(VGA_LIGHT_GREEN, VGA_BLACK);
        kprintf("[ ok ] %s\n", name);
    } else {
        console_set_color(VGA_LIGHT_RED, VGA_BLACK);
        kprintf("[fail] %s\n", name);
    }
    console_set_color(VGA_LIGHT_GREY, VGA_BLACK);
}

/* 字形来源是编译期生成的字符串，所以这一行单独拼，不走 report() */
static void report_font(void)
{
    console_set_color(VGA_LIGHT_GREEN, VGA_BLACK);
    if (font_is_custom()) {
        kprintf("[ ok ] VGA font (%s)\n", font_source());
    } else {
        kprintf("[ ok ] VGA font (ROM)\n");
    }
    console_set_color(VGA_LIGHT_GREY, VGA_BLACK);
}

/* VBE 探测（Bochs/QEMU 的 dispi 端口）：只查不切模式。 */
static void report_vbe(void)
{
    if (vbe_probe() == 0) {
        console_set_color(VGA_LIGHT_GREEN, VGA_BLACK);
        kprintf("[ ok ] vbe: bochs dispi id 0x%x, fb base 0x%x (available)\n",
                vbe_id(), vbe_probe_framebuffer());
    } else {
        console_set_color(VGA_YELLOW, VGA_BLACK);
        kprintf("[warn] vbe: no dispi interface (text only)\n");
    }
    console_set_color(VGA_LIGHT_GREY, VGA_BLACK);
}

/* 显示后端：分页就绪之后才有机会切到像素模式（framebuffer 要映射） */
static void report_display(void)
{
    if (display_kind() == DISPLAY_FRAMEBUFFER) {
        console_set_color(VGA_LIGHT_GREEN, VGA_BLACK);
        kprintf("[ ok ] display: framebuffer %ux%ux%u, %ux%u cells\n",
                vbe_width(), vbe_height(), vbe_bpp(), DISPLAY_COLS, DISPLAY_ROWS);
    } else {
        console_set_color(VGA_LIGHT_GREEN, VGA_BLACK);
        kprintf("[ ok ] display: text %ux%u\n", DISPLAY_COLS, DISPLAY_ROWS);
    }
    console_set_color(VGA_LIGHT_GREY, VGA_BLACK);
}

/* ---------------------------------------------------------------------------
 * x87 FPU 的硬件开关（CR0 的 EM/MP/TS 三位）
 *
 * 用户程序用 x87 做浮点，内核自己不做浮点；这三位决定 x87 指令是直接执行还是
 * 陷入 #NM：
 *   EM=0：x87 指令正常交给 FPU 执行（EM=1 时每条 x87 指令都会 #NM）
 *   MP=1：WAIT/FWAIT 与 TS 联动（标准设置；本内核不做惰性切换，TS 恒 0）
 *   TS=0：不做惰性上下文切换。每个进程的 x87 镜像由调度器显式 fnsave/frstor
 *         （见 kernel/proc/proc.c 的 sched_switch_to），不靠 #NM 按需保存。
 *
 * 只改这三位该清/该置的位，其余位（PG/PE/WP/ET…）原样保留——尤其 CR0.PG 正
 * 开着分页，绝不能碰。QEMU 复位后 EM=0、TS=0 但 MP=0，这里统一成标准值，不
 * 依赖固件/模拟器的默认状态。
 *
 * 必须在任何 fnsave/frstor/fninit 之前调用：proc_init() 就会 fpu_init_state()
 * 造 pid 0 的初始镜像，用户进程首次执行前也要有 CR0.EM=0、TS=0。 */
#define CR0_MP 0x00000002u
#define CR0_EM 0x00000004u
#define CR0_TS 0x00000008u

static void fpu_enable(void)
{
    uint32_t value;

    __asm__ __volatile__("mov %%cr0, %0" : "=r"(value));
    value &= ~(CR0_EM | CR0_TS);
    value |= CR0_MP;
    __asm__ __volatile__("mov %0, %%cr0" : : "r"(value) : "memory");
}

void kernel_main(void)
{
    console_init();
    console_clear();

    /* 字形要在打印横幅之前换好，否则屏幕上会同时出现两套字体 */
    font_init();
    report_font();

    print_banner();

    gdt_init();
    report("GDT + TSS (ring 3 segments)", 0);

    idt_init();
    report("IDT", 0);

    report("real time clock", rtc_init());
    report("pipe buffers (4 x 512 bytes)", pipe_init());

    int syscall_status = syscall_init();
    report("int 0x80 (DPL 3, IF=0)", syscall_status);
    if (syscall_status != 0) {
        kprintf("       hint: vector 0x80 is not an interrupt gate, so syscalls do not\n");
        kprintf("             run with interrupts off and the 'no locking' argument breaks.\n");
    }

    /* 页框池要在分页之后、任何 proc_spawn 之前就位 */
    int frame_status = frame_init();
    if (frame_status == 0) {
        kprintf("[ ok ] physical frames: %u frames, %u MiB pool\n",
                frame_total(), (frame_total() * FRAME_BYTES) / (1024u * 1024u));
    } else {
        kprintf("[fail] physical frames\n");
    }
    if (frame_status != 0) {
        kprintf("       hint: E820 must describe at least 1 MiB of usable RAM above\n");
        kprintf("             1 MiB; without frames no process can be created.\n");
    }

    int paging_status = paging_init();
    report("paging + guard pages", paging_status);
    if (paging_status != 0) {
        kprintf("       hint: the page tables failed their self-check, so paging was\n");
        kprintf("             left off. Run 'paging' to see what is in the tables.\n");
    }

    report_vbe();

    /* 有 dispi 就切到像素后端；切换会把屏幕清空，所以切完立刻重画 shadow。
     * 像素模式下 0xB8000 仍有一份字符镜像，回归脚本照旧读它。 */
    if (display_try_framebuffer() == DISPLAY_FRAMEBUFFER) {
        console_redraw();
    }
    report_display();

    /* 显示层自检：滚屏搬的是不是镜像、镜像搬得对不对。跑完屏幕恢复原样。 */
    {
        int checks = 0;
        int failures = display_selftest(&checks);

        if (failures == 0) {
            kprintf("[ ok ] display selftest: %d checks\n", checks);
        } else {
            kprintf("[fail] display selftest: %d checks, %d failed\n", checks, failures);
        }
    }

    pic_init();
    report("8259A remap", 0);

    keyboard_init();
    report("PS/2 keyboard (IRQ1)", 0);

    int time_status = time_init();
    report("PIT 100 Hz (IRQ0)", time_status);
    if (time_status != 0) {
        kprintf("       hint: the PIT counter did not read back sensibly, so user\n");
        kprintf("             programs have no time limit (a loop would hang the box).\n");
    }

    int ata_status = ata_init();
    report("ATA disk", ata_status);
    if (ata_status != 0) {
        kprintf("       hint: no ATA disk answered. Attach build/disk.img as an\n");
        kprintf("             IDE disk (primary master) in the VM settings.\n");
    }

    int fs_status = fs_init();
    const char *fs_label = "filesystem";
    if (fs_status == 0) {
        /* 变体是挂载之后才知道的，所以自检行按实际结果打印 FAT16 / FAT32 */
        fs_label = fs_get_info()->is_fat32 ? "FAT32 filesystem" : "FAT16 filesystem";
    }
    report(fs_label, fs_status);
    if (fs_status != 0 && ata_status == 0) {
        kprintf("       hint: the disk answered IDENTIFY but has no FAT16/FAT32 volume.\n");
        kprintf("             Is it build/disk.img, not a blank virtual disk?\n");
    }

    int program_status = program_init();
    report("user program area (E820)", program_status);
    if (program_status != 0) {
        kprintf("       hint: the E820 map must cover the 512 KiB program window\n");
        kprintf("             at 0x400000 and the 64 KiB user stack at 0x7F0000.\n");
    }

    /* x87 开关必须在 proc_init() 之前：proc_init 里的 fpu_init_state() 会执行
     * fninit/fnsave，CR0.EM=1 或 TS=1 时会变成 #NM；也必须在首次进入用户态前。 */
    fpu_enable();

    /* 把当前执行流登记成 pid 0：从这一刻起 shell 是"进程表里的内核线程"，
     * 能把自己阻塞在等键盘/等子进程上，把 CPU 让给 spawn 出去的程序。 */
    proc_init();
    report("process table (pid 0 = shell)", 0);

    cpu_sti();
    kprintf("\nType 'help' for a list of commands.\n\n");

    shell_run();

    for (;;) {
        cpu_hlt();
    }
}
