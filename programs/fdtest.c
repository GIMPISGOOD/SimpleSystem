/* fdtest.c — 阶段 28a 用户侧验收：文件对象、fd 复制、目录、cwd、stat */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <syscall.h>

static int failures;

static void fail(const char *what)
{
    printf("fdtest: FAIL %s (errno=%d)\n", what, errno);
    failures++;
}

int main(void)
{
    char buffer[64];
    struct stat st;
    int fd, fd2;
    const char *path = "/FDTEST.TXT";

    /* 1. 打开/写/读/偏移/共享偏移（dup） */
    fd = sys_open(path, SYS_O_RDWR | SYS_O_CREAT | SYS_O_TRUNC);
    if (fd < 0) {
        fail("open create");
        return 1;
    }
    if (sys_pwrite(fd, "hello world", 11) != 11) {
        fail("write");
    }
    errno = 0;
    if (fstat(fd, &st) != 0 || st.st_size != 11 || !S_ISREG(st.st_mode)) {
        fail("fstat regular");
    }
    errno = 0;
    if (sys_seek(fd, 0, 0) != 0) {
        fail("seek 0");
    }
    fd2 = sys_dup(fd);
    if (fd2 < 0 || fd2 == fd) {
        fail("dup");
    } else {
        if (sys_read(fd, buffer, 5) != 5 || memcmp(buffer, "hello", 5) != 0) {
            fail("read through dup");
        }
        if (sys_read(fd2, buffer, 6) != 6 || memcmp(buffer, " world", 6) != 0) {
            fail("dup shared offset");
        }
        if (sys_close(fd) != 0) {
            fail("close original");
        }
        if (sys_read(fd2, buffer, 4) != 0) {
            fail("dup keeps object at EOF");
        }
        if (sys_close(fd2) != 0) {
            fail("close dup");
        }
    }
    printf("fdtest: dup ok\n");

    /* 2. stat 路径、dup2、fcntl 标志、追加 */
    errno = 0;
    if (stat(path, &st) != 0 || st.st_size != 11) {
        fail("stat path");
    }
    fd = sys_open(path, SYS_O_RDWR);
    if (fd < 0) {
        fail("open existing");
    } else {
        if (sys_dup2(fd, 8) != 8) {
            fail("dup2 target");
        }
        if (sys_fstat(8, &st) != 0 || st.st_size != 11) {
            fail("fstat after dup2");
        }
        if (sys_fcntl(8, SYS_F_GETFD, 0) != 0 ||
            sys_fcntl(8, SYS_F_SETFD, SYS_FD_CLOEXEC) < 0 ||
            sys_fcntl(8, SYS_F_GETFD, 0) != SYS_FD_CLOEXEC) {
            fail("fcntl FD_CLOEXEC");
        }
        int flags = sys_fcntl(8, SYS_F_GETFL, 0);
        if (flags < 0 || (flags & SYS_O_ACCESS) != SYS_O_RDWR) {
            fail("fcntl GETFL");
        }
        if (sys_close(8) != 0 || sys_close(fd) != 0) {
            fail("close dup2");
        }
    }
    fd = sys_open(path, SYS_O_WRONLY | SYS_O_APPEND);
    if (fd < 0) {
        fail("open append");
    } else {
        if (sys_pwrite(fd, "!", 1) != 1) {
            fail("append write");
        }
        if (sys_fcntl(fd, SYS_F_SETFL, 0) < 0) {
            fail("fcntl clear append");
        }
        if (sys_seek(fd, 0, 0) != 0 || sys_pwrite(fd, "H", 1) != 1) {
            fail("overwrite after clear append");
        }
        if (sys_close(fd) != 0) {
            fail("close append");
        }
        errno = 0;
        if (stat(path, &st) != 0 || st.st_size != 12) {
            fail("stat size after append");
        }
    }
    printf("fdtest: stat_fcntl ok\n");

    /* 3. 目录打开与遍历 */
    errno = 0;
    if (sys_open("/", SYS_O_RDONLY) >= 0 || errno != EISDIR) {
        fail("open dir without O_DIRECTORY");
    }
    fd = sys_open("/", SYS_O_RDONLY | SYS_O_DIRECTORY);
    if (fd < 0) {
        fail("open dir");
    } else {
        int saw_docs = 0, saw_bin = 0;
        sys_dirent_t entries[4];
        for (;;) {
            int n = sys_getdents(fd, entries, 4);
            if (n < 0) {
                fail("getdents");
                break;
            }
            if (n == 0) {
                break;
            }
            for (int i = 0; i < n; i++) {
                if (strcmp(entries[i].name, "DOCS") == 0) {
                    saw_docs = 1;
                }
                if (strcmp(entries[i].name, "BIN") == 0) {
                    saw_bin = 1;
                }
            }
        }
        if (!saw_docs || !saw_bin || sys_close(fd) != 0) {
            fail("root entries");
        }
    }
    printf("fdtest: dir ok\n");

    /* 4. cwd：getcwd/chdir、相对路径、..、错误 */
    if (sys_getcwd(buffer, sizeof(buffer)) != 1 || strcmp(buffer, "/") != 0) {
        fail("initial cwd");
    }
    errno = 0;
    if (sys_chdir("/DOCS") != 0) {
        fail("chdir /DOCS");
    }
    if (sys_getcwd(buffer, sizeof(buffer)) != 5 || strcmp(buffer, "/DOCS") != 0) {
        fail("getcwd /DOCS");
    }
    errno = 0;
    if (stat("README.TXT", &st) != 0 || !S_ISREG(st.st_mode)) {
        fail("stat relative path");
    }
    fd = sys_open("README.TXT", SYS_O_RDONLY);
    if (fd < 0 || sys_read(fd, buffer, sizeof(buffer)) <= 0 || sys_close(fd) != 0) {
        fail("open relative path");
    }
    char tiny[2];
    errno = 0;
    if (sys_getcwd(tiny, sizeof(tiny)) >= 0 || errno != EINVAL) {
        fail("getcwd too small");
    }
    if (sys_chdir("..") != 0 ||
        sys_getcwd(buffer, sizeof(buffer)) != 1 || strcmp(buffer, "/") != 0) {
        fail("chdir ..");
    }
    errno = 0;
    if (sys_chdir("/NO-SUCH-DIR") == 0 || errno != ENOENT) {
        fail("chdir missing");
    }
    errno = 0;
    if (sys_chdir(path) == 0 || errno != ENOTDIR) {
        fail("chdir file");
    }
    printf("fdtest: cwd ok\n");

    /* 5. 错误路径 */
    errno = 0;
    if (sys_dup(-1) >= 0 || errno != EBADF) {
        fail("dup bad fd");
    }
    fd = sys_open(path, SYS_O_RDONLY);
    if (fd < 0) {
        fail("reopen");
    } else {
        errno = 0;
        if (sys_dup2(fd, 999) >= 0 || errno != EBADF) {
            fail("dup2 bad target");
        }
        errno = 0;
        sys_dirent_t dummy;
        if (sys_getdents(fd, &dummy, 1) >= 0 || errno != ENOTDIR) {
            fail("getdents on file");
        }
        if (sys_close(fd) != 0) {
            fail("close reopen");
        }
    }
    if (sys_delete(path) != 0) {
        fail("delete test file");
    }
    printf("fdtest: errors ok\n");

    if (failures == 0) {
        printf("fdtest: ok\n");
    } else {
        printf("fdtest: %d failure(s)\n", failures);
    }
    return failures;
}
