/* pe.c — PE32 头解析（纯函数，主机侧可测）
 *
 * 从 loader.c 拆出来的：loader.c 负责"读盘 + 按节区拷贝"，这里只负责
 * "这堆字节是不是一个我们能加载的 PE，以及它的入口/尺寸/节区在哪"。
 * 不碰磁盘、不碰全局状态，所以 tools/unit_test.c 能直接喂它构造的头部，
 * 把各种畸形组合都试一遍。
 */
#include "loader.h"
#include "program.h"
#include "types.h"

#define PE_LFANEW_OFFSET      0x3Cu
#define PE_MACHINE_I386       0x014Cu
#define PE_MAGIC_PE32         0x010Bu
#define PE_CHAR_EXECUTABLE    0x0002u
#define PE_MIN_HEADER_BYTES   64u

static uint16_t read_u16(const uint8_t *at)
{
    return (uint16_t)((uint16_t)at[0] | ((uint16_t)at[1] << 8));
}

static uint32_t read_u32(const uint8_t *at)
{
    return (uint32_t)at[0] | ((uint32_t)at[1] << 8) |
           ((uint32_t)at[2] << 16) | ((uint32_t)at[3] << 24);
}

/* 纯函数：解析 + 校验 PE32 头。见 loader.h 的说明。 */
int pe_parse(const uint8_t *header, uint32_t header_bytes, uint32_t file_size,
             pe_info_t *out)
{
    if (header == 0 || out == 0 || header_bytes < PE_MIN_HEADER_BYTES) {
        return PROG_ERR_FORMAT;
    }
    if (header[0] != 'M' || header[1] != 'Z') {
        return PROG_ERR_FORMAT;
    }

    uint32_t pe = read_u32(header + PE_LFANEW_OFFSET);
    if (pe + 24u > header_bytes) {
        return PROG_ERR_FORMAT;
    }
    if (header[pe] != 'P' || header[pe + 1] != 'E' ||
        header[pe + 2] != 0 || header[pe + 3] != 0) {
        return PROG_ERR_FORMAT;
    }

    uint16_t machine  = read_u16(header + pe + 4);
    uint16_t nsec     = read_u16(header + pe + 6);
    uint16_t opt_size = read_u16(header + pe + 20);
    uint16_t chars    = read_u16(header + pe + 22);

    if (machine != PE_MACHINE_I386 || nsec == 0 || nsec > 16) {
        return PROG_ERR_FORMAT;
    }
    if ((chars & PE_CHAR_EXECUTABLE) == 0 || opt_size < 96) {
        return PROG_ERR_FORMAT;
    }

    uint32_t opt = pe + 24u;
    if (opt + opt_size > header_bytes) {
        return PROG_ERR_FORMAT;
    }
    if (read_u16(header + opt) != PE_MAGIC_PE32) {
        return PROG_ERR_FORMAT;
    }

    uint32_t entry_rva  = read_u32(header + opt + 16);
    uint32_t image_base = read_u32(header + opt + 28);
    uint32_t size_image = read_u32(header + opt + 56);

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
    if (table + (uint32_t)nsec * 40u > header_bytes) {
        return PROG_ERR_FORMAT;
    }

    /* 每个节区：VA 必须落在镜像里，数据必须落在文件里。
     * 这两条是加载器唯一的"地址安全"依据，所以放在解析里一起验。 */
    for (uint32_t index = 0; index < nsec; index++) {
        const uint8_t *section = header + table + index * 40u;
        uint32_t vsize = read_u32(section + 8);
        uint32_t va    = read_u32(section + 12);
        uint32_t rsize = read_u32(section + 16);
        uint32_t rptr  = read_u32(section + 20);

        if (vsize == 0) {
            continue;
        }
        if (va >= size_image || vsize > size_image - va) {
            return PROG_ERR_FORMAT;
        }
        if (rsize > 0 && (rptr > file_size || rsize > file_size - rptr)) {
            return PROG_ERR_FORMAT;
        }
    }

    out->entry         = image_base + entry_rva;
    out->image_size    = size_image;
    out->section_table = table;
    out->section_count = nsec;
    return 0;
}

