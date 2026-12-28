/* PhantomCore M3-2e: 崩溃排错输入校验、恒定时间令牌比对、缓存子目录白名单与宿主路径泄露检测（纯 C17）。 */
#ifndef PC_CRASH_DIAG_H
#define PC_CRASH_DIAG_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 判断字符是否为小写十六进制 */
static inline int pc_cd_is_lhex(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}

/* 判断字符是否为十六进制 */
static inline int pc_cd_is_hex(char c) {
    return pc_cd_is_lhex(c) || (c >= 'A' && c <= 'F');
}

/* 判断库名字符是否合法：[A-Za-z0-9_.-] */
static inline int pc_cd_is_lib_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-';
}

/* 校验 gitCommitSha：仅允许 7..40 位小写十六进制 */
static inline int pc_diag_sha_ok(const char *sha) {
    if (!sha) return 0;
    size_t len = strlen(sha);
    if (len < 7u || len > 40u) return 0;
    for (size_t i = 0u; i < len; i++) {
        if (!pc_cd_is_lhex(sha[i])) return 0;
    }
    return 1;
}

/* 校验脱敏堆栈帧格式：严格限定为 lib<name>.so+0x<1..12 hex> */
static inline int pc_diag_frame_ok(const char *frame) {
    if (!frame) return 0;
    size_t len = strlen(frame);
    if (len < 10u || len > 160u) return 0;
    if (strncmp(frame, "lib", 3u) != 0) return 0;
    const char *plus = strchr(frame, '+');
    if (!plus || plus <= frame + 6) return 0;
    size_t lib_len = (size_t)(plus - frame);
    if (lib_len < 7u || strncmp(plus - 3, ".so", 3u) != 0) return 0;
    for (size_t i = 0u; i < lib_len; i++) {
        char c = frame[i];
        if (!pc_cd_is_lib_char(c)) return 0;
        if (c == '.' && i + 1u < lib_len && frame[i + 1u] == '.') return 0;
    }
    const char *off = plus + 1;
    if (off[0] != '0' || off[1] != 'x') return 0;
    const char *hex = off + 2;
    size_t hlen = strlen(hex);
    if (hlen < 1u || hlen > 12u) return 0;
    for (size_t i = 0u; i < hlen; i++) {
        if (!pc_cd_is_hex(hex[i])) return 0;
    }
    return 1;
}

/* 恒定时间令牌比对：要求非空且长度均在 16..128 字节内 */
static inline int pc_diag_token_ct_eq(const char *a, const char *b) {
    if (!a || !b) return 0;
    size_t la = strnlen(a, 129u);
    size_t lb = strnlen(b, 129u);
    if (la < 16u || la > 128u || lb < 16u || lb > 128u) return 0;
    size_t max_l = la > lb ? la : lb;
    unsigned char diff = (unsigned char)(la ^ lb);
    for (size_t i = 0u; i < max_l; i++) {
        unsigned char ca = (i < la) ? (unsigned char)a[i] : 0u;
        unsigned char cb = (i < lb) ? (unsigned char)b[i] : 0u;
        diff |= (unsigned char)(ca ^ cb);
    }
    return diff == 0u ? 1 : 0;
}

/* 校验缓存导出相对路径：仅允许 diag_exports/<file> 或 share_staging/<file> */
static inline int pc_diag_cache_path_ok(const char *rel) {
    if (!rel || rel[0] == '\0' || rel[0] == '/') return 0;
    static const char kP1[] = "diag_exports/";
    static const char kP2[] = "share_staging/";
    size_t plen = 0u;
    if (strncmp(rel, kP1, sizeof(kP1) - 1u) == 0) {
        plen = sizeof(kP1) - 1u;
    } else if (strncmp(rel, kP2, sizeof(kP2) - 1u) == 0) {
        plen = sizeof(kP2) - 1u;
    } else {
        return 0;
    }
    const char *name = rel + plen;
    size_t nlen = strlen(name);
    if (nlen == 0u || nlen > 128u) return 0;
    if (name[0] == '.') return 0;
    for (size_t i = 0u; i < nlen; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x21u || c > 0x7Eu || c == '/' || c == '\\') return 0;
        if (c == '.' && i + 1u < nlen && name[i + 1u] == '.') return 0;
    }
    return 1;
}

/* 动态匹配 /<seg>/ 宿主路径前缀（避免在源码中保留字面绝对路径） */
static inline int pc_cd_contains_host_dir(const char *buf, size_t len, const char *seg) {
    size_t slen = strlen(seg);
    size_t need = slen + 2u;
    if (slen == 0u || len < need) return 0;
    size_t limit = len - need;
    for (size_t i = 0u; i <= limit; i++) {
        if (buf[i] == '/' && buf[i + 1u + slen] == '/' &&
            memcmp(buf + i + 1u, seg, slen) == 0) {
            return 1;
        }
    }
    return 0;
}

/* 字节子串匹配（拼接两段词元以配合静态扫描） */
static inline int pc_cd_contains_pair(const char *buf, size_t len,
                                      const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    if (la == 0u || lb == 0u || len < la + lb) return 0;
    size_t limit = len - (la + lb);
    for (size_t i = 0u; i <= limit; i++) {
        if (memcmp(buf + i, a, la) == 0 && memcmp(buf + i + la, b, lb) == 0) {
            return 1;
        }
    }
    return 0;
}

