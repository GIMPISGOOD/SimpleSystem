/* io.h — 端口 I/O 与 CPU 指令封装
 *
 * 全部为 static inline，零调用开销，也不产生外部符号。
 */
#ifndef KERNEL_IO_H
#define KERNEL_IO_H

#include "types.h"

static inline void outb(uint16_t port, uint8_t value)
{
    __asm__ __volatile__("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline void outw(uint16_t port, uint16_t value)
{
    __asm__ __volatile__("outw %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint8_t inb(uint16_t port)
{
    uint8_t value;
    __asm__ __volatile__("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline uint16_t inw(uint16_t port)
{
    uint16_t value;
    __asm__ __volatile__("inw %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

/* 向未使用的 0x80 端口写一次，产生约 1us 的总线延迟（用于老的 8259/8042） */
static inline void outl(uint16_t port, uint32_t value)
{
    __asm__ __volatile__("outl %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint32_t inl(uint16_t port)
{
    uint32_t value;
    __asm__ __volatile__("inl %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void io_wait(void)
{
    outb(0x80, 0);
}

static inline void cpu_cli(void) { __asm__ __volatile__("cli" : : : "memory"); }
static inline void cpu_sti(void) { __asm__ __volatile__("sti" : : : "memory"); }
static inline void cpu_hlt(void) { __asm__ __volatile__("hlt" : : : "memory"); }

/* 保存/恢复 EFLAGS：需要在"临时开中断"的代码段里用，避免把调用者原本的
 * IF=0 改成 IF=1（或者反过来）。 */
static inline uint32_t cpu_flags(void)
{
    uint32_t flags;
    __asm__ __volatile__("pushf; pop %0" : "=r"(flags));
    return flags;
}

static inline void cpu_restore_flags(uint32_t flags)
{
    __asm__ __volatile__("push %0; popf" : : "r"(flags) : "memory", "cc");
}

#endif /* KERNEL_IO_H */
