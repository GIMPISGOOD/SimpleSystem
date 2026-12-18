/* mmap.c — mmap/munmap/mprotect 用户包装（阶段 27）
 * 直接转给 SYS_MMAP/SYS_MUNMAP/SYS_MPROTECT；失败时 errno 已由 syscall.h 的
 * 内联包装转换好，这里只负责 MAP_FAILED/-1 的 POSIX 返回约定。
 */
#include "sys/mman.h"
#include "syscall.h"

void *mmap(void *address, size_t length, int prot, int flags)
{
    int result = sys_mmap(address, (uint32_t)length, (uint32_t)prot,
                          (uint32_t)flags);

    if (result < 0) {
        return MAP_FAILED;
    }
    return (void *)(uintptr_t)result;
}

int munmap(void *address, size_t length)
{
    return (sys_munmap(address, (uint32_t)length) < 0) ? -1 : 0;
}

int mprotect(void *address, size_t length, int prot)
{
    return (sys_mprotect(address, (uint32_t)length, (uint32_t)prot) < 0) ? -1 : 0;
}
