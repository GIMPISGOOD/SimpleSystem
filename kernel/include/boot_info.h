/* boot_info.h — 引导器与内核之间的数据契约
 *
 * boot.asm 在进入保护模式前把这块信息写到固定的物理地址 BOOT_INFO_ADDR，
 * 内核启动后直接读取。两侧的结构布局必须严格一致（全部 32 位字段，无填充）。
 */
#ifndef KERNEL_BOOT_INFO_H
#define KERNEL_BOOT_INFO_H

#include "types.h"

#define BOOT_INFO_ADDR   0x4000u
#define BOOT_INFO_MAGIC  0x544F4F42u   /* 'BOOT' (小端) */

typedef struct PACKED {
    uint32_t magic;        /* BOOT_INFO_MAGIC */
    uint32_t e820_count;   /* E820 条目数 */
    uint32_t e820_addr;    /* E820 条目数组的物理地址 */
    uint32_t kernel_base;  /* C 内核加载地址，恒为 0x9000 */
} boot_info_t;

/* int 0x15, eax=0xE820 返回的 24 字节条目 */
typedef struct PACKED {
    uint64_t base;
    uint64_t length;
    uint32_t type;         /* 1 = 可用内存 */
    uint32_t acpi_ext;
} e820_entry_t;

static inline const boot_info_t *boot_info(void)
{
    return (const boot_info_t *)BOOT_INFO_ADDR;
}

static inline const e820_entry_t *boot_info_e820(void)
{
    return (const e820_entry_t *)boot_info()->e820_addr;
}

#endif /* KERNEL_BOOT_INFO_H */
