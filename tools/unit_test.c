/* unit_test.c — 主机侧单元测试（不需要 QEMU）
 *
 * 端到端回归很贵（一轮几分钟），而且失败时只能看到一个屏幕。所以把三类"纯函数"
 * 拎出来在主机上直接测：
 *
 *   1. path_join()      —— 相对路径折叠（'.'/'..'、重复斜杠、容量）
 *   2. pe_parse()       —— PE32 头解析与校验（合法 + 各种畸形）
 *   3. name.c 里的三样 —— 8.3 派生判定、LFN 校验和、LFN 条目编码（带往返解码）
 *
 * 这些都是"算错了不会崩、只会悄悄错"的代码，最值得用便宜的手段覆盖。
 * 由 make 的 unit 目标编译并运行，失败即构建失败。
 */
/* 刻意**不**包含主机头文件：内核的 types.h 把 size_t 定义成 32 位，和主机
 * libc 的 size_t 冲突。这里只自己声明一个 printf，其余用内核自己的实现
 * （kernel/lib/string.c 一起链进来）。 */
extern int printf(const char *format, ...);

#include "fs_internal.h"
#include "userlib.h"
#include "format.h"
#include "alloc.h"
#include "loader.h"
#include "syscall.h"
#include "path.h"

/* runtime64.c 提供的编译器辅助符号（不属于 libc 公开头文件，单测直接声明）。 */
extern uint64_t __udivmoddi4(uint64_t num, uint64_t den, uint64_t *rem);
extern uint64_t __udivdi3(uint64_t num, uint64_t den);
extern uint64_t __umoddi3(uint64_t num, uint64_t den);
extern int64_t __divdi3(int64_t num, int64_t den);
extern int64_t __moddi3(int64_t num, int64_t den);
extern double __floatdidf(int64_t value);
extern double __floatundidf(uint64_t value);
extern float __floatdisf(int64_t value);
extern float __floatundisf(uint64_t value);
extern int64_t __fixdfdi(double value);
extern uint64_t __fixunsdfdi(double value);
extern int64_t __fixsfdi(float value);
extern uint64_t __fixunssfdi(float value);

static int failures;
static int checks;

static void check(int condition, const char *what)
{
    checks++;
    if (!condition) {
        printf("FAIL  %s\n", what);
        failures++;
    }
}

/* ---------------------------------------------------------------- path */

static void expect_path(const char *cwd, const char *input, const char *want,
                        const char *what)
{
    char out[FS_PATH_MAX];
    int status = path_join(cwd, input, out, sizeof(out));

    checks++;
    if (status != 0 || strcmp(out, want) != 0) {
        printf("FAIL  path_join: %s  (\"%s\" + \"%s\" -> \"%s\", want \"%s\", status %d)\n",
               what, cwd, input, out, want, status);
        failures++;
    }
}

static void test_path(void)
{
    expect_path("/", "docs", "/docs", "relative at root");
    expect_path("/docs", "notes.txt", "/docs/notes.txt", "relative in subdir");
    expect_path("/", "/a/b", "/a/b", "absolute");
    expect_path("/a/b", "..", "/a", "parent");
    expect_path("/a", "..", "/", "parent at root");
    expect_path("/", "..", "/", "parent above root stays");
    expect_path("/a/b", "../c", "/a/c", "sibling");
    expect_path("/a/b", "./d", "/a/b/d", "dot segment");
    expect_path("/", ".", "/", "single dot");
    expect_path("/", "//a///b//", "/a/b", "empty segments");
    expect_path("/docs", "A_LONG~1.TXT", "/docs/A_LONG~1.TXT", "8.3 alias");

    char out[FS_PATH_MAX];
    check(path_join("/", "", out, sizeof(out)) != 0, "empty input rejected");

    char small[4];
    check(path_join("/", "abcdef", small, sizeof(small)) != 0, "capacity enforced");

    check(path_join("/", "a", out, sizeof(out)) == 0 && out[0] == '/',
          "result always absolute");
}

/* ---------------------------------------------------------------- PE */

/* 手工构造一个合法的 PE32 头（字段位置与 ld 的输出一致） */
static void build_pe(uint8_t *buf, uint32_t size)
{
    memset(buf, 0, size);

    buf[0] = 'M';
    buf[1] = 'Z';
    uint32_t lfanew = 0x40;
    memcpy(buf + 0x3C, &lfanew, 4);

    uint8_t *pe = buf + lfanew;
    memcpy(pe, "PE\0\0", 4);

    uint16_t machine = 0x014C;
    uint16_t nsec = 1;
    uint16_t optsz = 0x00E0;
    uint16_t chars = 0x0102;
    memcpy(pe + 4, &machine, 2);
    memcpy(pe + 6, &nsec, 2);
    memcpy(pe + 20, &optsz, 2);
    memcpy(pe + 22, &chars, 2);

    uint8_t *opt = pe + 24;
    uint16_t magic = 0x010B;
    uint32_t entry_rva = 0x1000;
    uint32_t image_base = 0x00400000u;
    uint32_t size_image = 0x2000;
    memcpy(opt + 0, &magic, 2);
    memcpy(opt + 16, &entry_rva, 4);
    memcpy(opt + 28, &image_base, 4);
    memcpy(opt + 56, &size_image, 4);

    uint8_t *section = opt + optsz;
    memcpy(section, ".text\0\0\0", 8);
    uint32_t vsize = 0x100;
    uint32_t va = 0x1000;
    uint32_t rsize = 0x200;
    uint32_t rptr = 0x400;
    memcpy(section + 8, &vsize, 4);
    memcpy(section + 12, &va, 4);
    memcpy(section + 16, &rsize, 4);
    memcpy(section + 20, &rptr, 4);
}

