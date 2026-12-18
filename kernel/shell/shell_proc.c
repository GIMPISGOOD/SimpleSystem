/* shell_proc.c — 进程相关命令：run / spawn / ps / kill / reap
 *
 * 从 shell.c 拆出来的：这些命令只碰 proc.h / loader.h / program.h。
 * 阻塞式等待只发生在 run 内部（它知道自己等哪个 pid），reap 是非阻塞的。
 */
#include "frame.h"
#include "loader.h"
#include "pipe.h"
#include "proc.h"
#include "program.h"
#include "shell_internal.h"

static void report_spawn_error(const char *command, const char *name,
                               int result, int load_error)
{
    if (result == PROC_ERR_LOAD) {
        if (load_error == PROG_ERR_FORMAT) {
            kprintf("%s: %s: not a PE image\n", command, name);
        } else {
            kprintf("%s: %s: %s\n", command, name, fs_error_text(load_error));
        }
    } else if (result == PROC_ERR_MEM) {
        kprintf("%s: %s: out of physical frames (%u of %u in use)\n",
                command, name, frame_used(), frame_total());
    } else {
        kprintf("%s: %s: no free process slot (max %d)\n", command, name, PROC_MAX);
    }
}

/* 解析 argv[start] 后执行：无 '|' 是前台运行，有 '|' 是两段管道。
 * command 是报错前缀（"run"，或隐式执行时的程序名）。 */
int shell_run_program(const char *command, int argc, char **argv, int start)
{
    char path[FS_PATH_MAX];
    int status = FS_OK;
    int load_error = 0;

    /* 管道：a | b —— 左段接写端、右段接读端，等两个都结束 */
    int bar = -1;
    if (strcmp(argv[start], "|") == 0) {
        kprintf("%s: missing program before '|'\n", command);
        return 1;
    }
    for (int i = start + 1; i < argc; i++) {
        if (strcmp(argv[i], "|") == 0) {
            bar = i;
            break;
        }
    }
    if (bar > 0) {
        for (int i = bar + 1; i < argc; i++) {
            if (strcmp(argv[i], "|") == 0) {
                kprintf("%s: only one pipe is supported\n", command);
                return 1;
            }
        }
        if (bar >= argc - 1) {
            kprintf("%s: missing program after '|'\n", command);
            return 1;
        }
    }

    status = shell_resolve_program(argv[start], path, sizeof(path));
    if (status != FS_OK) {
        kprintf("%s: %s: %s\n", command, argv[start], fs_error_text(status));
        return 1;
    }

    if (bar > 0) {
        char right[FS_PATH_MAX];
        int pipe_id;

        status = shell_resolve_program(argv[bar + 1], right, sizeof(right));
        if (status != FS_OK) {
            kprintf("%s: %s: %s\n", command, argv[bar + 1], fs_error_text(status));
            return 1;
        }
        pipe_id = pipe_create();
        if (pipe_id < 0) {
            kprintf("%s: no free pipe (max 4)\n", command);
            return 1;
        }

        int left_pid = proc_spawn_piped(path, bar - start, &argv[start],
                                        PROC_FOREGROUND_TICKS, shell_current_dir,
                                        -1, pipe_id, &load_error);
        if (left_pid < 0) {
            report_spawn_error(command, argv[start], left_pid, load_error);
            pipe_release_reader(pipe_id);       /* 写端已被 spawn 还回来 */
            return 1;
        }
        int right_pid = proc_spawn_piped(right, argc - bar - 1, &argv[bar + 1],
                                         PROC_FOREGROUND_TICKS, shell_current_dir,
                                         pipe_id, -1, &load_error);
        if (right_pid < 0) {
            report_spawn_error(command, argv[bar + 1], right_pid, load_error);
            proc_kill(left_pid);
            proc_wait_pid(left_pid, &status);
            return 1;
        }

        int left_status = 0;
        int right_status = 0;
        proc_wait_pid(left_pid, &left_status);
        proc_wait_pid(right_pid, &right_status);
        kprintf("pipeline: status %d | %d\n", left_status, right_status);
        return 0;
    }

    /* 前台：spawn 之后 pid 0 阻塞在这个调用里，CPU 交给子进程 */
    /* argv[start] 就是程序名，后面原样传给程序（run hello.exe a b） */
    int result = proc_run_file(path, argc - start, &argv[start], shell_current_dir,
                               &status, &load_error);
    if (result != 0) {
        report_spawn_error(command, argv[start], result, load_error);
        return 1;
    }
    kprintf("program exited with status %d", status);
    if (status == PROGRAM_STATUS_TIMEOUT) {
        kprintf(" (cpu budget exhausted)");
    } else if (status == PROGRAM_STATUS_KILLED) {
        kprintf(" (killed)");
    }
    kprintf("\n");
    return 0;
}

int cmd_run(int argc, char **argv)
{
    if (argc < 2) {
        kprintf("usage: run <file.exe>\n");
        return 1;
    }
    return shell_run_program("run", argc, argv, 1);
}

int cmd_spawn(int argc, char **argv)
{
    char path[FS_PATH_MAX];
    int load_error = 0;
    int status;

    if (argc < 2) {
        kprintf("usage: spawn <file.exe>\n");
        return 1;
    }
    status = shell_resolve_program(argv[1], path, sizeof(path));
    if (status != FS_OK) {
        kprintf("spawn: %s: %s\n", argv[1], fs_error_text(status));
        return 1;
    }

    /* 后台：预算 0 = 不限。它和 shell 一起被轮转，靠 kill 收掉。 */
    int pid = proc_spawn(path, argc - 1, &argv[1], 0, shell_current_dir, &load_error);
    if (pid < 0) {
        report_spawn_error("spawn", argv[1], pid, load_error);
        return 1;
    }
    kprintf("spawned pid %d in the background\n", pid);
    return 0;
}

int cmd_ps(int argc, char **argv)
{
    UNUSED(argc);
    UNUSED(argv);
    proc_list();
    return 0;
}

/* "12" -> 12；不是纯数字就返回 -1（没有 libc 的 strtol） */
static int parse_pid(const char *text)
{
    int value = 0;

    if (text[0] == '\0') {
        return -1;
    }
    for (int i = 0; text[i] != '\0'; i++) {
        if (text[i] < '0' || text[i] > '9') {
            return -1;
        }
        value = value * 10 + (text[i] - '0');
        if (value >= 1000) {
            return -1;
        }
    }
    return value;
}

int cmd_kill(int argc, char **argv)
{
    if (argc < 2) {
        kprintf("usage: kill <pid>\n");
        return 1;
    }

    int pid = parse_pid(argv[1]);
    if (pid < 0) {
        kprintf("kill: %s: not a pid\n", argv[1]);
        return 1;
    }
    if (proc_kill(pid) != 0) {
        kprintf("kill: pid %d: no such process\n", pid);
        return 1;
    }
    kprintf("killed pid %d\n", pid);
    return 0;
}

int cmd_reap(int argc, char **argv)
{
    UNUSED(argc);
    UNUSED(argv);

    int reaped = proc_reap_all();
    if (reaped == 0) {
        kprintf("reap: nothing to reap\n");
    } else {
        kprintf("reaped %d process%s\n", reaped, (reaped == 1) ? "" : "es");
    }
    return 0;
}

