/* selftest.h — 文件系统自检命令（fstest）
 *
 * 有三件事没法用 shell 的 write 表达：一次写 128 KiB 的数据、把盘写满、
 * 用 255 个字符的名字建文件。它们恰好是 FAT32 阶段最需要回归的三条路径
 * （跨簇链、满盘回滚、LFN 上限），所以做成内核里的诊断命令——一条命令
 * 就能跑完，比在脚本里敲上百行命令可靠得多。
 *
 * 实现见 kernel/test/selftest.c。
 */
#ifndef KERNEL_SELFTEST_H
#define KERNEL_SELFTEST_H

/* fstest [big|names|fill]；不带参数 = big + names，all = 三样都跑。
 * 返回 0 表示全部通过。 */
int selftest_command(int argc, char **argv);

#endif /* KERNEL_SELFTEST_H */
