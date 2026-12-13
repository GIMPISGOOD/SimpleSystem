/* fsck.c — 卷一致性检查（G1a）
 *
 * 只读：fsck 不修盘。发现问题就报出来，修不修由人决定——一个会在检查阶段
 * 顺手改盘的 fsck 是最难 debug 的东西。
 *
 * 内存预算：可达位图放在 .bss，按上限 FSCK_MAX_CLUSTERS 静态开（16 KiB，
 * 对应 64 MiB 的数据区，正好是本项目装得下的最大卷）。位图不能放内核栈
 * （内核栈只有 44 KiB），也不能无上限地静态开——内核镜像的末端被 0x84000 的
 * guard page 卡着（见 AGENTS.md §4、§6.10），超一点构建就会失败。
 */
#include "fsck.h"
#include "console.h"
#include "fat16.h"
#include "fs_internal.h"
#include "string.h"

#define FSCK_MAX_CLUSTERS 131072u   /* 位图 16 KiB；再大就报错，见下面 */
#define FSCK_MAX_DEPTH    16

static uint8_t reachable[FSCK_MAX_CLUSTERS / 8];
static uint8_t sector_a[SECTOR_SIZE];
static uint8_t sector_b[SECTOR_SIZE];

static uint32_t g_problems;
static uint32_t g_dirs;
static uint32_t g_files;
static uint32_t g_reachable;

static int bit_test(uint32_t cluster)
{
    return (reachable[cluster >> 3] >> (cluster & 7u)) & 1;
}

static void bit_set(uint32_t cluster)
{
    reachable[cluster >> 3] |= (uint8_t)(1u << (cluster & 7u));
}

static void problem(const char *what, uint32_t value)
{
    kprintf("fsck: %s: %u\n", what, value);
    g_problems++;
}

/* 检查 FAT 的第 0 份与其余副本是否逐字节相同 */
static void check_fat_copies(void)
{
    uint32_t copies = g_fat.num_fats;
    uint32_t sectors = g_fat.fat_sectors;
    uint32_t mismatched = 0;
    uint32_t first_bad = 0;

    if (copies < 2) {
        kprintf("fsck: fat copies: only %u (nothing to compare)\n", copies);
        return;
    }
    for (uint32_t copy = 1; copy < copies; copy++) {
        for (uint32_t i = 0; i < sectors; i++) {
            if (fs_read_sector(g_fat.fat_start + i, sector_a) != FS_OK) {
                problem("cannot read fat sector", i);
                return;
            }
            if (fs_read_sector(g_fat.fat_start + copy * sectors + i, sector_b) != FS_OK) {
                problem("cannot read fat copy sector", i);
                return;
            }
            if (memcmp(sector_a, sector_b, SECTOR_SIZE) != 0) {
                if (mismatched == 0) {
                    first_bad = i;
                }
                mismatched++;
            }
        }
    }
    if (mismatched != 0) {
        kprintf("fsck: fat copies differ: %u sector(s), first at %u\n", mismatched, first_bad);
        g_problems += mismatched;
    } else {
        kprintf("fsck: fat copies agree (%u x %u sectors)\n", copies, sectors);
    }
}

/* 走一条簇链：标位、计数、查越界/复用/长度。
 * is_dir 时不算期望长度（目录链的长度没有记录）。 */
static void walk_chain(uint32_t start, uint32_t size, int is_dir)
{
    const uint32_t limit = fat_cluster_limit();
    const uint32_t bytes = fs_cluster_bytes();
    uint32_t expected = 0;
    uint32_t steps = 0;
    uint32_t cluster = start;

    if (start < 2) {
        if (size != 0) {
            problem("entry with no cluster but size", size);
        }
        return;
    }
    if (!is_dir) {
        expected = (size + bytes - 1) / bytes;
    }
    for (;;) {
        if (cluster < 2 || cluster >= limit) {
            problem("chain points outside the data area", cluster);
            return;
        }
        if (bit_test(cluster)) {
            problem("cluster reachable twice (cross-link)", cluster);
            return;
        }
        bit_set(cluster);
        g_reachable++;
        steps++;
        if (steps > g_fat.cluster_count) {
            problem("chain longer than the volume (loop)", start);
            return;
        }
        int next = fat_next_cluster(cluster);
        if (next < 0) {
            break;                       /* 链尾或 FAT 项损坏：后者由上面的检查兜住 */
        }
        cluster = (uint32_t)next;
    }
    if (expected != 0 && steps != expected) {
        kprintf("fsck: chain length %u but size needs %u (start %u)\n", steps, expected, start);
        g_problems++;
    }
}

