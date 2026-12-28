/* PhantomCore M3-2c: PhoneInjection 资源表（resources.arsc）与二进制清单（AXML）防炸弹校验接口（纯 C17）。 */
#ifndef PC_PHONE_INJ_H
#define PC_PHONE_INJ_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 资源块类型常量（Android ResChunk_header） */
#define PC_RES_NULL_TYPE          0x0000u
#define PC_RES_STRING_POOL_TYPE   0x0001u
#define PC_RES_TABLE_TYPE         0x0002u
#define PC_RES_XML_TYPE           0x0003u
#define PC_RES_TABLE_PACKAGE_TYPE 0x0200u
#define PC_RES_STRING_POOL_UTF8   0x0100u

/* 解析防炸弹预算上限 */
#define PC_ARSC_MAX_BYTES    (32u * 1024u * 1024u)
#define PC_ARSC_MAX_PACKAGES 64u
#define PC_ARSC_MAX_STRINGS  262144u
#define PC_ARSC_MAX_STYLES   65536u
#define PC_ARSC_MAX_CHUNKS   1024u
#define PC_AXML_MAX_BYTES    (8u * 1024u * 1024u)
#define PC_AXML_MAX_CHUNKS   4096u /* PC_ALLOW:AXML 块数量上限，与页大小无关 */

/* 小端读取无符号 16/32 位整数 */
static inline uint16_t pc_pi_read_u16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t pc_pi_read_u32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* 校验 ResStringPool 块头、索引表与字符串/样式区边界（返回 0 合法，-1 非法） */
static inline int pc_pi_validate_string_pool(const uint8_t *chunk, uint32_t chdr, uint32_t csize) {
    if (!chunk || chdr < 28u || csize < chdr) return -1;
    uint32_t str_cnt = pc_pi_read_u32(chunk + 8u);
    uint32_t sty_cnt = pc_pi_read_u32(chunk + 12u);
    uint32_t str_start = pc_pi_read_u32(chunk + 20u);
    uint32_t sty_start = pc_pi_read_u32(chunk + 24u);
    if (str_cnt > PC_ARSC_MAX_STRINGS || sty_cnt > PC_ARSC_MAX_STYLES) return -1;
    uint64_t total_idx = (uint64_t)str_cnt + (uint64_t)sty_cnt;
    uint64_t idx_bytes = total_idx * 4ULL;
    uint64_t min_data = (uint64_t)chdr + idx_bytes;
    if (min_data > (uint64_t)csize) return -1;
    if (str_cnt > 0u && (str_start < min_data || str_start >= csize)) return -1;
    if (sty_cnt > 0u && (sty_start < min_data || sty_start > csize)) return -1;
    if (str_cnt > 0u && sty_cnt > 0u && sty_start < str_start) return -1;
    return 0;
}

/* 校验 resources.arsc 二进制结构（返回 0 合法，-1 畸形或超预算） */
static inline int pc_arsc_validate(const uint8_t *buf, size_t len) {
    if (!buf || len < 12u || len > PC_ARSC_MAX_BYTES) return -1;
    uint16_t type = pc_pi_read_u16(buf);
    uint16_t hdr_size = pc_pi_read_u16(buf + 2u);
    uint32_t total_size = pc_pi_read_u32(buf + 4u);
    uint32_t pkg_cnt = pc_pi_read_u32(buf + 8u);
    if (type != PC_RES_TABLE_TYPE) return -1;
    if (hdr_size < 12u || hdr_size > total_size) return -1;
    if ((size_t)total_size != len) return -1;
    if (pkg_cnt == 0u || pkg_cnt > PC_ARSC_MAX_PACKAGES) return -1;

    uint32_t off = hdr_size;
    uint32_t chunks = 0u;
    uint32_t pkg_seen = 0u;
    int saw_pool = 0;
    while (off < total_size) {
        if (chunks >= PC_ARSC_MAX_CHUNKS) return -1;
        if ((uint64_t)off + 8ULL > (uint64_t)total_size) return -1;
        uint16_t ctype = pc_pi_read_u16(buf + off);
        uint16_t chdr = pc_pi_read_u16(buf + off + 2u);
        uint32_t csize = pc_pi_read_u32(buf + off + 4u);
        if (chdr < 8u || csize < chdr || (uint64_t)off + (uint64_t)csize > (uint64_t)total_size) {
            return -1;
        }
        if (ctype == PC_RES_STRING_POOL_TYPE) {
            if (pc_pi_validate_string_pool(buf + off, chdr, csize) != 0) return -1;
            saw_pool = 1;
        } else if (ctype == PC_RES_TABLE_PACKAGE_TYPE) {
            if (chdr < 284u) return -1;
            pkg_seen++;
            if (pkg_seen > PC_ARSC_MAX_PACKAGES) return -1;
        }
        off += csize;
        chunks++;
    }
    if (off != total_size || !saw_pool || pkg_seen != pkg_cnt) return -1;
    return 0;
}

