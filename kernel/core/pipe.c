/* pipe.c — 管道：固定槽位的环形缓冲（D1a）
 *
 * 一个管道就是一个 512 字节的环，加两个引用计数（读者/写者各几个）。
 * 这一层是**纯内核对象**：不认识进程、不认识调度器、也不会阻塞——阻塞是 D1c
 * 在系统调用层用"让出 CPU 再重试"做的。分层的原因很实际：管道本身的读写语义
 * 可以用自检直接验证（不需要两个进程真的跑起来）。
 *
 * 读的返回值约定（D1c 的阻塞逻辑就靠它区分三种状态）：
 *   > 0  读到了这么多字节
 *     0  现在没数据，但写端还活着（调用者可以等）
 *    -1  写端已关闭且缓冲空（EOF）
 *    -2  管道号无效（或已经回收）
 *
 * 写的返回值同理：
 *   > 0  写进去这么多字节
 *     0  缓冲满了（调用者可以等）
 *    -1  没有读者了（EPIPE，调用者该放弃）
 */
#include "pipe.h"
#include "string.h"
#include "types.h"
#include "wait.h"

#define PIPE_SLOTS 4
#define PIPE_BYTES 512

typedef struct {
    int      used;
    int      readers;
    int      writers;
    uint32_t head;                       /* 下一个要读的位置 */
    uint32_t tail;                       /* 下一个要写的位置 */
    uint32_t count;                      /* 缓冲里有多少字节 */
    waitq_t  readable;                   /* 读端等"有数据/EOF" */
    waitq_t  writable;                   /* 写端等"有空间/没读者" */
    uint8_t  buffer[PIPE_BYTES];
} pipe_t;

static pipe_t pool[PIPE_SLOTS];

static pipe_t *lookup(int id)
{
    if (id < 0 || id >= PIPE_SLOTS || !pool[id].used) {
        return NULL;
    }
    return &pool[id];
}

int pipe_create(void)
{
    for (int i = 0; i < PIPE_SLOTS; i++) {
        if (pool[i].used) {
            continue;
        }
        memset(&pool[i], 0, sizeof(pool[i]));
        pool[i].used = 1;
        pool[i].readers = 1;
        pool[i].writers = 1;
        waitq_init(&pool[i].readable);
        waitq_init(&pool[i].writable);
        return i;
    }
    return -1;
}

void pipe_release_reader(int id)
{
    pipe_t *pipe = lookup(id);

    if (pipe == NULL) {
        return;
    }
    if (pipe->readers > 0) {
        pipe->readers--;
    }
    if (pipe->readers == 0 && pipe->writers == 0) {
        pipe->used = 0;                  /* 两端都走了：槽位回收 */
    }
    waitq_wake_all(&pipe->writable);     /* 写端可能在等"有读者" */
    waitq_wake_all(&pipe->readable);
}

void pipe_release_writer(int id)
{
    pipe_t *pipe = lookup(id);

    if (pipe == NULL) {
        return;
    }
    if (pipe->writers > 0) {
        pipe->writers--;
    }
    if (pipe->readers == 0 && pipe->writers == 0) {
        pipe->used = 0;
    }
    waitq_wake_all(&pipe->readable);     /* 读端可能在等 EOF */
    waitq_wake_all(&pipe->writable);
}

int pipe_available(int id)
{
    pipe_t *pipe = lookup(id);

    return (pipe == NULL) ? -1 : (int)pipe->count;
}

int pipe_write(int id, const void *data, uint32_t length)
{
    pipe_t *pipe = lookup(id);
    const uint8_t *bytes = (const uint8_t *)data;
    uint32_t written = 0;

    if (pipe == NULL) {
        return -2;
    }
    if (pipe->readers == 0) {
        return -1;                       /* 没人接了：写下去只会丢 */
    }
    while (written < length && pipe->count < PIPE_BYTES) {
        pipe->buffer[pipe->tail] = bytes[written++];
        pipe->tail = (pipe->tail + 1u) % PIPE_BYTES;
        pipe->count++;
    }
    if (written > 0) {
        waitq_wake_all(&pipe->readable);
    }
    return (int)written;
}

int pipe_read(int id, void *buffer, uint32_t length)
{
    pipe_t *pipe = lookup(id);
    uint8_t *out = (uint8_t *)buffer;
    uint32_t taken = 0;

    if (pipe == NULL) {
        return -2;
    }
    while (taken < length && pipe->count > 0) {
        out[taken++] = pipe->buffer[pipe->head];
        pipe->head = (pipe->head + 1u) % PIPE_BYTES;
        pipe->count--;
    }
    if (taken > 0) {
        waitq_wake_all(&pipe->writable);
        return (int)taken;
    }
    return (pipe->writers > 0) ? 0 : -1;
}

int pipe_wait_readable(int id, uint32_t timeout_ticks)
{
    pipe_t *pipe = lookup(id);

    return (pipe != NULL) ? waitq_sleep(&pipe->readable, timeout_ticks) : 1;
}

int pipe_wait_writable(int id, uint32_t timeout_ticks)
{
    pipe_t *pipe = lookup(id);

    return (pipe != NULL) ? waitq_sleep(&pipe->writable, timeout_ticks) : 1;
}

int pipe_init(void)
{
    static const char message[] = "hello pipe";
    char buffer[32];
    int failures = 0;

    memset(pool, 0, sizeof(pool));

    int id = pipe_create();
    if (id < 0) {
        return -1;
    }

    /* 基本往返：写 10 个字节，分两次读回来 */
    if (pipe_write(id, message, 10) != 10) {
        failures++;
    }
    if (pipe_available(id) != 10) {
        failures++;
    }
    if (pipe_read(id, buffer, 4) != 4 || memcmp(buffer, "hell", 4) != 0) {
        failures++;
    }
    if (pipe_read(id, buffer, 32) != 6 || memcmp(buffer, "o pipe", 6) != 0) {
        failures++;
    }
    /* 写端还活着：空管道是"暂时没数据"，不是 EOF */
    if (pipe_read(id, buffer, 4) != 0) {
        failures++;
    }

    /* 写满：512 字节之后不能再写，但能全部读出来 */
    uint8_t chunk[PIPE_BYTES];
    for (uint32_t i = 0; i < PIPE_BYTES; i++) {
        chunk[i] = (uint8_t)('a' + (i % 26u));
    }
    if (pipe_write(id, chunk, PIPE_BYTES) != PIPE_BYTES) {
        failures++;
    }
    if (pipe_write(id, "x", 1) != 0) {
        failures++;                      /* 满了：返回 0 让调用者等 */
    }
    if (pipe_read(id, buffer, 0) != 0) {
        failures++;                      /* 长度为 0 的读不该动状态 */
    }
    static uint8_t drain[PIPE_BYTES];
    if (pipe_read(id, drain, PIPE_BYTES) != PIPE_BYTES) {
        failures++;
    }
    if (memcmp(drain, chunk, PIPE_BYTES) != 0) {
        failures++;
    }

    /* 关闭写端：读完剩下的就是 EOF；两端都关闭后槽位要能回收 */
    pipe_release_writer(id);
    if (pipe_read(id, buffer, 4) != -1) {
        failures++;
    }
    pipe_release_reader(id);
    if (pipe_read(id, buffer, 4) != -2) {
        failures++;
    }
    if (pipe_create() != 0) {
        failures++;                      /* 槽位应该回到了 0 号 */
    }

    return (failures == 0) ? 0 : -1;
}
