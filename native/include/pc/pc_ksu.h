/* PhantomCore M3-1b: 协议级 KernelSU 共享 ABI、策略解析与恒定时间查表（兼容 freestanding 与宿主 C17） */
#ifndef PC_KSU_H
#define PC_KSU_H

#include <stddef.h>
#include <stdint.h>
#ifndef PC_ENGINE_RAW_H
#include <string.h>
#endif

#define PC_KSU_SUPER_MAGIC1          0xFEE1DEADu
#define PC_KSU_SUPER_MAGIC2          0x28121969u
#define PC_KSU_PRCTL_OPT             0xDEADBEEFu
#define PC_KSU_API_VERSION           2u

#define PC_KSU_FLAG_ALLOW_SU         1u
#define PC_KSU_FLAG_UMOUNT_MODULES   2u
#define PC_KSU_FLAG_VALID_MASK       (PC_KSU_FLAG_ALLOW_SU | PC_KSU_FLAG_UMOUNT_MODULES)

#define PC_KSU_MAX_PROFILES          64u
#define PC_KSU_REBOOT_GET_FD         0u
#define PC_KSU_UID_SELF              0xFFFFFFFFu

#define PC_KSU_INFO_FLAG_LEGACY_PRCTL  1u
#define PC_KSU_INFO_FLAG_POLICY_LOADED 2u

/* 跨架构可移植的 Linux asm-generic ioctl 编码（魔数 'K' = 0x4B） */
#define PC_KSU_IOCTL_MAGIC           ((uint32_t)'K')
#define PC_KSU_IOC_NONE              0u
#define PC_KSU_IOC_WRITE             1u
#define PC_KSU_IOC_READ              2u
#define PC_KSU_IOC(dir, nr, sz) \
    (((uint32_t)(dir) << 30) | ((uint32_t)(sz) << 16) | (PC_KSU_IOCTL_MAGIC << 8) | (uint32_t)(nr))

/* 策略条目结构（与 PHASE3_ARCH.md §5.2 严格保持 216 字节 ABI） */
typedef struct pc_ksu_profile {
    uint32_t uid;
    uint32_t flags;             /* PC_KSU_FLAG_* */
    uint32_t target_uid;        /* 默认 0 */
    uint32_t target_gid;        /* 默认 0 */
    uint64_t cap_effective;
    char     package_name[128];
    char     selinux_domain[64];
} pc_ksu_profile_t;

_Static_assert(sizeof(pc_ksu_profile_t) == 216, "pc_ksu_profile_t abi");

/* 驱动信息应答结构 */
typedef struct pc_ksu_info {
    uint32_t api_version;
    uint32_t flags;             /* PC_KSU_INFO_FLAG_* */
    uint32_t manager_uid;
    uint32_t profile_count;
} pc_ksu_info_t;

_Static_assert(sizeof(pc_ksu_info_t) == 16, "pc_ksu_info_t abi");

/* UID 权限查询结构 */
typedef struct pc_ksu_uid_query {
    uint32_t uid;
    uint32_t result;
} pc_ksu_uid_query_t;

_Static_assert(sizeof(pc_ksu_uid_query_t) == 8, "pc_ksu_uid_query_t abi");

