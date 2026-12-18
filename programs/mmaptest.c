/* mmaptest.c — 阶段 27 用户侧验收：匿名 mmap、mprotect、munmap、大块 malloc
 *
 * 192 KiB / 6 MiB 的 malloc 走内核 mmap（阈值 128 KiB）；48 MiB 的匿名映射
 * 证明单进程可以超出旧的 3.4 MiB 堆上限；MAP_FIXED 和错误参数验证边界条件。
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <syscall.h>

static int failures;

static void note_fail(const char *what)
{
    printf("mmaptest: FAIL %s\n", what);
    failures++;
}

int main(void)
{
    unsigned char *p;

    /* 1. 小块 malloc 仍走 brk 堆；realloc 跨过阈值时切到 mmap 块 */
    p = (unsigned char *)malloc(200);
    if (p == NULL) {
        note_fail("small malloc");
    } else {
        memset(p, 0x5A, 200);
        p = (unsigned char *)realloc(p, 300u * 1024u);
        if (p == NULL) {
            note_fail("realloc across threshold");
        } else {
            for (int i = 0; i < 200; i++) {
                if (p[i] != 0x5A) {
                    note_fail("realloc content");
                    break;
                }
            }
            free(p);
        }
    }

    /* 2. 6 MiB malloc（> 旧堆上限 3.4 MiB）逐页写读 */
    const size_t big = 6u * 1024u * 1024u;
    p = (unsigned char *)malloc(big);
    if (p == NULL) {
        note_fail("malloc 6 MiB");
    } else {
        for (size_t i = 0; i < big; i += 4096u) {
            p[i] = (unsigned char)(i >> 12);
        }
        p[big - 1] = 0xA5;
        for (size_t i = 0; i < big; i += 4096u) {
            if (p[i] != (unsigned char)(i >> 12)) {
                note_fail("malloc 6 MiB pattern");
                break;
            }
        }
        if (p[big - 1] != 0xA5) {
            note_fail("malloc 6 MiB last byte");
        }
        free(p);
    }
    printf("mmaptest: malloc ok\n");

    /* 3. 48 MiB 匿名映射：只需要保留虚拟区间，触碰的页才拿页框 */
    const size_t huge = 48u * 1024u * 1024u;
    unsigned char *m = (unsigned char *)mmap(NULL, huge,
                                             PROT_READ | PROT_WRITE,
                                             MAP_PRIVATE | MAP_ANONYMOUS);
    if (m == MAP_FAILED) {
        note_fail("mmap 48 MiB");
    } else {
        for (size_t i = 0; i < huge; i += 65536u) {
            m[i] = (unsigned char)(i >> 16);
        }
        m[huge - 1] = 0x33;
        for (size_t i = 0; i < huge; i += 65536u) {
            if (m[i] != (unsigned char)(i >> 16)) {
                note_fail("mmap 48 MiB pattern");
                break;
            }
        }
        if (m[huge - 1] != 0x33) {
            note_fail("mmap 48 MiB last byte");
        }
        if (munmap(m, huge) != 0) {
            note_fail("munmap 48 MiB");
        }
    }
    printf("mmaptest: big map ok\n");

    /* 4. mprotect：只读页仍可读，恢复写权限后还能写；再解除映射 */
    m = (unsigned char *)mmap(NULL, 64u * 1024u, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS);
    if (m == MAP_FAILED) {
        note_fail("mmap 64 KiB");
    } else {
        m[0] = 0x12;
        m[65535] = 0x34;
        if (mprotect(m, 64u * 1024u, PROT_READ) != 0) {
            note_fail("mprotect read-only");
        } else if (m[0] != 0x12 || m[65535] != 0x34) {
            note_fail("read-only page content");
        }
        if (mprotect(m, 64u * 1024u, PROT_READ | PROT_WRITE) != 0) {
            note_fail("mprotect restore write");
        } else {
            m[4096] = 0x56;
        }
        if (munmap(m, 64u * 1024u) != 0) {
            note_fail("munmap 64 KiB");
        }
    }
    printf("mmaptest: mprotect ok\n");

    /* 5. MAP_FIXED 指定地址 */
    void *fixed = (void *)0x60000000u;
    m = (unsigned char *)mmap(fixed, 8192u, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED);
    if (m != (unsigned char *)fixed) {
        note_fail("mmap MAP_FIXED");
    } else {
        m[0] = 0x78;
        m[8191] = 0x9A;
        if (m[0] != 0x78 || m[8191] != 0x9A) {
            note_fail("MAP_FIXED pattern");
        }
        if (munmap(m, 8192u) != 0) {
            note_fail("munmap MAP_FIXED");
        }
    }

    /* 6. 错误参数用 MAP_FAILED + EINVAL 报告 */
    errno = 0;
    void *bad = mmap(NULL, 0, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS);
    if (bad != MAP_FAILED || errno != EINVAL) {
        printf("mmaptest: ret=%08x errno=%d\n", (unsigned)(uintptr_t)bad, errno);
        note_fail("mmap zero length");
    }
    errno = 0;
    bad = mmap(NULL, 4096u, PROT_READ, MAP_SHARED | MAP_ANONYMOUS);
    if (bad != MAP_FAILED || errno != EINVAL) {
        printf("mmaptest: ret=%08x errno=%d\n", (unsigned)(uintptr_t)bad, errno);
        note_fail("mmap shared rejected");
    }

    /* 7. 超出虚拟空间的 malloc 干净返回 ENOMEM（不碰堆、不占页框） */
    errno = 0;
    if (malloc((size_t)0x7FC00000u) != NULL || errno != ENOMEM) {
        note_fail("malloc out of VA returns ENOMEM");
    }
    errno = 0;
    if (malloc((size_t)-1) != NULL || errno != ENOMEM) {
        note_fail("malloc overflow returns ENOMEM");
    }
    printf("mmaptest: error paths ok\n");

    if (failures == 0) {
        printf("mmaptest: ok\n");
    } else {
        printf("mmaptest: %d failure(s)\n", failures);
    }
    return failures;
}
