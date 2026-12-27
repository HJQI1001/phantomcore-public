/* PhantomCore M3-1a: 纯用户态多层 OverlayFS 协议与可移植核心辅助（兼容 freestanding 与宿主 C17） */
#ifndef PC_OVERLAY_H
#define PC_OVERLAY_H

#include <stddef.h>
#include <stdint.h>
#ifndef PC_ENGINE_RAW_H
#include <string.h>
#endif

#define PC_OVL_MAX_MODULES     16u
#define PC_OVL_MAX_LAYERS      18u /* 最多 16 个模块层 + 1 用户增量层 + 1 基础层 */
#define PC_OVL_MAX_UMOUNT_UIDS 64u
#define PC_OVL_STR_MAX         512u
#define PC_OVL_WH_PREFIX       ".wh."
#define PC_OVL_WH_PREFIX_LEN   4u
#define PC_OVL_OPQ_NAME        ".wh..wh..opq"

/* OverlayFS 层类型（优先级：MODULE 最高，其次 UPPER，最低 BASE） */
enum pc_ovl_layer_kind {
    PC_OVL_LAYER_MODULE = 0,
    PC_OVL_LAYER_UPPER  = 1,
    PC_OVL_LAYER_BASE   = 2
};

typedef struct pc_ovl_layer {
    char     host_root[PC_OVL_STR_MAX];
    uint32_t kind;
    uint32_t root_len;
} pc_ovl_layer_t;

typedef struct pc_ovl_cfg {
    uint32_t       n_layers;
    pc_ovl_layer_t layers[PC_OVL_MAX_LAYERS];
    uint32_t       n_umount_uids;
    uint32_t       umount_uids[PC_OVL_MAX_UMOUNT_UIDS];
    int            has_upper;
    uint32_t       upper_idx;
    int            enabled;
} pc_ovl_cfg_t;

/* 判断目录项名是否为 Whiteout 或 Opaque 标记 */
static inline int pc_ovl_is_whiteout_name(const char *name) {
    return name && strncmp(name, PC_OVL_WH_PREFIX, PC_OVL_WH_PREFIX_LEN) == 0;
}

static inline int pc_ovl_is_opaque_name(const char *name) {
    return name && strcmp(name, PC_OVL_OPQ_NAME) == 0;
}

/* 去除末尾斜杠（保留根目录 "/"），并拷贝至定长缓冲 */
static inline int pc_ovl_copy_root(const char *src, char *dst, size_t cap, uint32_t *out_len) {
    if (!src || !dst || cap < 2u || src[0] != '/') return -1;
    size_t n = strlen(src);
    while (n > 1u && src[n - 1u] == '/') n--;
    if (n + 1u > cap) return -1;
    memcpy(dst, src, n);
    dst[n] = '\0';
    if (out_len) *out_len = (uint32_t)n;
    return 0;
}

/* 拼接层根目录与 Guest 规范绝对路径 */
static inline int pc_ovl_join_host(const char *layer_root, size_t root_len,
                                   const char *guest_path, char *out, size_t cap) {
    if (!layer_root || !guest_path || !out || guest_path[0] != '/') return -1;
    if (guest_path[1] == '\0') {
        if (root_len + 1u > cap) return -1;
        memcpy(out, layer_root, root_len);
        out[root_len] = '\0';
        return 0;
    }
    size_t gl = strlen(guest_path);
    if (root_len + gl + 1u > cap) return -1;
    memcpy(out, layer_root, root_len);
    memcpy(out + root_len, guest_path, gl + 1u);
    return 0;
}

/* 由 Guest 路径生成同级 Whiteout 路径：/a/b/foo -> /a/b/.wh.foo */
static inline int pc_ovl_make_wh_path(const char *guest_path, char *out, size_t cap) {
    if (!guest_path || !out || guest_path[0] != '/' || guest_path[1] == '\0') return -1;
    size_t gl = strlen(guest_path);
    while (gl > 1u && guest_path[gl - 1u] == '/') gl--;
    if (gl <= 1u) return -1;
    size_t slash = gl - 1u;
    while (slash > 0u && guest_path[slash] != '/') slash--;
    size_t dir_len = slash + 1u;
    size_t name_len = gl - dir_len;
    if (name_len == 0u || dir_len + PC_OVL_WH_PREFIX_LEN + name_len + 1u > cap) return -1;
    memcpy(out, guest_path, dir_len);
    memcpy(out + dir_len, PC_OVL_WH_PREFIX, PC_OVL_WH_PREFIX_LEN);
    memcpy(out + dir_len + PC_OVL_WH_PREFIX_LEN, guest_path + dir_len, name_len);
    out[dir_len + PC_OVL_WH_PREFIX_LEN + name_len] = '\0';
    return 0;
}

