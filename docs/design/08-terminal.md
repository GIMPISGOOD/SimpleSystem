# 终端体验与文件改名（M6a）

> 这一篇讲滚屏回看/命令历史怎样在 console 层实现，以及 `mv` 为什么只重写目录项。
> 要改 `kernel/drivers/console.c`、`kernel/drivers/keyboard.c`、shell 的
> `read_line`，或动 FAT 改名路径时读它。

## 滚屏回看 + 命令历史

以前屏幕上的内容是"最后 25 行，滚出去就没了"，现在两头都补上：

| 按键 | 作用 |
|------|------|
| **PageUp / PageDown** | 往回 / 往前翻一屏（23 行），最多 256 行；翻回去时第 25 行是反色状态条（`-- scrollback: 17 lines back, PgDn to return --`），光标隐藏 |
| **Shift+上 / Shift+下** | 往回 / 往前**滚一行**（方向键不带 Shift 时是命令历史） |
| **Home / End** | 跳到历史最开头 / 直接回实时视图 |
| **上 / 下** | 翻命令历史（最近 8 条，重复命令不记）；往上翻时会先把手头半行存着，按回来还在 |

回看期间**新的输出不会抢屏**：视图原地不动，状态条上会追加 `(+N new)`；敲任意字符（或 End）才回到实时视图。

实现上 console 分了两层：`shadow[25][80]` 是屏幕上那 25 行的影子，`history[256][80]`
是滚出去的行。回看 = 把 history 的尾巴和 shadow 的开头拼成 25 行拷进显存——不用
重打任何东西，也不用改上层。只有键盘输入（`console_view_reset()`）或 End 才回到
实时视图；输出路径里的 `keep_view_anchor()` 把 `view_offset` 跟着推，`new_lines`
记数。shell 提示符会显示当前路径（`system:/docs> `），所以 `cd` 后不用再敲 `pwd`。

> 注：M6a 最初是 `history[128][80]`，而且新输出会跳回实时视图；后来历史扩到 256
> 行并改成"粘住视图"，见 `AGENTS.md` §4 和 `kernel/drivers/console.c`。

## `mv`：改名不搬数据

`fs_rename(old, new)` 只在目录里重写条目：读出旧条目的簇链/大小/属性，在目标目录
挂一个新条目指向同一条链，再把旧条目标记删除。顺序是**先挂新的、再摘旧的**——
反过来的话，挂新条目失败就会丢掉文件（数据还在但没人引用）。

为此把 `dir_delete_entry()` 拆成两步：`dir_unlink_entry()` 只摘目录项（改名用，
簇链所有权已经转给新条目），`dir_delete_entry()` 在它之上再释放簇链。

限制：只支持**文件**（目录改名要同时改子目录里的 `..`）；目标是目录、或者源是
只读文件时拒绝。

---

相关：`cp`/程序侧写文件见 [10-userlib.md](10-userlib.md)；滚屏用例
（`scroll_sticky`、`tick`）见 [13-testing.md](13-testing.md)。