/* 从 UTF-8 字符串池条目匹配精确 token（返回 1 命中，0 未命中，-1 越界） */
static inline int pc_pi_match_utf8_entry(const uint8_t *pool, uint32_t pos, uint32_t limit,
                                         const char *token, size_t token_len) {
    if (pos >= limit) return -1;
    uint32_t p = pos;
    /* 跳过 UTF-16 长度编码（1 或 2 字节） */
    if (p >= limit) return -1;
    if ((pool[p] & 0x80u) != 0u) {
        if ((uint64_t)p + 2ULL > (uint64_t)limit) return -1;
        p += 2u;
    } else {
        p += 1u;
    }
    /* 读取 UTF-8 字节长度编码（1 或 2 字节） */
    if (p >= limit) return -1;
    uint32_t blen = 0u;
    if ((pool[p] & 0x80u) != 0u) {
        if ((uint64_t)p + 2ULL > (uint64_t)limit) return -1;
        blen = (((uint32_t)(pool[p] & 0x7Fu)) << 8) | (uint32_t)pool[p + 1u];
        p += 2u;
    } else {
        blen = (uint32_t)pool[p];
        p += 1u;
    }
    if ((uint64_t)p + (uint64_t)blen > (uint64_t)limit) return -1;
    if (blen == token_len && memcmp(pool + p, token, token_len) == 0) return 1;
    return 0;
}

/* 从 UTF-16LE 字符串池条目匹配精确 ASCII token（返回 1 命中，0 未命中，-1 越界） */
static inline int pc_pi_match_utf16_entry(const uint8_t *pool, uint32_t pos, uint32_t limit,
                                          const char *token, size_t token_len) {
    if ((uint64_t)pos + 2ULL > (uint64_t)limit) return -1;
    uint32_t p = pos;
    uint32_t u0 = (uint32_t)pc_pi_read_u16(pool + p);
    uint32_t ulen = 0u;
    if ((u0 & 0x8000u) != 0u) {
        if ((uint64_t)p + 4ULL > (uint64_t)limit) return -1;
        uint32_t u1 = (uint32_t)pc_pi_read_u16(pool + p + 2u);
        ulen = ((u0 & 0x7FFFu) << 16) | u1;
        p += 4u;
    } else {
        ulen = u0;
        p += 2u;
    }
    uint64_t need = (uint64_t)ulen * 2ULL;
    if ((uint64_t)p + need > (uint64_t)limit) return -1;
    if (ulen != token_len) return 0;
    for (size_t i = 0u; i < token_len; i++) {
        uint16_t ch = pc_pi_read_u16(pool + p + (uint32_t)(i * 2u));
        if (ch != (uint16_t)(unsigned char)token[i]) return 0;
    }
    return 1;
}

/* 检查明文 XML 中的独立标识符 token（要求两侧非 [A-Za-z0-9._-]） */
static inline int pc_pi_plain_xml_has_token(const uint8_t *buf, size_t len,
                                            const char *token, size_t token_len) {
    for (size_t i = 0u; i < len; i++) {
        if (buf[i] == 0u) return -1;
    }
    size_t start = 0u;
    if (len >= 3u && buf[0] == 0xEFu && buf[1] == 0xBBu && buf[2] == 0xBFu) start = 3u;
    while (start < len && (buf[start] == ' ' || buf[start] == '\t' ||
                           buf[start] == '\r' || buf[start] == '\n')) {
        start++;
    }
    if (start >= len || buf[start] != '<') return -1;
    if (token_len == 0u || len - start < token_len) return 0;
    for (size_t i = start; i + token_len <= len; i++) {
        if (memcmp(buf + i, token, token_len) == 0) {
            int left_ok = (i == start) ||
                !((buf[i - 1u] >= 'A' && buf[i - 1u] <= 'Z') ||
                  (buf[i - 1u] >= 'a' && buf[i - 1u] <= 'z') ||
                  (buf[i - 1u] >= '0' && buf[i - 1u] <= '9') ||
                  buf[i - 1u] == '.' || buf[i - 1u] == '_' || buf[i - 1u] == '-');
            size_t r = i + token_len;
            int right_ok = (r == len) ||
                !((buf[r] >= 'A' && buf[r] <= 'Z') ||
                  (buf[r] >= 'a' && buf[r] <= 'z') ||
                  (buf[r] >= '0' && buf[r] <= '9') ||
                  buf[r] == '.' || buf[r] == '_' || buf[r] == '-');
            if (left_ok && right_ok) return 1;
        }
    }
    return 0;
}

