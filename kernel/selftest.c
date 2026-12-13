/* selftest.c — 文件系统自检（fstest 命令）
 *
 * 三组检查，分别对应 FAT32 阶段必须证明的三件事：
 *
 *   big    一次写 128 KiB 并逐字节读回。用 512 字节的簇时这跨 256 个簇，
 *          压的是"分配 -> 串链 -> 按链写数据 -> 按链读回来"整条路径。
 *   names  255 个字符的名字能建、能查到、能列出、能删；256 个字符被拒。
 *          压的是 20 个 LFN 条目、8.3 别名派生与路径长度上限。
 *   fill   把盘写到满，确认返回的是"空间不足"而不是把结构写坏；删干净
 *          之后空闲簇数必须回到原值。这条同时校验 FAT 链释放与 FSInfo 计数
 *          （FAT32）——两者都不一致的话，空闲数一定对不上。
 *
 * 全部通过时返回 0。检查失败时打印一行带具体数字的诊断，不做任何"自动修复"。
 */
#include "selftest.h"
#include "console.h"
#include "fat16.h"
#include "../fs/fs_internal.h"
#include "string.h"
#include "types.h"

#define BIG_BYTES        (128u * 1024u)
#define FILL_BYTES       (128u * 1024u)
#define FILL_DIR         "filltest"
#define FILL_MAX_FILES   2048
#define MANY_DIR         "many"      /* ls 分页用的样本目录 */
#define MANY_FILES       25
#define NAME_LIMIT       255

/* 128 KiB 的测试数据。放 .bss 而不是栈上：内核栈只有 16 KiB。 */
static uint8_t pattern_buffer[BIG_BYTES];

/* fs_list 的临时数组（一项 264 字节） */
static fs_entry_t list_buffer[16];

/* ------------------------------------------------------------ 工具 */

static uint8_t pattern_byte(uint32_t index)
{
    return (uint8_t)(index * 31u + (index >> 9) + 7u);
}

static void fill_pattern(uint8_t *buffer, uint32_t size)
{
    for (uint32_t i = 0; i < size; i++) {
        buffer[i] = pattern_byte(i);
    }
}

/* "filltest/f0000.bin" —— 没有 sprintf，手工拼四位序号 */
static void fill_name(char *out, int index)
{
    static const char prefix[] = FILL_DIR "/f";
    int length = 0;

    while (prefix[length] != '\0') {
        out[length] = prefix[length];
        length++;
    }
    out[length++] = (char)('0' + (index / 1000) % 10);
    out[length++] = (char)('0' + (index / 100) % 10);
    out[length++] = (char)('0' + (index / 10) % 10);
    out[length++] = (char)('0' + index % 10);
    out[length++] = '.';
    out[length++] = 'b';
    out[length++] = 'i';
    out[length++] = 'n';
    out[length] = '\0';
}

/* "many/f00.bin" —— 没有 sprintf，手工拼两位序号 */
static void many_name(char *out, int index)
{
    static const char prefix[] = MANY_DIR "/f";
    int length = 0;

    while (prefix[length] != '\0') {
        out[length] = prefix[length];
        length++;
    }
    out[length++] = (char)('0' + (index / 10) % 10);
    out[length++] = (char)('0' + index % 10);
    out[length++] = '.';
    out[length++] = 'b';
    out[length++] = 'i';
    out[length++] = 'n';
    out[length] = '\0';
}

static uint32_t cluster_bytes(void)
{
    return fs_get_info()->cluster_bytes;
}

/* ------------------------------------------------------------ big */

