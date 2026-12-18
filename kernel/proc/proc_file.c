/* proc_file.c — 每进程的文件表与堆（SYS_OPEN/READ/CLOSE、SYS_BRK）
 *
 * 从 proc.c 拆出来的：这些函数只碰当前进程的 fds[] 与 brk 字段，
 * 和调度、生命周期没有关系。PCB 结构在 proc_internal.h 里。
 */
#include "frame.h"
#include "paging.h"
#include "proc_internal.h"
#include "string.h"
#include "syscall.h"
#include "types.h"

/* ------------------------------------------------------------ 文件表 */

/* 所有 fd 操作都作用在 proc_current 上：系统调用进来时 proc_current 就是发起者。 */

/* 把用户侧 SYS_OPEN 的 flags 翻成打开方式并登记一个 fd。
 *
 * flags 语义见 kernel/include/syscall.h：
 *   access = flags & SYS_O_ACCESS（0 = 只读，1 = 只写，2/3 = 读写）
 *   readable = access != SYS_O_WRONLY；writable = access != SYS_O_RDONLY
 *   CREAT / TRUNC / APPEND 是动作位。
 *
 * 旧 ABI 兼容：flags 恰为裸 SYS_O_WRONLY(1) 时按 WRONLY|CREAT|TRUNC 处理——
 * 也就是老 sys_open(path, 1) 的"新建/清空后写"。只认这一个值：带动作位的组合
 * （例如 WRONLY|CREAT）按新语义走，不自动截断。
 *
 * 返回：成功是 fd（0..PROC_MAX_FDS-1）；失败是负的 FS_ERR_*（-101..-111），
 * fd 表满返回 PROC_ERR_NO_FD(-304)。 */
