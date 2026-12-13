/* loader.c — PE32 加载器
 *
 * 一个 PE32 可执行文件由三部分组成，我们只看前两部分：
 *
 *   0x00  DOS 头        "MZ" + 0x3C 处的 e_lfanew，指向 PE 头
 *   pe+0  "PE\0\0"
 *   pe+4  COFF 头       machine / 节区数 / 可选头大小 / Characteristics
 *   pe+24 可选头        PE32 魔数 0x10B、入口 RVA、ImageBase、SizeOfImage…
 *   pe+24+optsz 节区表  每项 40 字节：名字、VirtualSize、VA、RawSize、RawPtr
 *
 * 加载规则只有一条：**镜像装在 ImageBase 上**，所以每个节区落在
 * ImageBase + VirtualAddress。我们强制 ImageBase == PROGRAM_BASE（否则程序里
 * 那些绝对地址全是错的），于是不需要重定位，.reloc 原样忽略。
 *
 * VirtualSize > SizeOfRawData 的尾巴（.bss）由内核补零；整个 SizeOfImage 先
 * 清一遍，节区之间的空隙也就顺带是零了。
 */
#include "loader.h"
#include "boot_info.h"
#include "fat16.h"
#include "paging.h"
#include "program.h"
#include "string.h"
#include "types.h"

/* ---- 用到的 PE 常量 ---- */
#define PE_LFANEW_OFFSET      0x3Cu
#define PE_MACHINE_I386       0x014Cu
#define PE_MAGIC_PE32         0x010Bu
#define PE_CHAR_EXECUTABLE    0x0002u

#define PE_MIN_HEADER_BYTES   64u
#define PE_HEADER_BYTES       1024u      /* 够放 ld 产出的头 + 16 个节区表项 */

typedef struct {
    uint32_t entry;            /* 绝对入口地址 */
    uint32_t image_size;       /* SizeOfImage：建地址空间用 */
    uint32_t file_size;
    uint32_t section_table;    /* 节区表在 header[] 里的偏移 */
    uint32_t section_count;
} program_info_t;

/* 头缓冲放 .bss：内核栈只有 44 KiB，而且这段数据在 load 期间要一直活着
 * （节区表在里面） */
static uint8_t header[PE_HEADER_BYTES];

static uint16_t read_u16(const uint8_t *at)
{
    return (uint16_t)((uint16_t)at[0] | ((uint16_t)at[1] << 8));
}

static uint32_t read_u32(const uint8_t *at)
{
    return (uint32_t)at[0] | ((uint32_t)at[1] << 8) |
           ((uint32_t)at[2] << 16) | ((uint32_t)at[3] << 24);
}

/* 读头 + 校验 + 填 program_info_t。header[] 与 *st 都留给调用者用。 */
static int read_info(const char *path, fs_entry_t *st, program_info_t *info)
{
    int result = fs_stat(path, st);

    if (result != FS_OK) {
        return result;
    }
    if ((st->attr & FS_ATTR_DIR) != 0) {
        return FS_ERR_IS_DIR;
    }
    if (st->size < PE_MIN_HEADER_BYTES) {
        return PROG_ERR_FORMAT;
    }

    int got = fs_read_at(path, 0, header, sizeof(header));
    if (got < (int)PE_MIN_HEADER_BYTES) {
        return (got < 0) ? got : PROG_ERR_FORMAT;
    }

    if (header[0] != 'M' || header[1] != 'Z') {
        return PROG_ERR_FORMAT;
    }

    uint32_t pe = read_u32(header + PE_LFANEW_OFFSET);
    if (pe + 24u > (uint32_t)got) {
        return PROG_ERR_FORMAT;
    }
    if (header[pe] != 'P' || header[pe + 1] != 'E' ||
        header[pe + 2] != 0 || header[pe + 3] != 0) {
        return PROG_ERR_FORMAT;
    }

    uint16_t machine    = read_u16(header + pe + 4);
    uint16_t nsec       = read_u16(header + pe + 6);
    uint16_t opt_size   = read_u16(header + pe + 20);
    uint16_t chars      = read_u16(header + pe + 22);

    if (machine != PE_MACHINE_I386 || nsec == 0 || nsec > 16) {
        return PROG_ERR_FORMAT;
    }
    if ((chars & PE_CHAR_EXECUTABLE) == 0 || opt_size < 96) {
        return PROG_ERR_FORMAT;
    }

    uint32_t opt = pe + 24u;
    if (opt + opt_size > (uint32_t)got) {
        return PROG_ERR_FORMAT;
    }
    if (read_u16(header + opt) != PE_MAGIC_PE32) {
        return PROG_ERR_FORMAT;
    }

    uint32_t entry_rva   = read_u32(header + opt + 16);
    uint32_t image_base  = read_u32(header + opt + 28);
    uint32_t size_image  = read_u32(header + opt + 56);

    /* 程序是按 ImageBase 链接的，装到别处所有绝对地址都会错。不实现重定位，
     * 所以这里直接要求它等于我们的窗口起点。 */
    if (image_base != PROGRAM_BASE) {
        return PROG_ERR_FORMAT;
    }
    if (size_image == 0 || size_image > PROGRAM_MAX_BYTES) {
        return PROG_ERR_FORMAT;
    }
    if (entry_rva >= size_image) {
        return PROG_ERR_FORMAT;
    }

    uint32_t table = opt + opt_size;
    if (table + (uint32_t)nsec * 40u > (uint32_t)got) {
        return PROG_ERR_FORMAT;
    }

    info->entry         = image_base + entry_rva;
    info->image_size    = size_image;
    info->file_size     = st->size;
    info->section_table = table;
    info->section_count = nsec;

    return 0;
}

