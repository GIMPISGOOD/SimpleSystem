/* name.c — 8.3 短名派生与 LFN 编解码
 *
 * 这里的每一行都在跟"名字"打交道，不碰扇区和槽位：
 *   - 短名派生：长名 -> 合法的 8.3 候选 -> 查重后加 ~N 后缀（Windows 规则）；
 *   - LFN 编码：把名字切成 13 字符一段，倒序写进属性 0x0F 的伪条目；
 *   - LFN 解码：从原始 32 字节条目还原名字，校验和不匹配就退回短名。
 *
 * 名字上限是 255 个字符（FAT 规范里 LFN 的硬上限），也就是最多 20 个 LFN
 * 条目；上限只出现在 FS_NAME_MAX 与 LFN_MAX_ENTRIES 两个地方，其余代码按
 * 长度算，不写死数字。
 */
#include "fs_internal.h"

/* LFN 条目里 13 个 UTF-16 码元的位置 */
static const uint8_t lfn_offsets[13] = {
    1, 3, 5, 7, 9,          /* name1：5 个 */
    14, 16, 18, 20, 22, 24, /* name2：6 个 */
    28, 30                  /* name3：2 个 */
};

/* LFN 目录项用短名的这 11 个字节算校验和，对不上就不认这个长名 */
uint8_t name_checksum(const uint8_t name11[11])
{
    uint8_t sum = 0;

    for (int i = 0; i < 11; i++) {
        sum = (uint8_t)(((sum & 1) << 7) + (sum >> 1) + name11[i]);
    }
    return sum;
}

/* 把 8.3 的 11 字节原始名转成 "NAME.EXT" */
void name_short_to_text(const fat_dirent_t *entry, char out[13])
{
    int length = 0;

    for (int i = 0; i < 8 && entry->name[i] != ' '; i++) {
        out[length++] = (char)entry->name[i];
    }
    if (entry->ext[0] != ' ') {
        out[length++] = '.';
        for (int i = 0; i < 3 && entry->ext[i] != ' '; i++) {
            out[length++] = (char)entry->ext[i];
        }
    }
    out[length] = '\0';
}

static int char_is_short_name_ok(char c)
{
    if (c >= 'A' && c <= 'Z') return 1;
    if (c >= '0' && c <= '9') return 1;
    if (c == '$' || c == '%' || c == '\'' || c == '-' || c == '_'
        || c == '@' || c == '~' || c == '`' || c == '!' || c == '#'
        || c == '(' || c == ')' || c == '{' || c == '}' || c == '^'
        || c == '&') {
        return 1;
    }
    return 0;
}

static char to_upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - ('a' - 'A')) : c;
}

/* 把长名拆成 8.3 的基名/扩展名候选（全部转大写、非法字符换成 '_'） */
static void split_83(const char *name, char base[9], char ext[4])
{
    int base_len = 0;
    int ext_len = 0;
    int dot = -1;

    for (int i = 0; name[i] != '\0'; i++) {
        if (name[i] == '.') {
            dot = i;
        }
    }
    for (int i = 0; name[i] != '\0'; i++) {
        char c = to_upper(name[i]);
        if (i == dot) {
            continue;
        }
        if (dot >= 0 && i > dot) {
            if (ext_len < 3) {
                ext[ext_len++] = char_is_short_name_ok(c) ? c : '_';
            }
        } else if (base_len < 8) {
            base[base_len++] = char_is_short_name_ok(c) ? c : '_';
        }
    }
    base[base_len] = '\0';
    ext[ext_len] = '\0';
    if (base_len == 0) {
        base[base_len++] = '_';
        base[base_len] = '\0';
    }
}

/* 该名字本身是否就是一个合法的、无需 LFN 的 8.3 短名 */
int is_plain_83(const char *name)
{
    int base_len = 0;
    int ext_len = 0;
    int seen_dot = 0;

    for (int i = 0; name[i] != '\0'; i++) {
        char c = name[i];
        if (c == '.') {
            if (seen_dot) return 0;
            seen_dot = 1;
            continue;
        }
        if (!char_is_short_name_ok(c)) {   /* 小写、空格等都需要 LFN */
            return 0;
        }
        if (seen_dot) {
            if (++ext_len > 3) return 0;
        } else {
            if (++base_len > 8) return 0;
        }
    }
    return base_len > 0;
}

static void pack_83(const char *base, const char *ext, uint8_t out[11])
{
    memset(out, ' ', 11);
    for (int i = 0; base[i] != '\0' && i < 8; i++) {
        out[i] = (uint8_t)base[i];
    }
    for (int i = 0; ext[i] != '\0' && i < 3; i++) {
        out[8 + i] = (uint8_t)ext[i];
    }
}

static int short_name_taken(uint32_t dir_cluster, const uint8_t candidate[11])
{
    dir_iter_t iter;
    dir_entry_t entry;

    dir_iter_begin(&iter, dir_cluster);
    while (dir_iter_next(&iter, &entry)) {
        if (is_dot_entry(&entry) || (entry.attr & FS_ATTR_VOLUME)) {
            continue;
        }
        if (memcmp(entry.short11, candidate, 11) == 0) {
            return 1;
        }
    }
    return 0;
}

