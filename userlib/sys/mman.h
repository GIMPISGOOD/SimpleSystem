/* sys/mman.h — 匿名内存映射（阶段 27）
 *
 * 当前只有匿名私有映射（匿名 >=128 KiB 的 malloc 会走这里）；没有文件映射、
 * 共享映射和 fork。常量值与 kernel/include/syscall.h 的 SYS_MAP_* / SYS_PROT_*
 * 一致（也跟 Linux 一致）。
 */
#ifndef USERLIB_SYS_MMAN_H
#define USERLIB_SYS_MMAN_H

#include "../userlib.h"

#define PROT_NONE   0
#define PROT_READ   1
#define PROT_WRITE  2
#define PROT_EXEC   4

#define MAP_SHARED    1
#define MAP_PRIVATE   2
#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20

#define MAP_FAILED   ((void *)-1)

void *mmap(void *address, size_t length, int prot, int flags);
int   munmap(void *address, size_t length);
int   mprotect(void *address, size_t length, int prot);

#endif /* USERLIB_SYS_MMAN_H */