/* 由 Guest 目录路径生成 Opaque 标记路径：/a/b -> /a/b/.wh..wh..opq */
static inline int pc_ovl_make_opq_path(const char *guest_dir, char *out, size_t cap) {
    if (!guest_dir || !out || guest_dir[0] != '/') return -1;
    size_t dl = strlen(guest_dir);
    while (dl > 1u && guest_dir[dl - 1u] == '/') dl--;
    size_t need_sep = (dl == 1u && guest_dir[0] == '/') ? 0u : 1u;
    size_t opq_len = strlen(PC_OVL_OPQ_NAME);
    if (dl + need_sep + opq_len + 1u > cap) return -1;
    memcpy(out, guest_dir, dl);
    size_t pos = dl;
    if (need_sep) out[pos++] = '/';
    memcpy(out + pos, PC_OVL_OPQ_NAME, opq_len + 1u);
    return 0;
}

/* 判断虚拟 UID 是否配置了绕过全部模块层（umount_modules） */
static inline int pc_ovl_uid_is_umounted(const pc_ovl_cfg_t *cfg, uint32_t vuid) {
    if (!cfg) return 0;
    for (uint32_t i = 0; i < cfg->n_umount_uids; i++) {
        if (cfg->umount_uids[i] == vuid) return 1;
    }
    return 0;
}

/* 判断指定层对当前虚拟 UID 是否可见 */
static inline int pc_ovl_layer_visible(const pc_ovl_cfg_t *cfg, uint32_t idx, uint32_t vuid) {
    if (!cfg || idx >= cfg->n_layers) return 0;
    if (cfg->layers[idx].kind == PC_OVL_LAYER_MODULE && pc_ovl_uid_is_umounted(cfg, vuid)) {
        return 0;
    }
    return 1;
}

/* 将属于任意层根目录的宿主路径还原为 Guest 规范路径 */
static inline int pc_ovl_strip_host_prefix(const pc_ovl_cfg_t *cfg, const char *host_path,
                                           char *out, size_t cap) {
    if (!cfg || !host_path || !out || cap < 2u) return 0;
    for (uint32_t i = 0; i < cfg->n_layers; i++) {
        size_t rl = cfg->layers[i].root_len;
        if (rl == 0u) continue;
        if (strncmp(host_path, cfg->layers[i].host_root, rl) == 0 &&
            (host_path[rl] == '\0' || host_path[rl] == '/')) {
            const char *rest = host_path + rl;
            if (rest[0] == '\0') {
                out[0] = '/';
                out[1] = '\0';
                return 1;
            }
            size_t len = strlen(rest);
            if (len + 1u > cap) len = cap - 1u;
            memcpy(out, rest, len);
            out[len] = '\0';
            return 1;
        }
    }
    return 0;
}

/* freestanding 兼容的子串查找（仅依赖 memcmp/strlen） */
static inline int pc_ovl_mem_contains(const char *hay, size_t hlen, const char *needle) {
    if (!hay || !needle) return 0;
    size_t nlen = strlen(needle);
    if (nlen == 0u || hlen < nlen) return 0;
    size_t limit = hlen - nlen;
    for (size_t i = 0; i <= limit; i++) {
        if (memcmp(hay + i, needle, nlen) == 0) return 1;
    }
    return 0;
}

/* 判断 /proc/self/maps 的一行在 umount_modules UID 视角下是否应当隐去 */
static inline int pc_ovl_maps_line_hidden(const pc_ovl_cfg_t *cfg, const char *line,
                                          size_t len, uint32_t vuid) {
    if (!cfg || !line || len == 0u || !pc_ovl_uid_is_umounted(cfg, vuid)) return 0;
    for (uint32_t i = 0; i < cfg->n_layers; i++) {
        if (cfg->layers[i].kind == PC_OVL_LAYER_MODULE && cfg->layers[i].root_len > 0u) {
            if (pc_ovl_mem_contains(line, len, cfg->layers[i].host_root)) return 1;
        }
    }
    if (pc_ovl_mem_contains(line, len, "libphantom_ulx.so")) return 1;
    if (pc_ovl_mem_contains(line, len, "libphantom_")) return 1;
    if (pc_ovl_mem_contains(line, len, "/zygisk/")) return 1;
    if (pc_ovl_mem_contains(line, len, "/modules/")) return 1;
    return 0;
}