/* [ksu_driver] 匿名 FD 支持的 ioctl 命令（SET_APP_PROFILE 在 Guest 侧恒返回 -EPERM，策略写入仅限宿主 ctl.sock PC_CTL_KSU_SYNC） */
#define PC_KSU_IOCTL_GET_INFO        PC_KSU_IOC(PC_KSU_IOC_READ, 1u, sizeof(pc_ksu_info_t))
#define PC_KSU_IOCTL_GRANT_ROOT      PC_KSU_IOC(PC_KSU_IOC_NONE, 2u, 0u)
#define PC_KSU_IOCTL_GET_APP_PROFILE PC_KSU_IOC(PC_KSU_IOC_READ | PC_KSU_IOC_WRITE, 3u, sizeof(pc_ksu_profile_t))
#define PC_KSU_IOCTL_SET_APP_PROFILE PC_KSU_IOC(PC_KSU_IOC_WRITE, 4u, sizeof(pc_ksu_profile_t))
#define PC_KSU_IOCTL_UID_GRANTED     PC_KSU_IOC(PC_KSU_IOC_READ | PC_KSU_IOC_WRITE, 5u, sizeof(pc_ksu_uid_query_t))
#define PC_KSU_IOCTL_UID_SHOULD_UMNT PC_KSU_IOC(PC_KSU_IOC_READ | PC_KSU_IOC_WRITE, 6u, sizeof(pc_ksu_uid_query_t))

/* M3-1c: 虚拟 resetprop 与虚拟 bind 垫片请求结构（均沿用魔数 'K'） */
#define PC_KSU_PROP_OP_GET           0u
#define PC_KSU_PROP_OP_SET           1u

typedef struct pc_ksu_prop_req {
    uint32_t op;
    int32_t  result;
    char     name[256];
    char     value[128];
} pc_ksu_prop_req_t;

_Static_assert(sizeof(pc_ksu_prop_req_t) == 392, "pc_ksu_prop_req_t abi");

#define PC_KSU_VMOUNT_OP_BIND        1u
#define PC_KSU_VMOUNT_OP_UNBIND      2u
#define PC_KSU_VMOUNT_OP_LIST        3u

typedef struct pc_ksu_vmount_req {
    uint32_t op;
    int32_t  result;
    char     src[512];
    char     dst[512];
} pc_ksu_vmount_req_t;

_Static_assert(sizeof(pc_ksu_vmount_req_t) == 1032, "pc_ksu_vmount_req_t abi");

#define PC_KSU_IOCTL_RESETPROP       PC_KSU_IOC(PC_KSU_IOC_READ | PC_KSU_IOC_WRITE, 7u, sizeof(pc_ksu_prop_req_t))
#define PC_KSU_IOCTL_VMOUNT          PC_KSU_IOC(PC_KSU_IOC_READ | PC_KSU_IOC_WRITE, 8u, sizeof(pc_ksu_vmount_req_t))

/* 可选旧版 prctl(0xDEADBEEF, cmd, arg2, arg3, arg4) 兼容子命令 */
#define PC_KSU_PRCTL_GET_VERSION     2u
#define PC_KSU_PRCTL_GRANT_ROOT      3u
#define PC_KSU_PRCTL_UID_GRANTED     12u
#define PC_KSU_PRCTL_UID_SHOULD_UMNT 13u
#define PC_KSU_PRCTL_GET_APP_PROFILE 15u

typedef struct pc_ksu_policy {
    uint32_t         legacy_prctl;
    uint32_t         count;
    pc_ksu_profile_t profiles[PC_KSU_MAX_PROFILES];
} pc_ksu_policy_t;

/* 校验文本字段：允许空串或 [A-Za-z0-9._:/-] 且必须在 max_len 内以 NUL 结尾 */
static inline int pc_ksu_safe_char(unsigned char c) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) return 1;
    return c == '.' || c == '_' || c == ':' || c == '/' || c == '-';
}

static inline int pc_ksu_safe_text(const char *s, size_t max_len) {
    if (!s || max_len == 0u) return 0;
    for (size_t i = 0u; i < max_len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\0') return 1;
        if (!pc_ksu_safe_char(c)) return 0;
    }
    return 0;
}

static inline int pc_ksu_profile_validate(const pc_ksu_profile_t *p) {
    if (!p) return -1;
    if (p->uid == PC_KSU_UID_SELF) return -1;
    if ((p->flags & ~PC_KSU_FLAG_VALID_MASK) != 0u) return -1;
    if (!pc_ksu_safe_text(p->package_name, sizeof(p->package_name))) return -1;
    if (!pc_ksu_safe_text(p->selinux_domain, sizeof(p->selinux_domain))) return -1;
    return 0;
}