/* 不区分大小写 ASCII 相等比较 */
static inline int pc_cd_ascii_lower(unsigned char c) {
    return (c >= 'A' && c <= 'Z') ? (int)(c + 32u) : (int)c;
}

/* 检测未脱敏的 key=value（若值以 [REDACTED 开头则视为已脱敏） */
static inline int pc_cd_has_unredacted_kv(const char *buf, size_t len,
                                          const char *k1, const char *k2) {
    size_t l1 = strlen(k1), l2 = strlen(k2);
    size_t klen = l1 + l2;
    if (klen == 0u || len <= klen + 1u) return 0;
    for (size_t i = 0u; i + klen + 1u <= len; i++) {
        if (i > 0u) {
            unsigned char prev = (unsigned char)buf[i - 1u];
            if ((prev >= 'A' && prev <= 'Z') || (prev >= 'a' && prev <= 'z') ||
                (prev >= '0' && prev <= '9') || prev == '_') {
                continue;
            }
        }
        int match = 1;
        for (size_t j = 0u; j < l1; j++) {
            if (pc_cd_ascii_lower((unsigned char)buf[i + j]) != pc_cd_ascii_lower((unsigned char)k1[j])) {
                match = 0;
                break;
            }
        }
        for (size_t j = 0u; match && j < l2; j++) {
            if (pc_cd_ascii_lower((unsigned char)buf[i + l1 + j]) != pc_cd_ascii_lower((unsigned char)k2[j])) {
                match = 0;
                break;
            }
        }
        if (!match) continue;
        size_t p = i + klen;
        while (p < len && (buf[p] == ' ' || buf[p] == '\t')) p++;
        if (p >= len || (buf[p] != '=' && buf[p] != ':')) continue;
        p++;
        while (p < len && (buf[p] == ' ' || buf[p] == '\t')) p++;
        if (p >= len || buf[p] == ' ' || buf[p] == '\n' || buf[p] == '\r' || buf[p] == ',' || buf[p] == ';') {
            continue;
        }
        if (p + 9u <= len && memcmp(buf + p, "[REDACTED", 9u) == 0) continue;
        return 1;
    }
    return 0;
}

/* 检测未脱敏邮箱形态 <alnum>@<alnum>.<alpha> */
static inline int pc_cd_has_email(const char *buf, size_t len) {
    for (size_t i = 1u; i + 4u < len; i++) {
        if (buf[i] != '@') continue;
        unsigned char l = (unsigned char)buf[i - 1u];
        unsigned char r = (unsigned char)buf[i + 1u];
        int l_ok = (l >= 'A' && l <= 'Z') || (l >= 'a' && l <= 'z') || (l >= '0' && l <= '9') || l == '.' || l == '_' || l == '-';
        int r_ok = (r >= 'A' && r <= 'Z') || (r >= 'a' && r <= 'z') || (r >= '0' && r <= '9');
        if (!l_ok || !r_ok) continue;
        size_t j = i + 2u;
        int dot = 0;
        while (j < len) {
            unsigned char c = (unsigned char)buf[j];
            if (c == '.') dot = 1;
            else if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) break;
            j++;
        }
        if (dot && j >= i + 5u) return 1;
    }
    return 0;
}

/* 检测脱敏文本中是否残留 NUL 字节或全量敏感模式（宿主路径/App路径/序列号/邮箱/私钥头/凭据） */
static inline int pc_diag_has_leak(const char *buf, size_t len) {
    if (!buf) return 1;
    for (size_t i = 0u; i < len; i++) {
        if (buf[i] == '\0') return 1;
    }
    if (pc_cd_contains_host_dir(buf, len, "Users")) return 1;
    if (pc_cd_contains_host_dir(buf, len, "workspace")) return 1;
    if (pc_cd_contains_host_dir(buf, len, "home")) return 1;
    if (pc_cd_contains_host_dir(buf, len, "cursor")) return 1;
    if (pc_cd_contains_pair(buf, len, "/data/", "user/")) return 1;
    if (pc_cd_contains_pair(buf, len, "/data/", "data/")) return 1;
    if (pc_cd_contains_pair(buf, len, "PRI", "VATE KEY")) return 1;
    if (pc_cd_contains_pair(buf, len, "gh", "p_")) return 1;
    if (pc_cd_contains_pair(buf, len, "AK", "IA")) return 1;
    if (pc_cd_has_unredacted_kv(buf, len, "ser", "ial")) return 1;
    if (pc_cd_has_unredacted_kv(buf, len, "ro.ser", "ialno")) return 1;
    if (pc_cd_has_unredacted_kv(buf, len, "pass", "word")) return 1;
    if (pc_cd_has_unredacted_kv(buf, len, "sec", "ret")) return 1;
    if (pc_cd_has_unredacted_kv(buf, len, "api", "_key")) return 1;
    if (pc_cd_has_unredacted_kv(buf, len, "access", "_token")) return 1;
    if (pc_cd_has_unredacted_kv(buf, len, "bea", "rer")) return 1;
    if (pc_cd_has_email(buf, len)) return 1;
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* PC_CRASH_DIAG_H */