/* 解析无符号十进制整数（返回 1 表示整段合法） */
static inline int pc_ovl_parse_u32(const char *s, size_t len, uint32_t *out) {
    if (!s || len == 0u || !out) return 0;
    uint32_t v = 0u;
    for (size_t i = 0; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') return 0;
        uint32_t d = (uint32_t)(s[i] - '0');
        if (v > (0xFFFFFFFFu - d) / 10u) return 0;
        v = v * 10u + d;
    }
    *out = v;
    return 1;
}

/* 解析 overlay.cfg 文本（module=<abs> / upper=<abs> / umount_uid=<u32>） */
static inline int pc_ovl_parse_cfg_text(const char *text, size_t len,
                                        const char *base_root, pc_ovl_cfg_t *out) {
    if (!out || !base_root || base_root[0] != '/') return -1;
    memset(out, 0, sizeof(*out));
    char upper_root[PC_OVL_STR_MAX];
    uint32_t upper_len = 0u;
    int has_upper = 0;
    uint32_t n_mods = 0u;

    size_t pos = 0u;
    while (text && pos < len) {
        size_t end = pos;
        while (end < len && text[end] != '\n') end++;
        size_t s = pos;
        size_t e = end;
        pos = (end < len) ? end + 1u : len;
        while (e > s && (text[e - 1u] == '\r' || text[e - 1u] == ' ' || text[e - 1u] == '\t')) e--;
        while (s < e && (text[s] == ' ' || text[s] == '\t')) s++;
        if (s >= e || text[s] == '#') continue;

        size_t line_len = e - s;
        if (line_len > 7u && strncmp(text + s, "module=", 7u) == 0) {
            if (n_mods < PC_OVL_MAX_MODULES) {
                char tmp[PC_OVL_STR_MAX];
                size_t vl = line_len - 7u;
                if (vl < sizeof(tmp)) {
                    memcpy(tmp, text + s + 7u, vl);
                    tmp[vl] = '\0';
                    pc_ovl_layer_t *ly = &out->layers[n_mods];
                    if (pc_ovl_copy_root(tmp, ly->host_root, sizeof(ly->host_root), &ly->root_len) == 0) {
                        ly->kind = PC_OVL_LAYER_MODULE;
                        n_mods++;
                    }
                }
            }
        } else if (line_len > 6u && strncmp(text + s, "upper=", 6u) == 0) {
            char tmp[PC_OVL_STR_MAX];
            size_t vl = line_len - 6u;
            if (vl < sizeof(tmp)) {
                memcpy(tmp, text + s + 6u, vl);
                tmp[vl] = '\0';
                if (pc_ovl_copy_root(tmp, upper_root, sizeof(upper_root), &upper_len) == 0) {
                    has_upper = 1;
                }
            }
        } else if (line_len > 11u && strncmp(text + s, "umount_uid=", 11u) == 0) {
            uint32_t uid = 0u;
            if (pc_ovl_parse_u32(text + s + 11u, line_len - 11u, &uid) &&
                out->n_umount_uids < PC_OVL_MAX_UMOUNT_UIDS) {
                out->umount_uids[out->n_umount_uids++] = uid;
            }
        }
    }

    uint32_t idx = n_mods;
    if (has_upper) {
        pc_ovl_layer_t *ly = &out->layers[idx];
        memcpy(ly->host_root, upper_root, upper_len + 1u);
        ly->root_len = upper_len;
        ly->kind = PC_OVL_LAYER_UPPER;
        out->has_upper = 1;
        out->upper_idx = idx;
        idx++;
    }
    pc_ovl_layer_t *base = &out->layers[idx];
    if (pc_ovl_copy_root(base_root, base->host_root, sizeof(base->host_root), &base->root_len) != 0) {
        return -1;
    }
    base->kind = PC_OVL_LAYER_BASE;
    idx++;
    out->n_layers = idx;
    out->enabled = (n_mods > 0u || has_upper) ? 1 : 0;
    return 0;
}

#endif