/* 恒定时间遍历全部槽位，避免通过早停分支泄漏授权 UID 位置 */
static inline int pc_ksu_policy_lookup_ct(const pc_ksu_policy_t *pol, uint32_t uid,
                                          uint32_t *out_flags, pc_ksu_profile_t *out_prof) {
    uint32_t found = 0u;
    uint32_t flags = 0u;
    pc_ksu_profile_t acc;
    memset(&acc, 0, sizeof(acc));
    if (pol) {
        uint32_t cnt = pol->count;
        if (cnt > PC_KSU_MAX_PROFILES) cnt = PC_KSU_MAX_PROFILES;
        unsigned char *dst = (unsigned char *)&acc;
        for (uint32_t i = 0u; i < PC_KSU_MAX_PROFILES; i++) {
            const pc_ksu_profile_t *cur = &pol->profiles[i];
            uint32_t active = (i < cnt) ? 1u : 0u;
            uint32_t eq = (cur->uid == uid) ? 1u : 0u;
            uint32_t hit = active & eq;
            uint32_t mask = (uint32_t)(-(int32_t)hit);
            unsigned char bmask = (unsigned char)(mask & 0xFFu);
            const unsigned char *src = (const unsigned char *)cur;
            found |= hit;
            flags = (flags & ~mask) | (cur->flags & mask);
            for (size_t b = 0u; b < sizeof(acc); b++) {
                dst[b] = (unsigned char)((dst[b] & (unsigned char)~bmask) | (src[b] & bmask));
            }
        }
    }
    if (out_flags) *out_flags = flags;
    if (out_prof) {
        if (found) *out_prof = acc;
        else memset(out_prof, 0, sizeof(*out_prof));
    }
    return (int)found;
}

/* 插入或按 UID 覆盖一条策略；成功返回 0，溢出或非法返回 -1 */
static inline int pc_ksu_policy_upsert(pc_ksu_policy_t *pol, const pc_ksu_profile_t *prof) {
    if (!pol || pc_ksu_profile_validate(prof) != 0) return -1;
    uint32_t cnt = pol->count;
    if (cnt > PC_KSU_MAX_PROFILES) return -1;
    for (uint32_t i = 0u; i < cnt; i++) {
        if (pol->profiles[i].uid == prof->uid) {
            pol->profiles[i] = *prof;
            return 0;
        }
    }
    if (cnt >= PC_KSU_MAX_PROFILES) return -1;
    pol->profiles[cnt] = *prof;
    pol->count = cnt + 1u;
    return 0;
}

static inline int pc_ksu_parse_u32(const char *s, size_t len, uint32_t *out) {
    if (!s || len == 0u || !out) return 0;
    uint32_t v = 0u;
    for (size_t i = 0u; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < '0' || c > '9') return 0;
        uint32_t d = (uint32_t)(c - '0');
        if (v > (0xFFFFFFFFu - d) / 10u) return 0;
        v = v * 10u + d;
    }
    *out = v;
    return 1;
}

static inline int pc_ksu_parse_u64_hex(const char *s, size_t len, uint64_t *out) {
    if (!s || len == 0u || !out) return 0;
    size_t i = 0u;
    if (len >= 2u && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) i = 2u;
    if (i >= len) return 0;
    uint64_t v = 0u;
    for (; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        uint64_t d;
        if (c >= '0' && c <= '9') d = (uint64_t)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (uint64_t)(10u + (c - 'a'));
        else if (c >= 'A' && c <= 'F') d = (uint64_t)(10u + (c - 'A'));
        else return 0;
        if (v > (0xFFFFFFFFFFFFFFFFull >> 4)) return 0;
        v = (v << 4) | d;
    }
    *out = v;
    return 1;
}

