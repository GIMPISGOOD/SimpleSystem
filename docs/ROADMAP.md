# 路线图（索引）

阶段 0–27 与 28a 已全部完成。本文件只做索引；各阶段的计划、实现结果和踩过的坑拆在
`docs/roadmap/` 下。当前事实（命令、内存布局、构建/测试方法、设计取舍）以
[README.md](../README.md)、[AGENTS.md](../AGENTS.md) 和 [docs/design/](design/)
为准，路线图里的旧快照只作历史记录。

> 拆分说明：旧版单文件 `docs/ROADMAP.md` 的四个附录（A 程序 ABI、B 内存布局、
> C 命令现状与目标、D 决策记录）已删除——它们停留在早期阶段，和当前系统差异很大。
> 替代入口见 [roadmap/07-reference.md](roadmap/07-reference.md)；需要查旧文字时
> 用 git 历史。

## 阶段记录

| 文件 | 内容 |
|------|------|
| [00-early-baseline.md](roadmap/00-early-baseline.md) | 早期基线：M1 评估快照、阶段 0–9 速览（历史） |
| [01-stages-0-5.md](roadmap/01-stages-0-5.md) | 阶段 0–5：构建、FAT 重构、文件系统能力、FAT32、字体、命令与帮助 |
| [02-stages-6-9.md](roadmap/02-stages-6-9.md) | 阶段 6–9：分页、定时器/抢占、进程、程序运行环境 |
| [03-early-plan.md](roadmap/03-early-plan.md) | 早期测试策略、提交序列、风险登记（历史） |
| [04-stages-10-16.md](roadmap/04-stages-10-16.md) | 阶段 10–16：整洁性还债、libc A1–A3、malloc 与错误码 |
| [05-stages-17-20.md](roadmap/05-stages-17-20.md) | 阶段 17–20：高内存窗口、终端回看、按需分页、文件流与管道 |
| [06-stages-21-25.md](roadmap/06-stages-21-25.md) | 阶段 21–25：管道/stdin、VBE、卷一致性、`/BIN` 与 PATH、libc 补全 |
| [07-reference.md](roadmap/07-reference.md) | 旧附录的替代：当前事实该看哪里 |
| [08-v2-plan.md](roadmap/08-v2-plan.md) | V2 规划（阶段 26–43，决定记录、阶段分解与阶段 26–28a 实现结果） |

## 相关入口

- 当前状态与交接摘要：[AGENTS.md](../AGENTS.md)
- 设计散文（按主题）：[docs/design/](design/)
- 测试与验证：[docs/design/13-testing.md](design/13-testing.md)
- 设计取舍与记录：[docs/design/12-decisions.md](design/12-decisions.md)
