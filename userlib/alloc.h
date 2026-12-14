/* alloc.h — 区域内的通用分配器（纯函数，主机侧可测）
 *
 * 为什么单独抽出来：malloc 以前是"只会往上顶"的 bump 分配器，free 是空操作。
 * 一旦要支持反复分配/释放（FILE 流的缓冲、长跑程序），就必须有真正的
 * "找空闲块 + 切分 + 相邻合并"——这正好是最容易写错、又最适合主机单测的一段。
 *
 * 所以这里是纯函数：它只管一段自己拿到的连续内存（arena），不碰 SYS_BRK。
 * malloc.c 负责"不够就 sys_brk 扩一段，然后 alloc_expand 接上去"。
 *
 * 布局：每个块前面有 16 字节头（magic + 带空闲位的大小 + 前后指针），
 * 块之间物理相邻、双向链成一个环不起来的有序表；空闲与否记在 size 的最低位
 * （载荷永远按 8 字节对齐，所以最低三位是空闲的）。
 */
#ifndef USERLIB_ALLOC_H
#define USERLIB_ALLOC_H

#include "types.h"

#define ALLOC_ALIGN      8u
#define ALLOC_MAGIC      0x4C4C4F43u     /* "COLL"：用来抓野指针与重复释放 */
#define ALLOC_MIN_SPLIT  16u             /* 切分后剩下的载荷小于它就整块给出 */

typedef struct alloc_block {
    uint32_t magic;                      /* ALLOC_MAGIC */
    uint32_t size;                       /* 载荷字节数 | 空闲位（bit0） */
    struct alloc_block *prev;            /* 物理相邻的前一块（NULL = 表头） */
    struct alloc_block *next;            /* 物理相邻的后一块（NULL = 表尾） */
} alloc_block_t;

typedef struct {
    uint8_t *arena;                      /* 区域起点 */
    size_t   arena_size;                 /* 已经交给分配器的总字节数 */
    alloc_block_t *head;
    alloc_block_t *tail;
} allocator_t;

/* 用一段连续内存初始化（size 会被向下取整到块头 + 对齐） */
void alloc_init(allocator_t *heap, void *arena, size_t size);

/* 在尾部追加一段**紧邻**的内存（malloc 扩堆时用）。返回 1 成功 */
int alloc_expand(allocator_t *heap, void *extension, size_t size);

/* 分配；失败返回 NULL。返回的指针至少 8 字节对齐 */
void *alloc_alloc(allocator_t *heap, size_t size);

/* 释放。返回 1 = 成功；0 = 指针不在这个区域里（野指针/重复释放） */
int alloc_free(allocator_t *heap, void *pointer);

/* 查询一个已分配指针的载荷字节数（realloc 用）。
 * 返回 1 = 指针有效且已分配（*size 写出载荷大小）；0 = 野指针/已释放/越界。 */
int alloc_size(const allocator_t *heap, const void *pointer, size_t *size);

/* 统计：空闲字节（不含块头）与已用字节（载荷），主要给测试和 info 用 */
size_t alloc_free_bytes(const allocator_t *heap);
size_t alloc_used_bytes(const allocator_t *heap);

#endif /* USERLIB_ALLOC_H */