/* dir.c 的迭代器共用一份静态扇区缓冲（dir_buffer），所以**不能在遍历一个目录
 * 的过程中再去遍历子目录**：嵌套一层就会把父目录的缓冲覆盖掉，父目录看起来
 * "提前结束"（第一次跑 fsck 时根目录只数出 8 个文件，剩下的都成了"孤儿"）。
 * 因此先把子目录记下来，等父目录走完再递归。 */
#define FSCK_MAX_CHILDREN 32

static void walk_dir(uint32_t first_cluster, uint32_t depth)
{
    dir_iter_t iter;
    dir_entry_t entry;
    uint32_t children[FSCK_MAX_CHILDREN];
    int child_count = 0;

    if (depth > FSCK_MAX_DEPTH) {
        problem("directory nesting deeper than", FSCK_MAX_DEPTH);
        return;
    }
    dir_iter_begin(&iter, first_cluster);
    while (dir_iter_next(&iter, &entry)) {
        if (is_dot_entry(&entry) || (entry.attr & FS_ATTR_VOLUME) != 0) {
            continue;
        }
        if ((entry.attr & FS_ATTR_DIR) != 0) {
            g_dirs++;
            if (entry.cluster < 2) {
                problem("directory entry without a cluster", entry.size);
                continue;
            }
            walk_chain(entry.cluster, 0, 1);
            if (child_count < FSCK_MAX_CHILDREN) {
                children[child_count++] = entry.cluster;
            } else {
                problem("too many subdirectories in one directory", entry.cluster);
            }
            continue;
        }
        g_files++;
        walk_chain(entry.cluster, entry.size, 0);
    }
    for (int i = 0; i < child_count; i++) {
        walk_dir(children[i], depth + 1);
    }
}

/* 空闲簇与孤儿簇 */
static void check_free_and_orphans(uint32_t *free_out)
{
    const uint32_t limit = fat_cluster_limit();
    uint32_t free_clusters = 0;
    uint32_t orphans = 0;

    for (uint32_t cluster = 2; cluster < limit; cluster++) {
        uint32_t value = 0;
        if (fat_get(cluster, &value) != FS_OK) {
            problem("cannot read fat entry", cluster);
            return;
        }
        if (value == FAT_FREE) {
            if (bit_test(cluster)) {
                problem("free in fat but referenced", cluster);
            }
            free_clusters++;
        } else if (!bit_test(cluster)) {
            orphans++;
        }
    }
    *free_out = free_clusters;
    if (orphans != 0) {
        kprintf("fsck: %u orphan cluster(s) (allocated, referenced by nothing)\n", orphans);
        g_problems += orphans;
    }
}

int fsck_run(void)
{
    uint32_t free_clusters = 0;
    uint32_t fsinfo_free = FSINFO_UNKNOWN;

    g_problems = 0;
    g_dirs = 0;
    g_files = 0;
    g_reachable = 0;
    memset(reachable, 0, sizeof(reachable));

    if (!fs_volume_mounted()) {
        kprintf("fsck: no volume mounted\n");
        return -1;
    }
    if (g_fat.cluster_count > FSCK_MAX_CLUSTERS) {
        kprintf("fsck: volume too large for the bitmap (%u clusters)\n", g_fat.cluster_count);
        return -1;
    }

    kprintf("fsck: %s, %u clusters x %u B, %u FAT x %u sectors\n",
            g_fat.is_fat32 ? "FAT32" : "FAT16",
            g_fat.cluster_count, fs_cluster_bytes(), g_fat.num_fats, g_fat.fat_sectors);

    check_fat_copies();
    if (g_fat.is_fat32) {
        walk_chain(g_fat.root_cluster, 0, 1);   /* 根目录是一条普通簇链 */
    }
    walk_dir(0, 0);
    check_free_and_orphans(&free_clusters);

    if (fs_free_clusters(&fsinfo_free) != FS_OK) {
        fsinfo_free = FSINFO_UNKNOWN;
    }
    if (fsinfo_free == FSINFO_UNKNOWN) {
        kprintf("fsck: free %u clusters, fsinfo unknown\n", free_clusters);
    } else if (fsinfo_free != free_clusters) {
        kprintf("fsck: free %u clusters, fsinfo says %u\n", free_clusters, fsinfo_free);
        g_problems++;
    } else {
        kprintf("fsck: free %u clusters, fsinfo agrees\n", free_clusters);
    }

    kprintf("fsck: tree: %u directories, %u files, %u clusters\n",
            g_dirs, g_files, g_reachable);

    if (g_problems == 0) {
        kprintf("fsck: clean\n");
        return 0;
    }
    kprintf("fsck: %u problem(s)\n", g_problems);
    return (int)g_problems;
}
