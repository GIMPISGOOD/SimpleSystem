/* proc_file.c — 每进程的文件表、文件对象操作与堆（SYS_OPEN/READ/CLOSE、SYS_BRK）
 *
 * 阶段 28a 起 fd 槽位不再内嵌路径与偏移，而是指向引用计数的 file_obj_t
 * （低池页框承载，见 proc/file.c）；dup/dup2 共享同一个对象，所以 offset
 * 是共享的。普通文件与目录共用这套对象，目录额外支持 getdents。
 */
#include "frame.h"
#include "file.h"
#include "paging.h"
#include "proc_internal.h"
#include "string.h"
#include "syscall.h"
#include "types.h"

/* ------------------------------------------------------------ 文件表 */

static proc_file_t *fd_slot(int fd)
{
    if (proc_current == NULL || fd < 0 || fd >= PROC_MAX_FDS) {
        return NULL;
    }
    return &proc_current->fds[fd];
}

int proc_fd_open_flags(const char *path, uint32_t flags)
{
    process_t *p = proc_current;
    fs_entry_t entry;
    int slot = -1;
    int result;
    int access, readable, writable, create, trunc, append, directory;
    int kind = FILE_KIND_FILE;

    if (!proc_is_user()) {
        return FS_ERR_IO;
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
    directory = (flags & SYS_O_DIRECTORY) != 0;

    if (strcmp(path, "/") == 0) {
        /* 根目录不是 FAT 目录项，fs_stat 查不到；按目录处理 */
        entry.size = 0;
        entry.attr = FS_ATTR_DIR;
        result = FS_OK;
    } else {
        result = fs_stat(path, &entry);
    }
    if (result != FS_OK) {
        if (result != FS_ERR_NOT_FOUND) {
            return result;
        }
        if (directory || !create) {
            return FS_ERR_NOT_FOUND;
        }
        result = fs_create(path);
        if (result != FS_OK) {
            return result;
        }
        entry.size = 0;
        entry.attr = 0;
    } else if ((entry.attr & FS_ATTR_DIR) != 0) {
        if (!directory) {
            return FS_ERR_IS_DIR;
        }
        if (writable) {
            return FS_ERR_ACCESS;          /* 目录只允许只读打开 */
        }
        kind = FILE_KIND_DIR;
        entry.size = 0;
    } else {
        if (directory) {
            return FS_ERR_NOT_DIR;
        }
        if (writable && (entry.attr & FS_ATTR_READONLY) != 0) {
            return FS_ERR_ACCESS;
        }
        if (trunc && writable) {
            result = fs_create(path);
            if (result != FS_OK) {
                return result;
            }
            entry.size = 0;
        }
    }

    for (int i = 0; i < PROC_MAX_FDS; i++) {
        if (p->fds[i].obj == NULL) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        return PROC_ERR_NO_FD;
    }

    file_obj_t *obj = file_create();
    if (obj == NULL) {
        return PROC_ERR_MEM;
    }
    obj->kind = kind;
    obj->readable = readable ? 1 : 0;
    obj->writable = (kind == FILE_KIND_DIR) ? 0 : (writable ? 1 : 0);
    obj->append = append ? 1 : 0;
    obj->offset = (append && kind == FILE_KIND_FILE) ? entry.size : 0;
    obj->size = entry.size;
    obj->flags = flags;
    obj->dir_index = 0;
    copy_text(obj->path, path, FS_PATH_MAX);

    p->fds[slot].obj = obj;
    p->fds[slot].flags = 0;
    return slot;
}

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
    proc_file_t *slot = fd_slot(fd);

    if (slot == NULL) {
        return FS_ERR_IO;
    }
    if (slot->obj == NULL) {
        return PROC_ERR_NO_FD;
    }
    file_obj_t *file = slot->obj;
    if (file->kind != FILE_KIND_FILE) {
        return FS_ERR_ACCESS;
    }
    if (!file->writable) {
        return FS_ERR_ACCESS;
    }
    if (length == 0) {
        return 0;
    }
    if (file->append) {
        file->offset = file->size;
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
    proc_file_t *slot = fd_slot(fd);

    if (slot == NULL) {
        return FS_ERR_IO;
    }
    if (slot->obj == NULL) {
        return PROC_ERR_NO_FD;
    }
    file_obj_t *file = slot->obj;
    if (file->kind != FILE_KIND_FILE) {
        return FS_ERR_ACCESS;
    }
    if (!file->readable) {
        return FS_ERR_ACCESS;
    }
    if (file->offset >= file->size) {
        return 0;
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

int proc_fd_seek(int fd, int32_t offset, int whence)
{
    proc_file_t *slot = fd_slot(fd);
    uint32_t base;
    uint32_t target;

    if (slot == NULL || slot->obj == NULL) {
        return SYS_ERR_NO_FD;
    }
    file_obj_t *file = slot->obj;
    if (file->kind != FILE_KIND_FILE) {
        return SYS_ERR_INVALID;
    }

    switch (whence) {
    case 0:
        base = 0;
        break;
    case 1:
        base = file->offset;
        break;
    case 2:
        base = file->size;
        break;
    default:
        return SYS_ERR_INVALID;
    }

    if (offset < 0) {
        uint32_t magnitude = (uint32_t)(-(offset + 1)) + 1u;

        if (magnitude > base) {
            return SYS_ERR_INVALID;
        }
        target = base - magnitude;
    } else {
        uint32_t delta = (uint32_t)offset;

        if (delta > 0xFFFFFFFFu - base) {
            return SYS_ERR_INVALID;
        }
        target = base + delta;
    }
    if (target > 0x7FFFFFFFu) {
        return SYS_ERR_INVALID;
    }

    file->offset = target;
    return (int)target;
}

int proc_fd_close(int fd)
{
    proc_file_t *slot = fd_slot(fd);

    if (slot == NULL) {
        return FS_ERR_IO;
    }
    if (slot->obj == NULL) {
        return PROC_ERR_NO_FD;
    }
    file_put(slot->obj);
    slot->obj = NULL;
    slot->flags = 0;
    return 0;
}

void proc_fd_close_all(process_t *p)
{
    if (p == NULL) {
        return;
    }
    for (int i = 0; i < PROC_MAX_FDS; i++) {
        if (p->fds[i].obj != NULL) {
            file_put(p->fds[i].obj);
            p->fds[i].obj = NULL;
        }
        p->fds[i].flags = 0;
    }
}

int proc_fd_dup(int fd)
{
    process_t *p = proc_current;
    proc_file_t *slot = fd_slot(fd);

    if (p == NULL || slot == NULL || slot->obj == NULL) {
        return PROC_ERR_NO_FD;
    }
    for (int i = 0; i < PROC_MAX_FDS; i++) {
        if (p->fds[i].obj == NULL) {
            file_get(slot->obj);
            p->fds[i].obj = slot->obj;
            p->fds[i].flags = 0;           /* dup 清掉 FD_CLOEXEC */
            return i;
        }
    }
    return PROC_ERR_NO_FD;
}

int proc_fd_dup2(int oldfd, int newfd)
{
    process_t *p = proc_current;
    proc_file_t *oldslot = fd_slot(oldfd);

    if (p == NULL || oldslot == NULL || oldslot->obj == NULL) {
        return PROC_ERR_NO_FD;
    }
    if (newfd < 0 || newfd >= PROC_MAX_FDS) {
        return PROC_ERR_NO_FD;
    }
    if (oldfd == newfd) {
        return newfd;
    }
    if (p->fds[newfd].obj != NULL) {
        file_put(p->fds[newfd].obj);
    }
    file_get(oldslot->obj);
    p->fds[newfd].obj = oldslot->obj;
    p->fds[newfd].flags = 0;
    return newfd;
}

int proc_fd_fcntl(int fd, int command, uint32_t argument)
{
    proc_file_t *slot = fd_slot(fd);

    if (slot == NULL || slot->obj == NULL) {
        return PROC_ERR_NO_FD;
    }
    switch (command) {
    case SYS_F_GETFD:
        return (int)(slot->flags & SYS_FD_CLOEXEC);
    case SYS_F_SETFD:
        slot->flags = argument & SYS_FD_CLOEXEC;
        return 0;
    case SYS_F_GETFL:
        return (int)(slot->obj->flags & (SYS_O_ACCESS | SYS_O_APPEND));
    case SYS_F_SETFL:
        slot->obj->flags = (slot->obj->flags & ~SYS_O_APPEND) |
                           (argument & SYS_O_APPEND);
        slot->obj->append = (argument & SYS_O_APPEND) ? 1 : 0;
        return 0;
    default:
        return SYS_ERR_INVALID;
    }
}

/* 目录 fd 读条目：一次把最多 max_entries 个 sys_dirent_t 写进 entries。
 * 结构由调用者在适配层检查（这里面只做文件系统遍历）。 */
int proc_fd_getdents(int fd, void *entries, int max_entries)
{
    proc_file_t *slot = fd_slot(fd);
    sys_dirent_t *out = (sys_dirent_t *)entries;

    if (slot == NULL || slot->obj == NULL) {
        return PROC_ERR_NO_FD;
    }
    file_obj_t *file = slot->obj;
    if (file->kind != FILE_KIND_DIR) {
        return FS_ERR_NOT_DIR;
    }
    if (max_entries <= 0) {
        return 0;
    }
    int count = 0;
    while (count < max_entries) {
        fs_entry_t entry;
        int result = fs_list(file->path, &entry, 1, (int)file->dir_index);

        if (result < 0) {
            return result;
        }
        if (result == 0) {
            break;
        }
        copy_text(out[count].name, entry.name, sizeof(out[count].name));
        out[count].size = entry.size;
        out[count].attr = entry.attr;
        file->dir_index++;
        count++;
    }
    return count;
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
        p->brk = PROC_HEAP_BASE;
    }
    if (address == 0) {
        return (int)p->brk;
    }

    uint32_t old_end = page_up(p->brk);
    uint32_t new_end = page_up(address);

    if (address > p->brk) {
        if (new_end > PROC_HEAP_LIMIT ||
            vma_overlaps(p->vmas, old_end, new_end)) {
            return -1;
        }
        uint32_t page = old_end;
        for (; page < new_end; page += PAGE_BYTES) {
            if (paging_reserve_user(page, PAGE_PROT_READ | PAGE_PROT_WRITE) != 0) {
                paging_unmap_user_range(old_end, page);
                return -1;
            }
        }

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