/* 检查二进制 AXML（0x0003）或明文 XML 是否含目标 token（返回 1 命中，0 未命中，-1 畸形） */
static inline int pc_axml_has_token(const uint8_t *buf, size_t len, const char *token) {
    if (!buf || len < 4u || len > PC_AXML_MAX_BYTES || !token || token[0] == '\0') return -1;
    size_t token_len = strlen(token);
    uint16_t type = pc_pi_read_u16(buf);
    if (type != PC_RES_XML_TYPE) {
        return pc_pi_plain_xml_has_token(buf, len, token, token_len);
    }
    if (len < 8u) return -1;
    uint16_t hdr_size = pc_pi_read_u16(buf + 2u);
    uint32_t total_size = pc_pi_read_u32(buf + 4u);
    if (hdr_size < 8u || hdr_size > total_size || (size_t)total_size != len) return -1;

    uint32_t off = hdr_size;
    uint32_t chunks = 0u;
    int saw_pool = 0;
    int matched = 0;
    while (off < total_size) {
        if (chunks >= PC_AXML_MAX_CHUNKS) return -1;
        if ((uint64_t)off + 8ULL > (uint64_t)total_size) return -1;
        uint16_t ctype = pc_pi_read_u16(buf + off);
        uint16_t chdr = pc_pi_read_u16(buf + off + 2u);
        uint32_t csize = pc_pi_read_u32(buf + off + 4u);
        if (chdr < 8u || csize < chdr || (uint64_t)off + (uint64_t)csize > (uint64_t)total_size) {
            return -1;
        }
        if (ctype == PC_RES_STRING_POOL_TYPE) {
            const uint8_t *pool = buf + off;
            if (pc_pi_validate_string_pool(pool, chdr, csize) != 0) return -1;
            uint32_t str_cnt = pc_pi_read_u32(pool + 8u);
            uint32_t sty_cnt = pc_pi_read_u32(pool + 12u);
            uint32_t flags = pc_pi_read_u32(pool + 16u);
            uint32_t str_start = pc_pi_read_u32(pool + 20u);
            uint32_t sty_start = pc_pi_read_u32(pool + 24u);
            uint32_t str_limit = (sty_cnt > 0u && sty_start > str_start) ? sty_start : csize;
            int is_utf8 = (flags & PC_RES_STRING_POOL_UTF8) != 0u;
            for (uint32_t i = 0u; i < str_cnt; i++) {
                uint32_t s_off = pc_pi_read_u32(pool + chdr + i * 4u);
                if ((uint64_t)str_start + (uint64_t)s_off >= (uint64_t)str_limit) return -1;
                uint32_t pos = str_start + s_off;
                int mr = is_utf8
                    ? pc_pi_match_utf8_entry(pool, pos, str_limit, token, token_len)
                    : pc_pi_match_utf16_entry(pool, pos, str_limit, token, token_len);
                if (mr < 0) return -1;
                if (mr == 1) matched = 1;
            }
            saw_pool = 1;
        }
        off += csize;
        chunks++;
    }
    if (off != total_size || !saw_pool) return -1;
    return matched;
}

/* 校验 PhoneInjection 封存目标 Guest 路径：仅允许系统只读分区前缀，禁止穿越与控制字符 */
static inline int pc_phoneinj_guest_target_ok(const char *path) {
    if (!path || path[0] != '/' || path[1] == '\0') return 0;
    size_t len = 0u;
    for (; path[len] != '\0'; len++) {
        unsigned char c = (unsigned char)path[len];
        if (c < 0x21u || c > 0x7Eu || c == '\\') return 0;
        if (path[len] == '/' && path[len + 1u] == '.' && path[len + 2u] == '.' &&
            (path[len + 3u] == '\0' || path[len + 3u] == '/')) {
            return 0;
        }
        if (len >= 255u) return 0;
    }
    if (path[len - 1u] == '/') return 0;
    static const char *const kPrefixes[] = {
        "/system/", "/system_ext/", "/product/", "/vendor/", "/odm/"
    };
    for (size_t i = 0u; i < sizeof(kPrefixes) / sizeof(kPrefixes[0]); i++) {
        size_t plen = strlen(kPrefixes[i]);
        if (len > plen && memcmp(path, kPrefixes[i], plen) == 0) {
            return 1;
        }
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* PC_PHONE_INJ_H */
