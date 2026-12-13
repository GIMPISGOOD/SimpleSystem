/* proc_file.c — 每进程的文件表与堆（SYS_OPEN/READ/CLOSE、SYS_BRK）
 *
 * 从 proc.c 拆出来的：这些函数只碰当前进程的 fds[] 与 brk 字段，
 * 和调度、生命周期没有关系。PCB 结构在 proc_internal.h 里。
 */
#include "frame.h"
#include "paging.h"
#include "proc_internal.h"
#include "string.h"
#include "types.h"

/* ------------------------------------------------------------ 文件表 */

/* 所有 fd 操作都作用在 proc_current 上：系统调用进来时 proc_current 就是发起者。 */

int proc_fd_open_mode(const char *path, int writable)
{
    process_t *p = proc_current;
    fs_entry_t entry;
    int slot = -1;

    if (!proc_is_user()) {
        return FS_ERR_IO;                  /* 内核线程没有用户内存，也不该开文件 */
    }
    if (strlen(path) >= FS_PATH_MAX) {
        return FS_ERR_BAD_NAME;
    }

    int result;
    if (writable) {
        /* 写模式 = 新建或清空。这样"写程序"永远从空文件开始写，
         * 不会读到上一次留下的尾巴（追加写会让旧内容混进新内容）。 */
        result = fs_create(path);
        if (result != FS_OK) {
            return result;
        }
        entry.size = 0;
        entry.attr = 0;
    } else {
        result = fs_stat(path, &entry);
        if (result != FS_OK) {
            return result;
        }
        if ((entry.attr & FS_ATTR_DIR) != 0) {
            return FS_ERR_IS_DIR;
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

    p->fds[slot].used = 1;
    p->fds[slot].writable = writable ? 1 : 0;
    p->fds[slot].offset = 0;
    p->fds[slot].size = entry.size;
    copy_text(p->fds[slot].path, path, FS_PATH_MAX);

    return slot;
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
    if (file->offset >= file->size) {
        return 0;                          /* 到文件末尾了 */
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
    if (address < p->brk || address > PROC_HEAP_LIMIT) {
        return -1;                             /* 不支持缩回，也不许越过上限 */
    }

    /* 把新覆盖的页逐页分配并映射。已经映射过的页不会再在这里出现，
     * 因为 p->brk 只会往前推。 */
    uint32_t page = (p->brk + PAGE_BYTES - 1u) & PAGE_FRAME_MASK;
    uint32_t last = (address - 1u) & PAGE_FRAME_MASK;

    for (; page <= last; page += PAGE_BYTES) {
        uint32_t frame = frame_alloc();
        if (frame == 0) {
            return -1;                         /* 页框池空了，已映射的保留 */
        }
        /* 页框可能在 4 MiB 以上：经高内存窗口清零，不能当指针用 */
        memset(paging_window_map(0, frame), 0, PAGE_BYTES);
        if (paging_map_user(page, frame) != 0) {
            paging_window_unmap(0);
            frame_free(frame);
            return -1;
        }
        paging_window_unmap(0);
    }

    p->brk = address;
    return (int)p->brk;
}