int proc_fd_open_flags(const char *path, uint32_t flags)
{
    process_t *p = proc_current;
    fs_entry_t entry;
    int slot = -1;
    int result;
    int access, readable, writable, create, trunc, append;

    if (!proc_is_user()) {
        return FS_ERR_IO;                  /* 内核线程没有用户内存，也不该开文件 */
    }
    if (path == NULL || path[0] == '\0' || strlen(path) >= FS_PATH_MAX) {
        return FS_ERR_BAD_NAME;
    }

    if (flags == SYS_O_WRONLY) {
        flags = SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC;
    }
    access = (int)(flags & SYS_O_ACCESS);
    readable = (access != (int)SYS_O_WRONLY);
    writable = (access != (int)SYS_O_RDONLY);
    create = (flags & SYS_O_CREAT) != 0;
    trunc = (flags & SYS_O_TRUNC) != 0;
    append = (flags & SYS_O_APPEND) != 0;

    result = fs_stat(path, &entry);
    if (result != FS_OK) {
        if (result != FS_ERR_NOT_FOUND) {
            return result;                 /* 未挂载、路径非法等原样上抛 */
        }
        if (!create) {
            return FS_ERR_NOT_FOUND;
        }
        /* 不存在但带 CREAT：新建空文件（fs_create 对不存在的路径就是新建） */
        result = fs_create(path);
        if (result != FS_OK) {
            return result;
        }
        entry.size = 0;
        entry.attr = 0;
    } else {
        if ((entry.attr & FS_ATTR_DIR) != 0) {
            return FS_ERR_IS_DIR;
        }
        /* 只读文件不能以写方式打开（包括 r+：打开时就要求写权限）；只读方式
         * 不受影响。这一条先于 TRUNC 检查，错误码稳定是 ACCESS。 */
        if (writable && (entry.attr & FS_ATTR_READONLY) != 0) {
            return FS_ERR_ACCESS;
        }
        if (trunc && writable) {
            /* 只有可写时才截断；TRUNC 配 RDONLY 没有意义，忽略它。
             * fs_create 对已存在文件 = 释放簇链、大小归零。 */
            result = fs_create(path);
            if (result != FS_OK) {
                return result;
            }
            entry.size = 0;
        }
    }

    for (int i = 0; i < PROC_MAX_FDS; i++) {
        if (!p->fds[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        return PROC_ERR_NO_FD;
    }

    /* 新 fd 槽：所有字段都显式写一遍。close 会 memset 整个槽，但这里把
     * readable/writable/offset 都写清楚，避免别的路径漏清残留。 */
    p->fds[slot].used = 1;
    p->fds[slot].readable = readable ? 1 : 0;
    p->fds[slot].writable = writable ? 1 : 0;
    p->fds[slot].offset = append ? entry.size : 0;   /* "a"/"a+" 从文件末尾开始 */
    p->fds[slot].size = entry.size;
    copy_text(p->fds[slot].path, path, FS_PATH_MAX);

    return slot;
}

/* 旧接口薄封装：writable = 新建/清空后写；否则只读。
 * 等价于 proc_fd_open_flags(path, writable ? WRONLY|CREAT|TRUNC : RDONLY)。 */
int proc_fd_open_mode(const char *path, int writable)
{
    return proc_fd_open_flags(path, writable
                              ? (SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC)
                              : SYS_O_RDONLY);
}

int proc_fd_open(const char *path)
{
    return proc_fd_open_mode(path, 0);
}

int proc_fd_write(int fd, const void *buffer, uint32_t length)
{
    process_t *p = proc_current;

    if (proc_current == NULL || fd < 0 || fd >= PROC_MAX_FDS) {
        return FS_ERR_IO;
    }
    proc_file_t *file = &p->fds[fd];
    if (!file->used) {
        return PROC_ERR_NO_FD;
    }
    if (!file->writable) {
        return FS_ERR_ACCESS;              /* 只读打开的文件不能写 */
    }
    if (length == 0) {
        return 0;
    }

    int result = fs_write_at(file->path, file->offset, buffer, length);
    if (result != FS_OK) {
        return result;
    }
    file->offset += length;
    if (file->offset > file->size) {
        file->size = file->offset;
    }
    return (int)length;
}

int proc_fd_read(int fd, void *buffer, uint32_t length)
{
    process_t *p = proc_current;

    if (proc_current == NULL || fd < 0 || fd >= PROC_MAX_FDS) {
        return FS_ERR_IO;
    }
    proc_file_t *file = &p->fds[fd];
    if (!file->used) {
        return PROC_ERR_NO_FD;
    }
    if (!file->readable) {
        return FS_ERR_ACCESS;              /* 只写打开的文件不能读 */
    }
    if (file->offset >= file->size) {
        return 0;                          /* 到文件末尾了（含 seek 越过 size） */
    }

    uint32_t remaining = file->size - file->offset;
    if (length > remaining) {
        length = remaining;
    }

    int result = fs_read_at(file->path, file->offset, buffer, length);
    if (result < 0) {
        return result;
    }
    file->offset += (uint32_t)result;

    return result;
}

/* 移动 fd 的读写偏移。whence：0 = SEEK_SET（从文件头）、1 = SEEK_CUR（当前偏移）、
 * 2 = SEEK_END（文件末尾；用 fd 打开时记下的 size，本 fd 写入会让它跟着长）。
 *
 * 返回：成功 = 新位置（>= 0）。允许越过 size：之后读返回 0；写则交给
 * fs_write_at 判断（它只支持覆盖/追加，offset > size 会返回 FS_ERR_BAD_NAME）。
 * 失败 = 负的 SYS_ERR_*：
 *   - fd 无效（越界/未打开/没有当前进程）→ SYS_ERR_NO_FD(-203)；
 *   - 未知 whence、算出负数、或新位置超过有符号 int 能表示的范围（> INT32_MAX，
 *     返回值会变成负数被当成错误）→ SYS_ERR_INVALID(-201)。
 *
 * 不借 int64：结果必须落在 uint32_t 偏移里，手算溢出更明确，也免得在
 * freestanding 里担心 64 位辅助函数。 */
int proc_fd_seek(int fd, int32_t offset, int whence)
{
    process_t *p = proc_current;
    uint32_t base;
    uint32_t target;

    if (p == NULL || fd < 0 || fd >= PROC_MAX_FDS) {
        return SYS_ERR_NO_FD;
    }
    proc_file_t *file = &p->fds[fd];
    if (!file->used) {
        return SYS_ERR_NO_FD;
    }

    switch (whence) {
    case 0:                                  /* SEEK_SET */
        base = 0;
        break;
    case 1:                                  /* SEEK_CUR */
        base = file->offset;
        break;
    case 2:                                  /* SEEK_END */
        base = file->size;
        break;
    default:
        return SYS_ERR_INVALID;
    }

    if (offset < 0) {
        /* 先取绝对值再比较：base 是无符号的，不能直接 base + offset。
         * 写成 -(offset + 1) + 1 是为了 INT32_MIN 取反不溢出。 */
        uint32_t magnitude = (uint32_t)(-(offset + 1)) + 1u;

        if (magnitude > base) {
            return SYS_ERR_INVALID;          /* 结果落在文件头之前 */
        }
        target = base - magnitude;
    } else {
        uint32_t delta = (uint32_t)offset;

        if (delta > 0xFFFFFFFFu - base) {
            return SYS_ERR_INVALID;          /* 超过 32 位偏移上限 */
        }
        target = base + delta;
    }
    if (target > 0x7FFFFFFFu) {
        return SYS_ERR_INVALID;              /* 返回值是 int：新位置必须能非负表示 */
    }

    file->offset = target;
    return (int)target;
}

int proc_fd_close(int fd)
{
    process_t *p = proc_current;

    if (proc_current == NULL || fd < 0 || fd >= PROC_MAX_FDS) {
        return FS_ERR_IO;
    }
    if (!p->fds[fd].used) {
        return PROC_ERR_NO_FD;
    }
    memset(&p->fds[fd], 0, sizeof(p->fds[fd]));

    return 0;
}

/* ------------------------------------------------------------ 堆 */

static uint32_t page_up(uint32_t address)
{
    return (address + PAGE_BYTES - 1u) & PAGE_FRAME_MASK;
}

int proc_brk(uint32_t address)
{
    process_t *p = proc_current;

    if (!proc_is_user()) {
        return -1;
    }
    if (p->brk == 0) {
        p->brk = PROC_HEAP_BASE;               /* 第一次问：堆从这里开始 */
    }
    if (address == 0) {
        return (int)p->brk;                    /* 只查询 */
    }

    uint32_t old_end = page_up(p->brk);
    uint32_t new_end = page_up(address);

    if (address > p->brk) {
        if (new_end > PROC_HEAP_LIMIT ||
            vma_overlaps(p->vmas, old_end, new_end)) {
            return -1;                         /* 撞上已有映射或用户栈 guard */
        }
        uint32_t page = old_end;
        for (; page < new_end; page += PAGE_BYTES) {
            if (paging_reserve_user(page, PAGE_PROT_READ | PAGE_PROT_WRITE) != 0) {
                paging_unmap_user_range(old_end, page);
                return -1;
            }
        }

        /* 堆只有一个 VMA（从 PROC_HEAP_BASE 到 new_end）；第一次扩堆时创建。 */
        vma_t *heap = NULL;
        for (vma_t *v = p->vmas; v != NULL; v = v->next) {
            if (v->kind == VMA_KIND_HEAP) {
                heap = v;
                break;
            }
        }
        if (heap != NULL) {
            heap->end = new_end;
        } else if (vma_add(&p->vmas, PROC_HEAP_BASE, new_end,
                           PAGE_PROT_READ | PAGE_PROT_WRITE, VMA_KIND_HEAP) != 0) {
            paging_unmap_user_range(old_end, new_end);
            return -1;
        }
    } else if (address < p->brk) {
        if (new_end < old_end) {
            vma_remove_range(&p->vmas, new_end, old_end);
            paging_unmap_user_range(new_end, old_end);
        }
    }

    p->brk = address;
    return (int)p->brk;
}

