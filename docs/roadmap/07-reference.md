# 路线图参考（替代旧附录 A–D）

旧版 `docs/ROADMAP.md` 的四个附录（A 程序 ABI 速查、B 内存布局、C 命令现状与目标、
D 决策记录）停留在早期阶段，和当前系统差异很大，已删除。旧文字可在 git 历史中查
（例如 `git log -- docs/ROADMAP.md`）。当前事实请查下面的权威入口，不要照抄旧表。

| 主题 | 权威入口 |
|------|----------|
| 程序 ABI、PE32 加载、`argv`、重定位边界 | [design/07-pe32.md](../design/07-pe32.md)、[kernel/include/loader.h](../../kernel/include/loader.h) |
| ring 3、`int 0x80` 入口、用户指针检查 | [design/03-user-mode-syscalls.md](../design/03-user-mode-syscalls.md)、[kernel/include/syscall.h](../../kernel/include/syscall.h) |
| 用户侧 libc（stdio/time/math/signal/errno） | [design/10-userlib.md](../design/10-userlib.md)、[userlib/](../../userlib/) |
| 内存布局、页表、guard page、按需分页、高内存窗口 | [AGENTS.md §4](../../AGENTS.md)、[design/04-paging.md](../design/04-paging.md)、[design/09-memory-window.md](../design/09-memory-window.md) |
| 显示后端与字符网格镜像地址 | [design/11-display.md](../design/11-display.md)、`build/layout.json`（由 `tools/check_layout.py` 生成） |
| shell 命令、内置命令与 PATH | [README.md](../../README.md)、[kernel/shell/shell.c](../../kernel/shell/shell.c) 的 `commands[]`、[programs/](../../programs/) |
| 调度、进程、文件系统 | [design/05-scheduler.md](../design/05-scheduler.md)、[design/06-processes.md](../design/06-processes.md)、[design/01-filesystem-fat.md](../design/01-filesystem-fat.md) |
| 测试矩阵、`fstest`、`paging` 自检 | [design/13-testing.md](../design/13-testing.md)、[tools/smoke_test.ps1](../../tools/smoke_test.ps1)、[tools/unit_test.c](../../tools/unit_test.c) |
| 设计决定与非目标 | [design/12-decisions.md](../design/12-decisions.md) |

阶段记录本身在 [00-early-baseline.md](00-early-baseline.md) 到
[06-stages-21-25.md](06-stages-21-25.md)；其中 00 和 03 是历史快照，不代表现状。
下一大版本规划见 [08-v2-plan.md](08-v2-plan.md)（规划中，尚未实施）。