static void test_pe(void)
{
    uint8_t buf[1024];
    pe_info_t info;

    build_pe(buf, sizeof(buf));
    check(pe_parse(buf, sizeof(buf), 0x600, &info) == 0, "valid PE accepted");
    check(info.entry == 0x00401000u, "entry == ImageBase + RVA");
    check(info.image_size == 0x2000u, "SizeOfImage");
    check(info.section_count == 1, "section count");

    /* 逐项破坏，每次只改一个字段 */
    uint8_t bad[1024];

    memcpy(bad, buf, sizeof(bad));
    bad[0] = 'X';
    check(pe_parse(bad, sizeof(bad), 0x600, &info) != 0, "no MZ rejected");

    memcpy(bad, buf, sizeof(bad));
    uint16_t m64 = 0x8664;
    memcpy(bad + 0x40 + 4, &m64, 2);
    check(pe_parse(bad, sizeof(bad), 0x600, &info) != 0, "non-i386 machine rejected");

    memcpy(bad, buf, sizeof(bad));
    uint32_t wrong_base = 0x00401000u;
    memcpy(bad + 0x40 + 24 + 28, &wrong_base, 4);
    check(pe_parse(bad, sizeof(bad), 0x600, &info) != 0, "wrong ImageBase rejected");

    memcpy(bad, buf, sizeof(bad));
    uint32_t huge = 0x00900000u;
    memcpy(bad + 0x40 + 24 + 56, &huge, 4);
    check(pe_parse(bad, sizeof(bad), 0x600, &info) != 0, "oversized image rejected");

    memcpy(bad, buf, sizeof(bad));
    uint32_t far_entry = 0x4000;
    memcpy(bad + 0x40 + 24 + 16, &far_entry, 4);
    check(pe_parse(bad, sizeof(bad), 0x600, &info) != 0, "entry outside image rejected");

    memcpy(bad, buf, sizeof(bad));
    uint32_t va_bad = 0x2000;
    memcpy(bad + 0x40 + 24 + 0xE0 + 12, &va_bad, 4);
    check(pe_parse(bad, sizeof(bad), 0x600, &info) != 0, "section outside image rejected");

    memcpy(bad, buf, sizeof(bad));
    uint32_t rptr_bad = 0x500;
    memcpy(bad + 0x40 + 24 + 0xE0 + 20, &rptr_bad, 4);
    check(pe_parse(bad, sizeof(bad), 0x600, &info) != 0, "section data past EOF rejected");

    memcpy(bad, buf, sizeof(bad));
    uint32_t rsize_bad = 0x100;
    memcpy(bad + 0x40 + 24 + 0xE0 + 16, &rsize_bad, 4);
    memcpy(bad + 0x40 + 24 + 0xE0 + 20, &rsize_bad, 4);
    check(pe_parse(bad, sizeof(bad), 0x600, &info) == 0, "smaller section still accepted");

    check(pe_parse(buf, 0x100, 0x600, &info) != 0, "truncated header rejected");
    check(pe_parse(buf, sizeof(buf), 0x10, &info) != 0, "file shorter than section rejected");
}

/* ---------------------------------------------------------------- 名字 */

/* FAT 规范里的校验和：11 字节逐字节右循环累加 */
static uint8_t reference_checksum(const uint8_t name11[11])
{
    uint8_t sum = 0;

    for (int i = 0; i < 11; i++) {
        sum = (uint8_t)(((sum & 1) << 7) + (sum >> 1) + name11[i]);
    }
    return sum;
}

