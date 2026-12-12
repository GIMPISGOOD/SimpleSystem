/* types.h — 基础类型定义
 *
 * 内核为 freestanding 环境，不能包含任何 C 标准库头文件，
 * 因此这里自行定义固定宽度整数类型。
 */
#ifndef KERNEL_TYPES_H
#define KERNEL_TYPES_H

typedef unsigned char      uint8_t;
typedef signed char        int8_t;
typedef unsigned short     uint16_t;
typedef signed short       int16_t;
typedef unsigned int       uint32_t;
typedef signed int         int32_t;
typedef unsigned long long uint64_t;
typedef signed long long   int64_t;

typedef unsigned int       size_t;
typedef unsigned int       uintptr_t;

#define NULL ((void *)0)

#define PACKED __attribute__((packed))
#define UNUSED(x) ((void)(x))

#endif /* KERNEL_TYPES_H */