static int test_big(void)
{
    int status;

    fill_pattern(pattern_buffer, BIG_BYTES);
    status = fs_write("bigtest.bin", pattern_buffer, BIG_BYTES);
    if (status != FS_OK) {
        kprintf("fstest big: write failed (%d)\n", status);
        return 1;
    }

    memset(pattern_buffer, 0xA5, sizeof(pattern_buffer));
    status = fs_read("bigtest.bin", pattern_buffer, BIG_BYTES);
    if (status != (int)BIG_BYTES) {
        kprintf("fstest big: read returned %d, expected %u\n", status, BIG_BYTES);
        fs_delete("bigtest.bin");
        return 1;
    }
    for (uint32_t i = 0; i < BIG_BYTES; i++) {
        if (pattern_buffer[i] != pattern_byte(i)) {
            kprintf("fstest big: mismatch at byte %u (0x%02x != 0x%02x)\n",
                    i, pattern_buffer[i], pattern_byte(i));
            fs_delete("bigtest.bin");
            return 1;
        }
    }

    fs_entry_t info;
    status = fs_stat("bigtest.bin", &info);
    if (status != FS_OK) {
        kprintf("fstest big: stat failed (%d)\n", status);
        fs_delete("bigtest.bin");
        return 1;
    }
    if (info.size != BIG_BYTES) {
        kprintf("fstest big: size %u, expected %u\n", info.size, BIG_BYTES);
        fs_delete("bigtest.bin");
        return 1;
    }

    status = fs_delete("bigtest.bin");
    if (status != FS_OK) {
        kprintf("fstest big: delete failed (%d)\n", status);
        return 1;
    }

    kprintf("big: %u bytes across %u clusters, read back byte for byte\n",
            BIG_BYTES, BIG_BYTES / cluster_bytes());
    return 0;
}

/* ------------------------------------------------------------ names */

static int test_names(void)
{
    static char long_name[FS_NAME_MAX];
    static char too_long[FS_NAME_MAX + 8];
    int status;
    int found = 0;

    /* 255 个字符：251 个 'n' 加 ".txt"（LFN 上限就是 255） */
    for (int i = 0; i < NAME_LIMIT - 4; i++) {
        long_name[i] = 'n';
    }
    long_name[NAME_LIMIT - 4] = '.';
    long_name[NAME_LIMIT - 3] = 't';
    long_name[NAME_LIMIT - 2] = 'x';
    long_name[NAME_LIMIT - 1] = 't';
    long_name[NAME_LIMIT] = '\0';

    status = fs_write(long_name, "x", 1);
    if (status != FS_OK) {
        kprintf("fstest names: cannot create 255-char name (%d)\n", status);
        return 1;
    }

    fs_entry_t info;
    status = fs_stat(long_name, &info);
    if (status != FS_OK) {
        kprintf("fstest names: stat of 255-char name failed (%d)\n", status);
        fs_delete(long_name);
        return 1;
    }
    if (info.size != 1 || strlen(info.name) != NAME_LIMIT) {
        kprintf("fstest names: size %u, name length %u (expected 1 and %d)\n",
                info.size, (uint32_t)strlen(info.name), NAME_LIMIT);
        fs_delete(long_name);
        return 1;
    }

    int count = fs_list("/", list_buffer, 16, 0);
    for (int i = 0; i < count; i++) {
        if (strcmp(list_buffer[i].name, long_name) == 0) {
            found = 1;
            break;
        }
    }
    if (!found) {
        kprintf("fstest names: 255-char name missing from list (%d entries)\n", count);
        fs_delete(long_name);
        return 1;
    }

    status = fs_delete(long_name);
    if (status != FS_OK) {
        kprintf("fstest names: delete of 255-char name failed (%d)\n", status);
        return 1;
    }

    /* 256 个字符必须报 invalid name，而不是被截断成 255 个字符写进去 */
    for (int i = 0; i < NAME_LIMIT + 1 - 4; i++) {
        too_long[i] = 'n';
    }
    too_long[NAME_LIMIT + 1 - 4] = '.';
    too_long[NAME_LIMIT + 1 - 3] = 't';
    too_long[NAME_LIMIT + 1 - 2] = 'x';
    too_long[NAME_LIMIT + 1 - 1] = 't';
    too_long[NAME_LIMIT + 1] = '\0';

    status = fs_write(too_long, "x", 1);
    if (status != FS_ERR_BAD_NAME) {
        kprintf("fstest names: 256-char name accepted (%d), expected invalid name\n", status);
        return 1;
    }

    kprintf("names: 255 chars created, stat, listed and deleted; 256 chars rejected\n");
    return 0;
}