int program_probe(const char *path, uint32_t *image_size)
{
    fs_entry_t entry;
    program_info_t info;

    int result = read_info(path, &entry, &info);
    if (result != 0) {
        return result;
    }
    *image_size = info.image_size;

    return 0;
}

int program_load(const char *path, uint32_t *entry)
{
    fs_entry_t entry_stat;
    program_info_t info;

    int result = read_info(path, &entry_stat, &info);
    if (result != 0) {
        return result;
    }

    /* 先清整个镜像：节区之间的空隙、以及每个节区 VirtualSize 之后的部分，
     * 都靠这一步是零。 */
    memset((void *)(uintptr_t)PROGRAM_BASE, 0, info.image_size);

    for (uint32_t index = 0; index < info.section_count; index++) {
        const uint8_t *section = header + info.section_table + index * 40u;
        uint32_t vsize = read_u32(section + 8);
        uint32_t va    = read_u32(section + 12);
        uint32_t rsize = read_u32(section + 16);
        uint32_t rptr  = read_u32(section + 20);
        uint32_t dest;
        uint32_t copy;

        if (vsize == 0) {
            continue;                       /* 只有 VA 没有内容的节区，跳过 */
        }
        if (va >= info.image_size || vsize > info.image_size - va) {
            return PROG_ERR_FORMAT;         /* 节区越出镜像 */
        }
        if (rsize > 0 && (rptr > info.file_size || rsize > info.file_size - rptr)) {
            return PROG_ERR_FORMAT;         /* 数据在文件之外 */
        }

        dest = PROGRAM_BASE + va;
        copy = (rsize < vsize) ? rsize : vsize;
        if (copy > 0) {
            int read = fs_read_at(path, rptr, (void *)(uintptr_t)dest, copy);
            if (read < 0) {
                return read;
            }
            if ((uint32_t)read != copy) {
                return FS_ERR_IO;           /* 文件在读的过程中变短了 */
            }
        }
    }

    if (entry != NULL) {
        *entry = info.entry;
    }
    return 0;
}

/* [base, base + length) 是否完整落在同一条 E820 可用内存里 */
static int range_is_usable(uint32_t base, uint32_t length)
{
    const boot_info_t  *info    = boot_info();
    const e820_entry_t *entries = boot_info_e820();
    uint64_t end = (uint64_t)base + length;

    for (uint32_t i = 0; i < info->e820_count; i++) {
        if (entries[i].type != 1) {
            continue;
        }
        if ((uint64_t)base >= entries[i].base &&
            end <= entries[i].base + entries[i].length) {
            return 1;
        }
    }
    return 0;
}

int program_init(void)
{
    if (boot_info()->magic != BOOT_INFO_MAGIC) {
        return -1;
    }

    /* 只核对物理内存：程序窗口是**每进程**的，pid 0 的地址空间里 0x400000
     * 本来就是空的（这是 paging 自检的第一条断言）。所以"窗口可用"这件事
     * 改成在 proc_spawn() 里验——那里刚建好地址空间，正好有道理问它。 */
    if (!range_is_usable(PROGRAM_BASE, PROGRAM_MAX_BYTES)) {
        return -1;
    }
    if (!range_is_usable(PROGRAM_STACK_BASE, PROGRAM_STACK_BYTES)) {
        return -1;
    }
    return 0;
}
