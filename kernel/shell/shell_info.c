/* shell_info.c — 信息与整机命令：mem / paging / info / font / echo / clear / reboot
 *
 * 从 shell.c 拆出来的：这些命令只读各模块的状态或者直接操作控制台。
 */
#include "ata.h"
#include "boot_info.h"
#include "font.h"
#include "frame.h"
#include "io.h"
#include "paging.h"
#include "rtc.h"
#include "proc.h"
#include "selftest.h"
#include "time.h"
#include "shell_internal.h"

int cmd_clear(int argc, char **argv)
{
    UNUSED(argc);
    UNUSED(argv);
    console_clear();
    return 0;
}

/* tick <n>：每 ~30 ms 打一行，共 n 行。
 *
 * 它不是玩具：滚屏回看的"后台输出不抢屏"需要一个**慢速输出源**才能在自动化里
 * 稳定验证（别的命令都是一瞬间打完，按键根本赶不上）。顺便也是演示滚动的好材料。 */
int cmd_tick(int argc, char **argv)
{
    uint32_t count = 0;

    if (argc < 2) {
        kprintf("usage: tick <lines> (each line ~30 ms apart)\n");
        return 1;
    }
    for (const char *cursor = argv[1]; *cursor >= '0' && *cursor <= '9'; cursor++) {
        count = count * 10u + (uint32_t)(*cursor - '0');
        if (count > 1000u) {
            break;
        }
    }
    if (count == 0) {
        kprintf("tick: need a positive line count\n");
        return 1;
    }
    if (count > 1000u) {
        count = 1000u;
    }

    for (uint32_t i = 0; i < count; i++) {
        kprintf("tick %u/%u\n", i + 1, count);
        /* 等 3 个节拍（30 ms）：让出 CPU 的同时让按键事件有机会插进来 */
        uint32_t target = time_ticks() + 3u;
        while ((int32_t)(time_ticks() - target) < 0) {
            proc_idle();               /* 让后台进程跑，同时等节拍前进 */
        }
    }
    return 0;
}

/* date：打印 RTC 时间（写盘用的就是它） */
int cmd_date(int argc, char **argv)
{
    rtc_time_t now;

    (void)argc;
    (void)argv;
    if (rtc_read(&now) != 0) {
        kprintf("date: cannot read the real time clock\n");
        return 1;
    }
    kprintf("%04u-%02u-%02u %02u:%02u:%02u\n",
            now.year, now.month, now.day, now.hour, now.minute, now.second);
    return 0;
}

int cmd_echo(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        if (i > 1) {
            console_putc(' ');
        }
        console_write(argv[i]);
    }
    console_putc('\n');
    return 0;
}

/* 字体开关：切换之后整屏（包括已经画好的文字）立刻按新字形重画，
 * 所以这也是"字体上传失败"时的退路——`font rom` 一句话就回到原样。 */
int cmd_font(int argc, char **argv)
{
    if (argc > 1) {
        if (strcmp(argv[1], "rom") == 0) {
            font_select(0);
        } else if (strcmp(argv[1], "custom") == 0) {
            font_select(1);
        } else {
            kprintf("usage: font [rom|custom]\n");
            return 1;
        }
    }

    if (font_is_custom()) {
        kprintf("font: custom 8x16, %s\n", font_source());
    } else {
        kprintf("font: VGA ROM 8x16\n");
    }
    return 0;
}

/* spawn / run 共用的失败说明：process 层的错误码 + loader 透传的 FS 错误码 */
int cmd_mem(int argc, char **argv)
{
    UNUSED(argc);
    UNUSED(argv);

    const boot_info_t *bi = boot_info();
    if (bi->magic != BOOT_INFO_MAGIC) {
        kprintf("mem: invalid boot info (magic=0x%08x)\n", bi->magic);
        return 1;
    }

    const e820_entry_t *entries = boot_info_e820();
    kprintf("E820 memory map: %u entries\n", bi->e820_count);
    console_write("  ");
    console_write_padded("base", 18);
    console_write_padded("length", 18);
    console_write("type\n");

    for (uint32_t i = 0; i < bi->e820_count; i++) {
        kprintf("  %08x%08x  %08x%08x  %u%s\n",
                (uint32_t)(entries[i].base >> 32), (uint32_t)entries[i].base,
                (uint32_t)(entries[i].length >> 32), (uint32_t)entries[i].length,
                entries[i].type,
                (entries[i].type == 1) ? " (usable)" : "");
    }
    return 0;
}

/* 页表实况 + 自检。之所以值得一条独立命令：分页正确与否在屏幕上看不出来，
 * 只能逐条问页表（见 kernel/test/paging_test.c）。 */
int cmd_paging(int argc, char **argv)
{
    UNUSED(argc);
    UNUSED(argv);

    paging_report();
    return (paging_selftest() == 0) ? 0 : 1;
}

int cmd_info(int argc, char **argv)
{
    UNUSED(argc);
    UNUSED(argv);

    const ata_device_t *disk = ata_device();
    const fs_info_t    *fs   = fs_get_info();

    if (disk->present) {
        kprintf("disk: %s\n", disk->model);
        kprintf("  size: %u sectors (%u KiB)\n", disk->sector_count, disk->sector_count / 2);
    } else {
        kprintf("disk: no ATA device\n");
    }

    if (fs->mounted) {
        uint32_t free_clusters = 0;
        int free_ok = (fs_free_clusters(&free_clusters) == FS_OK);

        kprintf("filesystem: %s, label '%s'\n", fs->is_fat32 ? "FAT32" : "FAT16",
                fs->volume_label);
        kprintf("  cluster size: %u bytes (%u sectors)\n", fs->cluster_bytes, fs->sectors_per_cluster);
        kprintf("  clusters: %u\n", fs->cluster_count);
        if (free_ok) {
            kprintf("  free: %u clusters (%u KiB)\n", free_clusters,
                    (free_clusters * fs->cluster_bytes) / 1024);
        } else {
            kprintf("  free: unknown\n");
        }
        kprintf("  capacity: %u KiB\n", (fs->cluster_count * fs->cluster_bytes) / 1024);
        kprintf("  disk i/o: %u ticks serviced while waiting\n", ata_wait_ticks());
    } else {
        kprintf("filesystem: not mounted\n");
    }

    /* 物理页框：进程的镜像、栈、页表都从这里拿，所以它是"还能开几个进程"的答案 */
    kprintf("memory: %u of %u frames used (%u KiB of %u KiB pool)\n",
            frame_used(), frame_total(),
            (frame_used() * FRAME_BYTES) / 1024,
            (frame_total() * FRAME_BYTES) / 1024);
    return 0;
}

int cmd_reboot(int argc, char **argv)
{
    UNUSED(argc);
    UNUSED(argv);

    kprintf("rebooting...\n");

    /* 向 8042 键盘控制器发脉冲复位，这是最通用的重启方式 */
    for (int i = 0; i < 100; i++) {
        if ((inb(0x64) & 0x02) == 0) {
            break;
        }
    }
    outb(0x64, 0xFE);

    cpu_cli();
    for (;;) {
        cpu_hlt();
    }
    return 0;                     /* 不会执行到这里 */
}

/* ---------------------------------------------------------------- 输入 */

/* 命令历史：线性数组，满了就把最旧的挤掉。重复命令不记。 */