/* ------------------------------------------------------------ many */

/* 造一个有 25 个文件的目录：超过 ls 的每页 20 条，用来验证分页确实
 * 把整目录都列出来了（旧实现会静默停在 32 条上）。
 * `fstest many clean` 反过来把目录删干净。 */
static int test_many(int clean)
{
    char name[32];
    int status;

    if (clean) {
        for (int i = 0; i < MANY_FILES; i++) {
            many_name(name, i);
            status = fs_delete(name);
            if (status != FS_OK && status != FS_ERR_NOT_FOUND) {
                kprintf("fstest many: delete %d failed (%d)\n", i, status);
                return 1;
            }
        }
        status = fs_rmdir(MANY_DIR);
        if (status != FS_OK && status != FS_ERR_NOT_FOUND) {
            kprintf("fstest many: rmdir failed (%d)\n", status);
            return 1;
        }
        kprintf("many: removed %d files from %s\n", MANY_FILES, MANY_DIR);
        return 0;
    }

    status = fs_mkdir(MANY_DIR);
    if (status != FS_OK && status != FS_ERR_EXISTS) {
        kprintf("fstest many: mkdir failed (%d)\n", status);
        return 1;
    }
    for (int i = 0; i < MANY_FILES; i++) {
        many_name(name, i);
        status = fs_write(name, "x", 1);
        if (status != FS_OK) {
            kprintf("fstest many: write %d failed (%d)\n", i, status);
            return 1;
        }
    }
    kprintf("many: created %d files in %s (ls it to see paging)\n", MANY_FILES, MANY_DIR);
    return 0;
}

/* ------------------------------------------------------------ fill */

static int test_fill(void)
{
    static char name[32];
    uint32_t free_before = 0;
    uint32_t free_after = 0;
    int files = 0;
    int status;

    if (fs_free_clusters(&free_before) != FS_OK) {
        kprintf("fstest fill: cannot read free cluster count\n");
        return 1;
    }

    status = fs_mkdir(FILL_DIR);
    if (status == FS_ERR_EXISTS) {
        kprintf("fstest fill: %s already exists (remove it first)\n", FILL_DIR);
        return 1;
    }
    if (status != FS_OK) {
        kprintf("fstest fill: mkdir failed (%d)\n", status);
        return 1;
    }

    fill_pattern(pattern_buffer, FILL_BYTES);
    for (files = 0; files < FILL_MAX_FILES; files++) {
        fill_name(name, files);
        status = fs_write(name, pattern_buffer, FILL_BYTES);
        if (status != FS_OK) {
            break;
        }
    }
    if (status != FS_ERR_NO_SPACE) {
        kprintf("fstest fill: stopped with %d (%d files), expected no space left\n",
                status, files);
        return 1;
    }
    if (files == 0) {
        kprintf("fstest fill: volume was already full\n");
        return 1;
    }

    uint32_t one_file = FILL_BYTES / cluster_bytes();
    if (fs_free_clusters(&free_after) != FS_OK || free_after >= one_file) {
        kprintf("fstest fill: %u free clusters left, still room for one file\n", free_after);
        return 1;
    }

    /* 全部删掉：文件的簇、被撑大的目录链都必须还回来 */
    for (int i = 0; i < files; i++) {
        fill_name(name, i);
        status = fs_delete(name);
        if (status != FS_OK) {
            kprintf("fstest fill: delete %d failed (%d)\n", i, status);
            return 1;
        }
    }
    status = fs_rmdir(FILL_DIR);
    if (status != FS_OK) {
        kprintf("fstest fill: rmdir failed (%d)\n", status);
        return 1;
    }
    if (fs_free_clusters(&free_after) != FS_OK) {
        kprintf("fstest fill: cannot read free cluster count after cleanup\n");
        return 1;
    }
    if (free_after != free_before) {
        kprintf("fstest fill: %u free clusters before, %u after cleanup (leak or miscount)\n",
                free_before, free_after);
        return 1;
    }

    kprintf("fill: %d files of %u KiB, full, then free clusters back to %u\n",
            files, FILL_BYTES / 1024, free_after);
    return 0;
}