/* 解析单行策略字段：<uid>,<flags>,<target_uid>,<target_gid>,<cap_hex>,<pkg>,<selinux_domain> */
static inline int pc_ksu_parse_profile_line(const char *s, size_t len, pc_ksu_profile_t *out) {
    if (!s || !out || len == 0u) return -1;
    memset(out, 0, sizeof(*out));
    const char *f_ptr[7];
    size_t f_len[7];
    size_t fi = 0u;
    size_t start = 0u;
    for (size_t i = 0u; i <= len; i++) {
        if (i == len || s[i] == ',') {
            if (fi >= 7u) return -1;
            f_ptr[fi] = s + start;
            f_len[fi] = i - start;
            fi++;
            start = i + 1u;
        }
    }
    if (fi != 7u) return -1;
    if (!pc_ksu_parse_u32(f_ptr[0], f_len[0], &out->uid)) return -1;
    if (!pc_ksu_parse_u32(f_ptr[1], f_len[1], &out->flags)) return -1;
    if (!pc_ksu_parse_u32(f_ptr[2], f_len[2], &out->target_uid)) return -1;
    if (!pc_ksu_parse_u32(f_ptr[3], f_len[3], &out->target_gid)) return -1;
    if (!pc_ksu_parse_u64_hex(f_ptr[4], f_len[4], &out->cap_effective)) return -1;
    if (f_len[5] >= sizeof(out->package_name) || f_len[6] >= sizeof(out->selinux_domain)) return -1;
    if (f_len[5] > 0u) memcpy(out->package_name, f_ptr[5], f_len[5]);
    out->package_name[f_len[5]] = '\0';
    if (f_len[6] > 0u) memcpy(out->selinux_domain, f_ptr[6], f_len[6]);
    out->selinux_domain[f_len[6]] = '\0';
    return pc_ksu_profile_validate(out);
}

/* 解析策略文本（strict=1 时拒绝 CRLF、未知键、畸形行、非法标志及超出上限） */
static inline int pc_ksu_parse_policy_text(const char *text, size_t len,
                                           pc_ksu_policy_t *out, int strict) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    if (!text || len == 0u) return 0;
    if (strict) {
        for (size_t k = 0u; k < len; k++) {
            if (text[k] == '\r' || text[k] == '\0') return -1;
        }
    }
    size_t pos = 0u;
    while (pos < len) {
        size_t end = pos;
        while (end < len && text[end] != '\n') end++;
        size_t s = pos;
        size_t e = end;
        pos = (end < len) ? end + 1u : len;
        if (!strict) {
            while (e > s && (text[e - 1u] == '\r' || text[e - 1u] == ' ' || text[e - 1u] == '\t')) e--;
            while (s < e && (text[s] == ' ' || text[s] == '\t')) s++;
        }
        if (s >= e || text[s] == '#') continue;
        size_t ll = e - s;
        const char *line = text + s;
        if (ll > 13u && strncmp(line, "legacy_prctl=", 13u) == 0) {
            if (ll == 14u && (line[13] == '0' || line[13] == '1')) {
                out->legacy_prctl = (line[13] == '1') ? 1u : 0u;
            } else if (strict) {
                return -1;
            }
        } else if (ll > 8u && strncmp(line, "profile=", 8u) == 0) {
            pc_ksu_profile_t p;
            if (pc_ksu_parse_profile_line(line + 8u, ll - 8u, &p) == 0) {
                if (pc_ksu_policy_upsert(out, &p) != 0 && strict) return -1;
            } else if (strict) {
                return -1;
            }
        } else if (strict) {
            return -1;
        }
    }
    return 0;
}

static inline int pc_ksu_put_ch(char *out, size_t cap, size_t *pos, char ch) {
    if (*pos + 1u >= cap) return -1;
    out[(*pos)++] = ch;
    return 0;
}

