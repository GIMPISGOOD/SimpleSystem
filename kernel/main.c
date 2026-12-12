/* main.c — 内核入口与初始化顺序
 *
 * 初始化顺序是有依赖的，不能随意调换：
 *   console  -> 其余模块都可能打印
 *   idt      -> 异常处理先就位，后面出错才能看见原因
 *   pic      -> 重映射后中断才不会和异常向量冲突
 *   keyboard -> 注册 IRQ1 处理函数并放开屏蔽
 *   ata/fs   -> 驱动文件系统
 *   sti      -> 最后才开中断，此时所有处理函数都已就绪
 */
#include "ata.h"
#include "console.h"
#include "fat16.h"
#include "idt.h"
#include "io.h"
#include "keyboard.h"
#include "pic.h"
#include "shell.h"
#include "types.h"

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

void kernel_main(void)
{
    console_init();
    console_clear();
    print_banner();

    idt_init();
    report("IDT", 0);

    pic_init();
    report("8259A remap", 0);

    keyboard_init();
    report("PS/2 keyboard (IRQ1)", 0);

    int ata_status = ata_init();
    report("ATA disk", ata_status);
    if (ata_status != 0) {
        kprintf("       hint: no ATA disk answered. Attach build/disk.img as an\n");
        kprintf("             IDE disk (primary master) in the VM settings.\n");
    }

    int fs_status = fs_init();
    report("FAT16 filesystem", fs_status);
    if (fs_status != 0 && ata_status == 0) {
        kprintf("       hint: the disk answered IDENTIFY but has no FAT16 volume.\n");
        kprintf("             Is it build/disk.img, not a blank virtual disk?\n");
    }

    cpu_sti();
    kprintf("\nType 'help' for a list of commands.\n\n");

    shell_run();

    for (;;) {
        cpu_hlt();
    }
}