/* 故意制造孤儿簇：分配了但不写进任何目录项，fsck 应当把它们数出来。
 * 这是唯一能验证"孤儿检测"确实工作的办法——正常操作不会漏簇。 */
#define LEAK_MAX 8

/* 内核里没有 atoi（也用不到别的数字解析），这里只认十进制小整数 */
static int parse_uint(const char *text)
{
    int value = 0;

    if (text == NULL) {
        return 0;
    }
    while (*text >= '0' && *text <= '9' && value < 1000) {
        value = value * 10 + (*text - '0');
        text++;
    }
    return value;
}
static uint32_t leak_clusters[LEAK_MAX];
static int leak_count;

static int test_leak(int count)
{
    if (count <= 0 || count > LEAK_MAX) {
        kprintf("fstest leak: count must be 1..%d\n", LEAK_MAX);
        return 1;
    }
    leak_count = 0;
    for (int i = 0; i < count; i++) {
        int cluster = fat_alloc_cluster();
        if (cluster < 0) {
            kprintf("fstest leak: allocation failed after %d cluster(s)\n", leak_count);
            return 1;
        }
        leak_clusters[leak_count++] = (uint32_t)cluster;
    }
    if (fat_sync() != FS_OK) {
        kprintf("fstest leak: sync failed\n");
        return 1;
    }
    kprintf("leaked %d cluster(s), fsck should report them\n", leak_count);
    return 0;
}

static int test_unleak(void)
{
    int freed = 0;

    for (int i = 0; i < leak_count; i++) {
        if (fat_free_chain(leak_clusters[i]) == FS_OK) {
            freed++;
        }
    }
    leak_count = 0;
    if (fat_sync() != FS_OK) {
        kprintf("fstest unleak: sync failed\n");
        return 1;
    }
    if (freed == 0) {
        kprintf("fstest unleak: nothing was leaked\n");
        return 1;
    }
    kprintf("freed %d leaked cluster(s)\n", freed);
    return 0;
}

/* ------------------------------------------------------------ 入口 */

int selftest_command(int argc, char **argv)
{
    const char *what = (argc > 1) ? argv[1] : "";
    int failures = 0;

    if (strcmp(what, "big") == 0) {
        return test_big();
    }
    if (strcmp(what, "names") == 0) {
        return test_names();
    }
    if (strcmp(what, "many") == 0) {
        int clean = (argc > 2) && strcmp(argv[2], "clean") == 0;
        return test_many(clean);
    }
    if (strcmp(what, "fill") == 0) {
        return test_fill();
    }
    if (strcmp(what, "leak") == 0) {
        return test_leak((argc > 2) ? parse_uint(argv[2]) : 1);
    }
    if (strcmp(what, "unleak") == 0) {
        return test_unleak();
    }
    if (what[0] != '\0' && strcmp(what, "all") != 0) {
        kprintf("usage: fstest [big|names|many [clean]|fill|leak <n>|unleak]\n");
        return 1;
    }

    failures += test_big();
    failures += test_names();
    if (strcmp(what, "all") == 0) {
        failures += test_fill();
    }
    if (failures == 0) {
        kprintf("fstest: all checks passed\n");
    } else {
        kprintf("fstest: %d check(s) failed\n", failures);
    }
    return failures ? 1 : 0;
}
