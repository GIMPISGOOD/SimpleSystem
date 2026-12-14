/* shell_internal.h — shell 各文件之间的内部契约
 *
 * 用户可见的接口只有 shell.h 里的 shell_run()。这个头文件管的是"命令表在
 * shell.c，命令实现在 shell_fs/shell_proc/shell_info.c"这件事：命令表要引用
 * 那些函数，分页提示与路径解析又是所有命令共用的工具。
 *
 * 拆分的界线是按依赖来的：文件系统命令只碰 fat16.h，进程命令只碰 proc.h，
 * 信息命令只读各模块状态。这样任何一组改动都不会牵动另外两组。
 */
#ifndef KERNEL_SHELL_INTERNAL_H
#define KERNEL_SHELL_INTERNAL_H

#include "console.h"
#include "fat16.h"
#include "string.h"
#include "types.h"

/* ---- 各命令共用的尺寸 ---- */
#define SHELL_LINE_MAX   320          /* 名字上限 255，加上命令和参数要装得下 */
#define SHELL_ARG_MAX    8
#define SHELL_LIST_MAX   20           /* ls 每页 20 条 */
#define SHELL_READ_MAX   2048         /* cat 每次读 2 KiB */
#define SHELL_TEXT_MAX   512          /* write 的文本上限 */
#define SHELL_PAGE_LINES 22           /* cat 每页 22 行，留出提示与命令行 */

/* ---- 共用的小工具（实现都在 shell.c）---- */
/* 当前目录：shell 自己持有（fs_* 层没有 cwd 概念），cd/pwd 与路径折叠都要它 */
extern char shell_current_dir[FS_PATH_MAX];

const char *fs_error_text(int status);
int  resolve_path(const char *input, char *out, size_t capacity);
int  path_argument(const char *command, const char *input, char *out);
int  page_prompt(void);

/* 程序搜索路径（shell_path.c）：默认 /BIN，用 ';' 分隔，最多 4 项 */
extern char shell_search_path[FS_PATH_MAX];
int  shell_resolve_program(const char *name, char *out, size_t capacity);
int  cmd_path(int argc, char **argv);

/* 执行一条程序命令行：argv[start] 是程序，后面可接参数与一个 '|'（shell_proc.c） */
int  shell_run_program(const char *command, int argc, char **argv, int start);

/* ---- 命令实现：按类别分在三个文件里 ---- */
int cmd_ls(int argc, char **argv);
int cmd_cat(int argc, char **argv);
int cmd_write(int argc, char **argv);
int cmd_rm(int argc, char **argv);
int cmd_mkdir(int argc, char **argv);
int cmd_rmdir(int argc, char **argv);
int cmd_mv(int argc, char **argv);
int cmd_cd(int argc, char **argv);
int cmd_pwd(int argc, char **argv);
int cmd_df(int argc, char **argv);
int cmd_fsck(int argc, char **argv);

int cmd_help(int argc, char **argv);

int cmd_run(int argc, char **argv);
int cmd_spawn(int argc, char **argv);
int cmd_ps(int argc, char **argv);
int cmd_kill(int argc, char **argv);
int cmd_reap(int argc, char **argv);

int cmd_mem(int argc, char **argv);
int cmd_paging(int argc, char **argv);
int cmd_info(int argc, char **argv);
int cmd_font(int argc, char **argv);
int cmd_echo(int argc, char **argv);
int cmd_date(int argc, char **argv);
int cmd_tick(int argc, char **argv);
int cmd_clear(int argc, char **argv);
int cmd_reboot(int argc, char **argv);

#endif /* KERNEL_SHELL_INTERNAL_H */