/* 为长名生成一个不冲突的 8.3 短名（Windows 的 NAME~1.TXT 规则） */
int make_short_name(uint32_t dir_cluster, const char *name, uint8_t out[11])
{
    char base[9];
    char ext[4];
    char candidate[9];

    if (is_plain_83(name)) {
        split_83(name, base, ext);
        pack_83(base, ext, out);
        if (!short_name_taken(dir_cluster, out)) {
            return FS_OK;
        }
    }

    if (strlen(name) == 0) {
        return FS_ERR_BAD_NAME;
    }
    split_83(name, base, ext);

    for (int number = 1; number <= 99; number++) {
        int digits = (number < 10) ? 1 : 2;
        int prefix = 8 - 1 - digits;
        int length = 0;

        for (int i = 0; i < prefix && base[i] != '\0'; i++) {
            candidate[length++] = base[i];
        }
        while (length < prefix) {
            candidate[length++] = '_';
        }
        candidate[length++] = '~';
        if (digits == 2) {
            candidate[length++] = (char)('0' + number / 10);
        }
        candidate[length++] = (char)('0' + number % 10);
        candidate[length] = '\0';

        pack_83(candidate, ext, out);
        if (!short_name_taken(dir_cluster, out)) {
            return FS_OK;
        }
    }
    return FS_ERR_NO_SPACE;
}

/* 生成 count 个 LFN 条目，紧密排列在短名条目之前 */
int build_lfn_entries(const char *name, const uint8_t short11[11], uint8_t *out)
{
    int length = (int)strlen(name);
    int chunks = (length + 12) / 13;
    uint8_t checksum = name_checksum(short11);

    if (chunks <= 0 || chunks > LFN_MAX_ENTRIES) {
        return -1;
    }

    for (int ordinal = chunks; ordinal >= 1; ordinal--) {
        uint8_t *entry = out + (uint32_t)(chunks - ordinal) * DIR_ENTRY_SIZE;

        memset(entry, 0, DIR_ENTRY_SIZE);
        entry[0] = (uint8_t)(ordinal | ((ordinal == chunks) ? 0x40 : 0x00));
        entry[11] = ATTR_LFN;
        entry[12] = 0;
        entry[13] = checksum;

        for (int i = 0; i < 13; i++) {
            int position = (ordinal - 1) * 13 + i;
            uint16_t ch = (position < length) ? (uint16_t)(uint8_t)name[position] : 0;
            entry[lfn_offsets[i]] = (uint8_t)(ch & 0xFF);
            entry[lfn_offsets[i] + 1] = (uint8_t)(ch >> 8);
        }
    }
    return chunks;
}

/* 收集一条 LFN 条目里的 13 个码元（按序号放进 iter 的缓冲区） */
void name_collect_lfn(dir_iter_t *iter, const uint8_t *raw, uint32_t index)
{
    uint8_t ordinal = raw[0];

    if (ordinal & 0x40) {                       /* 序列的最高段：重新开始 */
        iter->lfn_count = 0;
        memset(iter->lfn_chars, 0, sizeof(iter->lfn_chars));
    }

    uint8_t number = ordinal & 0x3F;
    if (number == 0 || number > LFN_MAX_ENTRIES) {
        iter->lfn_count = 0;
        return;
    }

    for (int i = 0; i < 13; i++) {
        uint16_t ch = (uint16_t)(raw[lfn_offsets[i]] | (raw[lfn_offsets[i] + 1] << 8));
        uint32_t position = (uint32_t)(number - 1) * 13 + (uint32_t)i;
        if (position < sizeof(iter->lfn_chars)) {
            /* VGA 只画 ASCII；非 ASCII 码元统一显示为 '?' */
            iter->lfn_chars[position] = (ch < 0x80) ? (char)ch : '?';
        }
    }
    iter->lfn_checksum = raw[13];
    if (iter->lfn_count < LFN_MAX_ENTRIES) {
        iter->lfn_indices[iter->lfn_count++] = index;
    }
}

/* 把一条普通目录项转成 dir_entry_t，并合并紧邻的 LFN 名字 */
void name_build_entry(dir_iter_t *iter, const uint8_t *raw, uint32_t index, dir_entry_t *out)
{
    const fat_dirent_t *entry = (const fat_dirent_t *)raw;

    memset(out, 0, sizeof(*out));
    memcpy(out->short11, raw, 11);
    name_short_to_text(entry, out->short_name);
    out->attr = entry->attr;
    out->cluster = fs_dirent_cluster(entry);
    out->size = entry->size;
    out->short_index = index;

    if (iter->lfn_count > 0 && iter->lfn_checksum == name_checksum(raw)) {
        int length = 0;
        for (uint32_t i = 0; i < sizeof(iter->lfn_chars) && length < FS_NAME_MAX - 1; i++) {
            char c = iter->lfn_chars[i];
            if (c == '\0') {
                break;
            }
            out->name[length++] = c;
        }
        out->name[length] = '\0';
        out->lfn_count = iter->lfn_count;
        for (int i = 0; i < iter->lfn_count; i++) {
            out->lfn_indices[i] = iter->lfn_indices[i];
        }
    }
    if (out->name[0] == '\0') {
        fs_copy_text(out->name, out->short_name);  /* 没有有效 LFN，退回短名 */
    }
    iter->lfn_count = 0;
}