static void test_names(void)
{
    /* 8.3 判定 */
    check(is_plain_83("HELLO.TXT") == 1, "HELLO.TXT is plain 8.3");
    check(is_plain_83("hello.txt") == 0, "lowercase needs LFN");
    check(is_plain_83("A B.TXT") == 0, "space needs LFN");
    check(is_plain_83("TOOLONGNAME.TXT") == 0, "long base needs LFN");

    /* 校验和：与按规范独立实现的版本比对 */
    static const uint8_t short11[11] = { 'H','E','L','L','O',' ',' ',' ','T','X','T' };
    check(name_checksum(short11) == reference_checksum(short11),
          "checksum matches the FAT spec");
    static const uint8_t other11[11] = { 'N','O','T','E','S',' ',' ',' ','T','X','T' };
    check(name_checksum(other11) == reference_checksum(other11),
          "checksum matches on a second name");

    /* LFN 编码：条目数、LAST 标记、属性、校验和、往返解码 */
    const char *name = "a long file name.txt";     /* 20 字符 -> 2 条 */
    uint8_t entries[(LFN_MAX_ENTRIES + 1) * DIR_ENTRY_SIZE];
    int chunks = build_lfn_entries(name, short11, entries);

    check(chunks == 2, "two LFN chunks for a 20-char name");
    check((entries[0] & 0x3F) == 2 && (entries[0] & 0x40) != 0,
          "first stored chunk is LAST|2");
    check((entries[DIR_ENTRY_SIZE] & 0x3F) == 1 &&
          (entries[DIR_ENTRY_SIZE] & 0x40) == 0, "second stored chunk is 1");
    check(entries[11] == ATTR_LFN, "LFN attribute 0x0F");
    check(entries[12] == 0 && entries[26] == 0 && entries[27] == 0,
          "LFN reserved fields are zero");
    check(entries[13] == reference_checksum(short11), "LFN carries the checksum");

    /* 把两条 LFN 解回字符串（FAT 里 LFN 是倒着放的） */
    char decoded[64];
    int at = 0;
    for (int chunk = chunks - 1; chunk >= 0; chunk--) {
        const uint8_t *entry = entries + chunk * DIR_ENTRY_SIZE;
        /* FAT 规定每条 LFN 放 13 个 UTF-16 码元，位置是固定的 */
        static const int offsets[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
        for (int i = 0; i < 13; i++) {
            uint16_t code = (uint16_t)(entry[offsets[i]] |
                                       (entry[offsets[i] + 1] << 8));
            if (code == 0 || code == 0xFFFF) {
                continue;
            }
            if (at < (int)sizeof(decoded) - 1) {
                decoded[at++] = (char)code;
            }
        }
    }
    decoded[at] = '\0';
    check(strcmp(decoded, name) == 0, "LFN round-trips to the original name");
}

/* name.c 里 make_short_name() 会扫目录查重，那部分在主机上没法跑；
 * 它引用的三个符号给个空实现，让链接过得去（这些路径不在测试范围内）。 */
void dir_iter_begin(dir_iter_t *iter, uint32_t first_cluster)
{
    (void)first_cluster;
    memset(iter, 0, sizeof(*iter));
}

int dir_iter_next(dir_iter_t *iter, dir_entry_t *out)
{
    (void)iter;
    (void)out;
    return -1;
}

int is_dot_entry(const dir_entry_t *entry)
{
    (void)entry;
    return 0;
}


/* ---------------------------------------------------------------- userlib */

static void test_string_lib(void)
{
    char buffer[16];

    strcpy(buffer, "abc");
    strcat(buffer, "def");
    check(strcmp(buffer, "abcdef") == 0, "strcat appends");
    strncat(buffer, "XYZW", 2);
    check(strcmp(buffer, "abcdefXY") == 0, "strncat honours the limit");

    memset(buffer, 'x', sizeof(buffer));
    strncpy(buffer, "ab", 4);
    check(buffer[0] == 'a' && buffer[1] == 'b' && buffer[2] == 0 && buffer[3] == 0,
          "strncpy zero-pads");
    check(strnlen("abcdef", 3) == 3 && strnlen("ab", 8) == 2, "strnlen clamps");

    check(strchr("hello", 'l') != NULL && *strchr("hello", 'l') == 'l', "strchr finds");
    check(strchr("hello", 'z') == NULL, "strchr returns NULL");
    check(strrchr("hello", 'l') != NULL && *strrchr("hello", 'l') == 'l', "strrchr finds");
    check(strrchr("hello", 'l') - "hello" == 3, "strrchr returns the last one");

    check(strstr("hello world", "world") != NULL, "strstr finds");
    check(strstr("hello world", "zzz") == NULL, "strstr returns NULL");
    check(strstr("hello", "") == strstr("hello", ""), "strstr with empty needle");

    char text[] = "a,b,,c";
    check(strcmp(strtok(text, ","), "a") == 0, "strtok first");
    check(strcmp(strtok(NULL, ","), "b") == 0, "strtok second");
    check(strcmp(strtok(NULL, ","), "c") == 0, "strtok skips empty fields");
    check(strtok(NULL, ",") == NULL, "strtok ends");

    check(strcasecmp("AbC", "aBc") == 0, "strcasecmp ignores case");
    check(strcasecmp("abc", "abd") < 0, "strcasecmp orders");
    check(strncasecmp("ABCx", "abcY", 3) == 0, "strncasecmp honours the limit");

    /* 补齐的 string 函数 */
    char overlap[8] = "abcd";
    memmove(overlap + 1, overlap, 4);
    check(strncmp(overlap, "aabc", 4) == 0, "memmove handles overlap");
    check(memchr("hello", 'l', 5) == strchr("hello", 'l'), "memchr finds");
    check(memchr("hello", 'z', 5) == NULL, "memchr returns NULL");
    check(memchr("hello", 'l', 2) == NULL, "memchr honours the limit");
    check(strpbrk("hello", "aeiou") != NULL && *strpbrk("hello", "aeiou") == 'e',
          "strpbrk finds");
    check(strpbrk("xyz", "aeiou") == NULL, "strpbrk returns NULL");
    check(strspn("aeiouxyz", "aeiou") == 5, "strspn counts the initial run");
    check(strcspn("hello", "aeiou") == 1, "strcspn stops at the first reject");

    char token_text[] = "a,,b;c";
    char *saved = NULL;
    check(strcmp(strtok_r(token_text, ",;", &saved), "a") == 0 && saved != NULL,
          "strtok_r first");
    check(strcmp(strtok_r(NULL, ",;", &saved), "b") == 0, "strtok_r second");
    check(strcmp(strtok_r(NULL, ",;", &saved), "c") == 0, "strtok_r third");
    check(strtok_r(NULL, ",;", &saved) == NULL, "strtok_r ends");
}

static void test_ctype_lib(void)
{
    check(isdigit('7') && !isdigit('a'), "isdigit");
    check(isspace(' ') && isspace('\t') && isspace('\n') && !isspace('x'), "isspace");
    check(isalpha('z') && isalpha('Q') && !isalpha('1'), "isalpha");
    check(isalnum('7') && isalnum('q') && !isalnum('-'), "isalnum");
    check(isxdigit('f') && isxdigit('A') && !isxdigit('g'), "isxdigit");
    check(toupper('q') == 'Q' && toupper('Q') == 'Q', "toupper");
    check(tolower('Q') == 'q' && tolower('q') == 'q', "tolower");
    check(isprint(' ') && !isprint('\n'), "isprint");

    check(iscntrl('\n') && !iscntrl(' '), "iscntrl");
    check(isgraph('!') && !isgraph(' '), "isgraph");
    check(isblank(' ') && isblank('\t') && !isblank('\n'), "isblank");
    check(isascii(127) && !isascii(128), "isascii");
    check(toascii(0x141) == 0x41, "toascii masks the high bit");
}

static int compare_ints(const void *a, const void *b)
{
    int left = *(const int *)a;
    int right = *(const int *)b;

    return (left > right) - (left < right);
}

static void test_stdlib_lib(void)
{
    char *end = NULL;

    check(atoi("42") == 42, "atoi");
    check(atoi(" -7") == -7, "atoi skips space and sign");
    check(atoi("abc") == 0, "atoi on garbage is 0");

    check(strtol("0x1F", NULL, 0) == 31, "strtol auto-detects hex");
    check(strtol("010", NULL, 0) == 8, "strtol auto-detects octal");
    check(strtol("101", NULL, 2) == 5, "strtol with an explicit base");
    check(strtol("12abc", &end, 10) == 12 && *end == 'a', "strtol stops at the first junk");
    errno = 0;
    end = (char *)"10";
    check(strtol("10", &end, 1) == 0 && *end == '1' && errno == EINVAL,
          "strtol rejects invalid base 1");
    errno = 0;
    check(strtoul("10", &end, 37) == 0 && *end == '1' && errno == EINVAL,
          "strtoul rejects invalid base 37");
    errno = 0;
    check(strtol("999999999", &end, 10) == 999999999L && *end == '\0' && errno == 0,
          "strtol nine-digit decimal fits");
    errno = 0;
    check(strtol("9999999999", &end, 10) == LONG_MAX && *end == '\0' && errno == ERANGE,
          "strtol decimal overflow clamps and consumes all digits");
    errno = 0;
    check(strtol("-9999999999xyz", &end, 10) == LONG_MIN && *end == 'x' && errno == ERANGE,
          "strtol negative overflow clamps with reliable endptr");
    errno = 0;
    check(strtol("2147483647", NULL, 10) == LONG_MAX && errno == 0,
          "strtol accepts LONG_MAX");
    errno = 0;
    check(strtol("-2147483648", NULL, 10) == LONG_MIN && errno == 0,
          "strtol accepts LONG_MIN");
    errno = 0;
    check(strtol("0x", &end, 0) == 0 && *end == 'x' && errno == 0,
          "strtol lone 0x prefix stops after 0");
    errno = 0;
    check(atoi("9999999999") == INT_MAX && errno == ERANGE,
          "atoi overflow clamps and sets ERANGE");
    errno = 0;
    check(atoi("-9999999999") == INT_MIN && errno == ERANGE,
          "atoi negative overflow clamps and sets ERANGE");
    errno = 0;
    check(strtoul("ff", NULL, 16) == 255 && errno == 0, "strtoul");
    errno = 0;
    check(strtoul("4294967296", &end, 10) == ULONG_MAX && *end == '\0' && errno == ERANGE,
          "strtoul overflow clamps and sets ERANGE");

    check(abs(-5) == 5 && abs(5) == 5, "abs");
    check(abs(INT_MIN) == INT_MIN, "abs(INT_MIN) wraps without UB");
    check(labs(LONG_MIN) == LONG_MIN, "labs(LONG_MIN) wraps without UB");

    srand(1);
    int first_random = rand();
    int second_random = rand();
    check(first_random >= 0 && first_random <= RAND_MAX, "rand stays in range");
    srand(1);
    check(rand() == first_random && rand() == second_random,
          "srand reseeds deterministically");
    srand(2);
    check(rand() != first_random, "a different seed gives a different stream");

    int values[7] = { 5, 3, 9, 1, 7, 2, 8 };
    qsort(values, 7, sizeof(int), compare_ints);
    int sorted = 1;
    for (int i = 1; i < 7; i++) {
        if (values[i - 1] > values[i]) {
            sorted = 0;
        }
    }
    check(sorted, "qsort sorts");
    check(values[0] == 1 && values[6] == 9, "qsort endpoints");

    int key = 7;
    check(bsearch(&key, values, 7, sizeof(int), compare_ints) != NULL, "bsearch finds");
    key = 4;
    check(bsearch(&key, values, 7, sizeof(int), compare_ints) == NULL, "bsearch misses");
}


static void test_format_lib(void)
{
    char buffer[64];
    int written;

    written = snprintf(buffer, sizeof(buffer), "%d/%u/%x", -7, 300u, 0xbeefu);
    check(strcmp(buffer, "-7/300/beef") == 0, "snprintf basic conversions");
    check(written == 11, "snprintf returns the byte count");

    snprintf(buffer, sizeof(buffer), "%05d", 42);
    check(strcmp(buffer, "00042") == 0, "zero padding");
    snprintf(buffer, sizeof(buffer), "%05d", -42);
    check(strcmp(buffer, "-0042") == 0, "zero padding keeps the sign in front");

    snprintf(buffer, sizeof(buffer), "%-5s|", "ab");
    check(strcmp(buffer, "ab   |") == 0, "left aligned string");
    snprintf(buffer, sizeof(buffer), "%5s|", "ab");
    check(strcmp(buffer, "   ab|") == 0, "right aligned string");

    snprintf(buffer, sizeof(buffer), "%s", (char *)0);
    check(strcmp(buffer, "(null)") == 0, "NULL string");

    snprintf(buffer, sizeof(buffer), "%c%c", 'o', 'k');
    check(strcmp(buffer, "ok") == 0, "characters");

    snprintf(buffer, sizeof(buffer), "%lx", 0x12345678ul);
    check(strcmp(buffer, "12345678") == 0, "long hex");

    snprintf(buffer, sizeof(buffer), "%p", (void *)0x1234);
    check(strcmp(buffer, "0x00001234") == 0, "pointer format");

    snprintf(buffer, sizeof(buffer), "100%% sure");
    check(strcmp(buffer, "100% sure") == 0, "literal percent");

    /* 截断：只写 capacity-1 个字符，返回值仍是本应写的字节数 */
    written = snprintf(buffer, 4, "%s", "abcdef");
    check(strcmp(buffer, "abc") == 0, "snprintf truncates to capacity-1");
    check(written == 6, "snprintf reports the untruncated length");

    /* capacity 为 0 时一个字节都不写 */
    char sentinel[2] = { 'X', 'Y' };
    written = snprintf(sentinel, 0, "%d", 12345);
    check(written == 5 && sentinel[0] == 'X', "capacity 0 writes nothing");

    written = sprintf(buffer, "%s-%d", "id", 7);
    check(strcmp(buffer, "id-7") == 0 && written == 4, "sprintf");
}


/* ---------------------------------------------------------------- errno */

static void test_errors_lib(void)
{
    /* 用户侧的镜像必须和内核头文件里的数值一致：内核改了数值忘了同步，这里就红 */
    check(ULIB_ERR_NOT_FOUND == FS_ERR_NOT_FOUND, "ULIB_ERR_NOT_FOUND mirrors the kernel");
    check(ULIB_ERR_IS_DIR == FS_ERR_IS_DIR, "ULIB_ERR_IS_DIR mirrors the kernel");
    check(ULIB_ERR_NO_SPACE == FS_ERR_NO_SPACE, "ULIB_ERR_NO_SPACE mirrors the kernel");
    check(ULIB_ERR_IO == FS_ERR_IO, "ULIB_ERR_IO mirrors the kernel");
    check(ULIB_ERR_BAD_NAME == FS_ERR_BAD_NAME, "ULIB_ERR_BAD_NAME mirrors the kernel");
    check(ULIB_ERR_NOT_MOUNTED == FS_ERR_NOT_MOUNTED, "ULIB_ERR_NOT_MOUNTED mirrors the kernel");
    check(ULIB_ERR_ACCESS == FS_ERR_ACCESS, "ULIB_ERR_ACCESS mirrors the kernel");
    check(ULIB_ERR_EXISTS == FS_ERR_EXISTS, "ULIB_ERR_EXISTS mirrors the kernel");
    check(ULIB_ERR_NOT_EMPTY == FS_ERR_NOT_EMPTY, "ULIB_ERR_NOT_EMPTY mirrors the kernel");
    check(ULIB_ERR_NOT_DIR == FS_ERR_NOT_DIR, "ULIB_ERR_NOT_DIR mirrors the kernel");
    check(ULIB_ERR_READONLY_DIR == FS_ERR_READONLY_DIR, "ULIB_ERR_READONLY_DIR mirrors the kernel");
    check(ULIB_ERR_NO_FD == SYS_ERR_NO_FD, "ULIB_ERR_NO_FD mirrors the kernel");
    check(ULIB_ERR_FORMAT == PROG_ERR_FORMAT, "ULIB_ERR_FORMAT mirrors the kernel");

    check(strcmp(strerror(ULIB_ERR_NOT_FOUND), "no such file or directory") == 0,
          "strerror for a negative kernel code");
    check(strcmp(strerror(ENOENT), "no such file or directory") == 0,
          "strerror for standard positive errno");
    check(strcmp(strerror(9999), "unknown error") == 0,
          "strerror rejects bare numbers that are not standard errno");
    check(strcmp(strerror(ULIB_ERR_INVALID), "invalid system call") == 0,
          "system call errors have their own text");
    check(strcmp(strerror(ULIB_ERR_NO_SLOT), "resource temporarily unavailable") == 0,
          "process errors map to standard wording");
    check(strcmp(strerror(0), "success") == 0, "strerror(0)");
    check(strcmp(strerror(-9999), "unknown error") == 0, "strerror falls back");

    /* 负内核码 -> 正 errno 的完整对照表；反方向除 LOAD 的歧义外应往返 */
    {
        static const struct { int kernel; int standard; } pairs[] = {
            { ULIB_ERR_NOT_FOUND, ENOENT },
            { ULIB_ERR_IS_DIR, EISDIR },
            { ULIB_ERR_NO_SPACE, ENOSPC },
            { ULIB_ERR_IO, EIO },
            { ULIB_ERR_BAD_NAME, ENAMETOOLONG },
            { ULIB_ERR_NOT_MOUNTED, ENODEV },
            { ULIB_ERR_ACCESS, EACCES },
            { ULIB_ERR_EXISTS, EEXIST },
            { ULIB_ERR_NOT_EMPTY, ENOTEMPTY },
            { ULIB_ERR_NOT_DIR, ENOTDIR },
            { ULIB_ERR_READONLY_DIR, EROFS },
            { ULIB_ERR_INVALID, ENOSYS },
            { ULIB_ERR_FAULT, EFAULT },
            { ULIB_ERR_NO_FD, EMFILE },
            { ULIB_ERR_NO_SLOT, EAGAIN },
            { ULIB_ERR_NO_MEMORY, ENOMEM },
            { ULIB_ERR_PROC_NO_FD, EBADF },
            { ULIB_ERR_FORMAT, ENOEXEC },
            { ULIB_ERR_INVAL, EINVAL },
            { ULIB_ERR_RANGE, ERANGE },
            { ULIB_ERR_DOMAIN, EDOM },
        };
        size_t index;

        check(ENOENT > 0 && EINVAL > 0 && ENOSYS > 0 && EIO > 0,
              "standard errno macros are positive");
        check(ULIB_ERR_NOT_FOUND < 0 && ULIB_ERR_INVALID < 0,
              "kernel error mirrors stay negative");
        for (index = 0; index < sizeof(pairs) / sizeof(pairs[0]); index++) {
            check(ulib_errno_from_kernel(pairs[index].kernel) == pairs[index].standard,
                  "kernel code converts to standard errno");
            check(ulib_kernel_from_errno(pairs[index].standard) == pairs[index].kernel,
                  "standard errno converts back to kernel code");
        }
        check(ulib_errno_from_kernel(ULIB_ERR_LOAD) == ENOEXEC,
              "load failures map to ENOEXEC");
        check(ulib_errno_from_kernel(0) == 0 && ulib_errno_from_kernel(-9999) == 0,
              "unknown kernel codes map to 0");
        check(ulib_errno_from_kernel(ENOENT) == 0,
              "positive errno is not a kernel code");
        check(ulib_kernel_from_errno(EPERM) == 0 && ulib_kernel_from_errno(0) == 0,
              "errno without a kernel equivalent maps to 0");

        errno = 0;
        errno_set_kernel(ULIB_ERR_NOT_FOUND);
        check(errno == ENOENT, "errno_set_kernel stores positive errno");
        errno = 0;
        errno_set_kernel(0);
        check(errno == 0, "errno_set_kernel ignores success");
        errno = 0;
        errno_set_kernel(-9999);
        check(errno == EIO, "errno_set_kernel falls back to EIO");
    }

    check(CHAR_BIT == 8 && INT_MAX == 2147483647 && UINT_MAX == 4294967295u,
          "limits.h matches this ABI");
    check(PATH_MAX == FS_PATH_MAX && NAME_MAX == FS_NAME_MAX, "limits.h path caps");
    check(LLONG_MAX == 9223372036854775807LL && LLONG_MIN == -LLONG_MAX - 1,
          "limits.h long long caps");
    check(INT64_MAX == 9223372036854775807LL && UINT64_MAX == 18446744073709551615ULL,
          "stdint.h 64-bit caps");

    struct sample { int first; char second; };
    check(offsetof(struct sample, second) == sizeof(int), "offsetof");
}


/* ---------------------------------------------------------------- setjmp */

static void jump_away(jmp_buf env)
{
    longjmp(env, 5);
}

static void test_setjmp_lib(void)
{
    jmp_buf env;
    volatile int touched;
    int value;

    touched = 0;
    value = setjmp(env);
    if (value == 0) {
        touched = 1;
        longjmp(env, 7);
    }
    check(value == 7, "longjmp returns its value");
    check(touched == 1, "longjmp restores local state");

    value = setjmp(env);
    if (value == 0) {
        jump_away(env);
    }
    check(value == 5, "longjmp crosses a call boundary");

    value = setjmp(env);
    if (value == 0) {
        longjmp(env, 0);
    }
    check(value == 1, "longjmp(0) returns 1");
}


/* ---------------------------------------------------------------- runtime64 */

static void test_runtime64_lib(void)
{
    static const struct { uint64_t num; uint64_t den; } unsigned_cases[] = {
        { 0, 1 },
        { 100, 7 },
        { 0xFFFFFFFFFFFFFFFFULL, 1 },
        { 0xFFFFFFFFFFFFFFFFULL, 2 },
        { 0xFFFFFFFFFFFFFFFFULL, 0x100000000ULL },
        { 0xFFFFFFFFFFFFFFFFULL, 0xFFFFFFFFFFFFFFFFULL },
        { 0x123456789ABCDEF0ULL, 0x100000001ULL },
        { 0x8000000000000000ULL, 3 },
        { 0x8000000000000000ULL, 0x8000000000000000ULL },
    };
    static const struct { int64_t num; int64_t den; } signed_cases[] = {
        { 0, 1 },
        { -7, 2 },
        { 7, -2 },
        { -7, -2 },
        { -1000000000000LL, 1000000LL },
        { INT64_MAX, -7 },
        { INT64_MIN, 3 },
    };
    size_t index;

    for (index = 0; index < sizeof(unsigned_cases) / sizeof(unsigned_cases[0]); index++) {
        uint64_t num = unsigned_cases[index].num;
        uint64_t den = unsigned_cases[index].den;
        uint64_t quotient = __udivdi3(num, den);
        uint64_t remainder = __umoddi3(num, den);
        uint64_t wanted_remainder = 0;
        uint64_t both = __udivmoddi4(num, den, &wanted_remainder);

        check(quotient == (num / den) && remainder == (num % den),
              "unsigned 64-bit div/mod");
        check(both == quotient && wanted_remainder == remainder,
              "__udivmoddi4 returns quotient and remainder");
    }

    for (index = 0; index < sizeof(signed_cases) / sizeof(signed_cases[0]); index++) {
        int64_t num = signed_cases[index].num;
        int64_t den = signed_cases[index].den;

        check(__divdi3(num, den) == (num / den) && __moddi3(num, den) == (num % den),
              "signed 64-bit div/mod truncates toward zero");
    }

    check(__floatdidf(-1234567890123LL) == (double)-1234567890123LL,
          "int64 to double");
    check(__floatundidf(UINT64_MAX) == (double)UINT64_MAX,
          "uint64 to double");
    check(__fixdfdi(-123.75) == -123, "double to int64 truncates");
    check(__fixunsdfdi(4000000000.0) == 4000000000ULL,
          "double to uint64");
    check(__floatdisf(16777216) == (float)16777216, "int64 to float");
    check(__floatundisf(UINT64_MAX) == (float)UINT64_MAX, "uint64 to float");
    check(__fixsfdi(-7.5f) == -7, "float to int64 truncates");
    check(__fixunssfdi(4000000000.0f) == 4000000000ULL, "float to uint64");
}


/* ---------------------------------------------------------------- alloc */

static void test_alloc_lib(void)
{
    /* 恰好装下三个 64 字节块、一点不剩：192 + 3 个块头。
     * 用 sizeof(alloc_block_t) 算而不是写死 240 —— 主机是 64 位，块头 24 字节，
     * 目标机是 32 位、块头 16 字节，写死的话两边只有一边能过。 */
    static uint8_t arena[192 + 3 * sizeof(alloc_block_t)];
    allocator_t heap;

    alloc_init(&heap, arena, sizeof(arena));

    void *a = alloc_alloc(&heap, 64);
    void *b = alloc_alloc(&heap, 64);
    void *c = alloc_alloc(&heap, 64);
    check(a != NULL && b != NULL && c != NULL, "three allocations succeed");
    check(((uint8_t *)a - arena) % ALLOC_ALIGN == 0, "payload is aligned");
    check(a != b && b != c && a != c, "distinct blocks");
    check(alloc_alloc(&heap, 8) == NULL, "the arena is full");

    /* 只放掉两边：中间还占着，100 字节的请求必须失败（两个洞各只有 64） */
    check(alloc_free(&heap, a) == 1 && alloc_free(&heap, c) == 1, "free the sides");
    check(alloc_alloc(&heap, 100) == NULL, "two lone holes are not one big block");

    /* 再放掉中间那块：三块相邻，应该合并成整块，200 字节才拿得到 */
    check(alloc_free(&heap, b) == 1, "free the middle block");
    void *big = alloc_alloc(&heap, 200);
    check(big != NULL, "coalescing makes the room");
    check(alloc_free(&heap, big) == 1, "free the big block");

    check(alloc_free(&heap, big) == 0, "double free is rejected");

    int local = 0;
    check(alloc_free(&heap, &local) == 0, "a foreign pointer is rejected");

    /* 统计口径 */
    static uint8_t arena2[512];
    allocator_t second;
    alloc_init(&second, arena2, sizeof(arena2));
    void *p = alloc_alloc(&second, 128);
    check(p != NULL && alloc_used_bytes(&second) >= 128, "used bytes are counted");
    size_t reported = 0;
    check(alloc_size(&second, p, &reported) == 1 && reported == 128,
          "alloc_size reports the payload");
    size_t free_before = alloc_free_bytes(&second);
    alloc_free(&second, p);
    check(alloc_free_bytes(&second) > free_before, "freeing returns bytes");

    /* 追加一段紧邻的内存 */
    static uint8_t growth[512];
    allocator_t growing;
    alloc_init(&growing, growth, 256);
    check(alloc_expand(&growing, growth + 256, 256) == 1, "expand appends");
    check(alloc_expand(&growing, growth + 400, 100) == 0, "expand must be contiguous");
    check(alloc_alloc(&growing, 400) != NULL, "the expanded region is usable");
}

static void test_time_lib(void)
{
    struct tm *tm;
    time_t value;
    char buffer[64];
    struct tm broken;

    tm = gmtime((time_t *)&(time_t){0});
    check(tm != NULL && tm->tm_year == 70 && tm->tm_mon == 0 && tm->tm_mday == 1,
          "gmtime of the epoch");
    check(tm != NULL && tm->tm_wday == 4 && tm->tm_hour == 0, "the epoch was a Thursday");

    value = (time_t)951827696;   /* 2000-02-29 12:34:56 UTC */
    tm = gmtime(&value);
    check(tm != NULL && tm->tm_year == 100 && tm->tm_mon == 1 && tm->tm_mday == 29,
          "leap day in 2000");
    check(tm != NULL && tm->tm_hour == 12 && tm->tm_min == 34 && tm->tm_sec == 56,
          "gmtime carries the time of day");
    check(tm != NULL && tm->tm_yday == 59 && tm->tm_wday == 2, "leap day position");

    value = (time_t)2147483647;  /* 2038-01-19 03:14:07 UTC */
    tm = gmtime(&value);
    check(tm != NULL && tm->tm_year == 138 && tm->tm_mon == 0 && tm->tm_mday == 19,
          "the 2038 boundary fits");
    check(tm != NULL && tm->tm_hour == 3 && tm->tm_min == 14 && tm->tm_sec == 7,
          "the 2038 boundary time");

    value = (time_t)-1;
    check(gmtime(&value) == NULL, "gmtime rejects negative times");

    broken.tm_year = 100;
    broken.tm_mon = 1;
    broken.tm_mday = 29;
    broken.tm_hour = 12;
    broken.tm_min = 34;
    broken.tm_sec = 56;
    broken.tm_isdst = 0;
    check(mktime(&broken) == (time_t)951827696, "mktime inverts gmtime");
    check(broken.tm_wday == 2 && broken.tm_yday == 59, "mktime fills wday and yday");
    broken.tm_mon = 0;
    broken.tm_mday = 1;
    broken.tm_hour = 0;
    broken.tm_min = 0;
    broken.tm_sec = 0;
    broken.tm_year = 69;
    check(mktime(&broken) == (time_t)-1, "mktime refuses 1969");
    broken.tm_year = 201;   /* 2101 */
    check(mktime(&broken) == (time_t)-1, "mktime refuses 2101");

    check(difftime((time_t)10, (time_t)4) == (double)6, "difftime subtracts");
    check(strcmp(asctime(gmtime(&(time_t){0})), "Thu Jan  1 00:00:00 1970\n") == 0,
          "asctime formats the epoch");
    check(strcmp(ctime(&(time_t){0}), "Thu Jan  1 00:00:00 1970\n") == 0,
          "ctime formats the epoch");

    value = (time_t)951827696;
    tm = gmtime(&value);
    check(strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", tm) == 19 &&
              strcmp(buffer, "2000-02-29 12:34:56") == 0,
          "strftime formats a date");
    check(strftime(buffer, 4, "%Y-%m-%d", tm) == 0 && buffer[0] == '\0',
          "strftime reports a short buffer");
    check(strftime(buffer, sizeof(buffer), "100%%", tm) == 4 &&
              strcmp(buffer, "100%") == 0,
          "strftime escapes a percent");
    check(strftime(buffer, sizeof(buffer), "%j %p %Z", tm) == 10 &&
              strcmp(buffer, "060 PM UTC") == 0,
          "strftime day-of-year, am/pm, zone");
}

int main(void)
{
    test_path();
    test_pe();
    test_names();
    test_string_lib();
    test_ctype_lib();
    test_stdlib_lib();
    test_format_lib();
    test_errors_lib();
    test_setjmp_lib();
    test_runtime64_lib();
    test_alloc_lib();
    test_time_lib();

    if (failures != 0) {
        printf("unit: %d of %d checks FAILED\n", failures, checks);
        return 1;
    }
    printf("unit: %d checks passed\n", checks);
    return 0;
}