static inline int pc_ksu_put_str(char *out, size_t cap, size_t *pos, const char *s) {
    size_t n = strlen(s);
    if (*pos + n >= cap) return -1;
    if (n > 0u) memcpy(out + *pos, s, n);
    *pos += n;
    return 0;
}

static inline int pc_ksu_put_u32(char *out, size_t cap, size_t *pos, uint32_t v) {
    char tmp[16];
    size_t n = 0u;
    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u);
    if (*pos + n >= cap) return -1;
    while (n > 0u) out[(*pos)++] = tmp[--n];
    return 0;
}

static inline int pc_ksu_put_u64_hex(char *out, size_t cap, size_t *pos, uint64_t v) {
    static const char hx[] = "0123456789abcdef";
    char tmp[20];
    size_t n = 0u;
    do {
        tmp[n++] = hx[v & 0xFu];
        v >>= 4;
    } while (v != 0u);
    if (pc_ksu_put_str(out, cap, pos, "0x") != 0) return -1;
    if (*pos + n >= cap) return -1;
    while (n > 0u) out[(*pos)++] = tmp[--n];
    return 0;
}

/* 序列化单条策略字段，返回写入长度（不含 NUL），溢出或非法返回 -1 */
static inline int pc_ksu_serialize_profile_line(const pc_ksu_profile_t *p, char *out, size_t cap) {
    if (!out || cap < 2u || pc_ksu_profile_validate(p) != 0) return -1;
    size_t pos = 0u;
    if (pc_ksu_put_u32(out, cap, &pos, p->uid) != 0 ||
        pc_ksu_put_ch(out, cap, &pos, ',') != 0 ||
        pc_ksu_put_u32(out, cap, &pos, p->flags) != 0 ||
        pc_ksu_put_ch(out, cap, &pos, ',') != 0 ||
        pc_ksu_put_u32(out, cap, &pos, p->target_uid) != 0 ||
        pc_ksu_put_ch(out, cap, &pos, ',') != 0 ||
        pc_ksu_put_u32(out, cap, &pos, p->target_gid) != 0 ||
        pc_ksu_put_ch(out, cap, &pos, ',') != 0 ||
        pc_ksu_put_u64_hex(out, cap, &pos, p->cap_effective) != 0 ||
        pc_ksu_put_ch(out, cap, &pos, ',') != 0 ||
        pc_ksu_put_str(out, cap, &pos, p->package_name) != 0 ||
        pc_ksu_put_ch(out, cap, &pos, ',') != 0 ||
        pc_ksu_put_str(out, cap, &pos, p->selinux_domain) != 0) {
        return -1;
    }
    out[pos] = '\0';
    return (int)pos;
}

/* 序列化整份策略文本，返回写入长度（不含 NUL），溢出或非法返回 -1 */
static inline int pc_ksu_serialize_policy(const pc_ksu_policy_t *pol, char *out, size_t cap) {
    if (!pol || !out || cap < 2u || pol->count > PC_KSU_MAX_PROFILES) return -1;
    size_t pos = 0u;
    if (pc_ksu_put_str(out, cap, &pos, "legacy_prctl=") != 0 ||
        pc_ksu_put_ch(out, cap, &pos, pol->legacy_prctl ? '1' : '0') != 0 ||
        pc_ksu_put_ch(out, cap, &pos, '\n') != 0) {
        return -1;
    }
    for (uint32_t i = 0u; i < pol->count; i++) {
        char line[288];
        int ln = pc_ksu_serialize_profile_line(&pol->profiles[i], line, sizeof(line));
        if (ln < 0) return -1;
        if (pc_ksu_put_str(out, cap, &pos, "profile=") != 0 ||
            pc_ksu_put_str(out, cap, &pos, line) != 0 ||
            pc_ksu_put_ch(out, cap, &pos, '\n') != 0) {
            return -1;
        }
    }
    out[pos] = '\0';
    return (int)pos;
}

#endif
