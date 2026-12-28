/* PhantomCore Phase 4 (M4-1a): 融合模式会话注册表与虚拟 displayId=0 契约（架构 4.3 节） */
#ifndef PC_FUSION_H
#define PC_FUSION_H

#include <errno.h>
#include <stdint.h>
#include <string.h>

/* 并发活跃融合会话上限（q4-2 拍板 A：上限 4） */
#define PC_FUSION_MAX_SESSIONS 4u
#define PC_FUSION_LABEL_MAX    64u

enum pc_fusion_flag {
    PC_FUSION_FLAG_STEALTH_BG = 1u, /* 开启 excludeFromRecents 隐身真后台 */
    PC_FUSION_FLAG_PINNED     = 2u, /* 已请求桌面快捷方式 */
    PC_FUSION_FLAG_MASK       = 3u
};

enum pc_fusion_state {
    PC_FUSION_IDLE       = 0u,
    PC_FUSION_FOREGROUND = 1u,
    PC_FUSION_BACKGROUND = 2u,
    PC_FUSION_FROZEN     = 3u
};

typedef struct pc_fusion_session {
    uint32_t session_id;          /* 1..PC_FUSION_MAX_SESSIONS */
    uint32_t vuid;                /* 关联 Guest 虚拟 UID */
    int32_t  host_task_id;        /* 宿主 ActivityManager Task ID */
    uint32_t virtual_display_id;  /* 内部唯一槽位号 */
    uint32_t reported_display_id; /* 对 Guest 统一恒为 0（防副屏异常） */
    uint32_t flags;               /* pc_fusion_flag 掩码 */
    uint32_t state;               /* 0=IDLE, 1=FOREGROUND, 2=BACKGROUND, 3=FROZEN */
    uint32_t reserved;            /* 显式对齐填充 */
    char     label[64];           /* 会话显示名称（UTF-8，禁控制字符） */
} pc_fusion_session_t;

_Static_assert(sizeof(pc_fusion_session_t) == 96, "pc_fusion_session_t abi");

/* 融合会话注册表（监督进程与宿主单测共用同一套状态机与不变量校验） */
typedef struct pc_fusion_registry {
    uint32_t            count;
    uint32_t            active_session_id; /* 唯一持有 DISPLAY 租约的会话 ID，0 表示无前台 */
    uint64_t            lease_gen;         /* 前台租约切换单调代次 */
    uint64_t            reject_cap;        /* 超上限拒绝计数 */
    uint64_t            reject_invalid;    /* 非法参数拒绝计数 */
    pc_fusion_session_t slots[PC_FUSION_MAX_SESSIONS];
} pc_fusion_registry_t;

/* 校验虚拟 UID：仅允许 shell(2000) 或常规应用区间 [10000, 199999] */
static inline int pc_fusion_vuid_valid(uint32_t vuid) {
    if (vuid == 2000u) return 1;
    if (vuid >= 10000u && vuid <= 199999u) return 1;
    return 0;
}

/* 校验 UTF-8 显示名称：长度 1..63，合法 UTF-8，禁控制字符、引号与反斜杠 */
static inline int pc_fusion_label_valid(const char *s) {
    if (!s) return 0;
    size_t len = 0u;
    while (len < PC_FUSION_LABEL_MAX && s[len] != '\0') len++;
    if (len == 0u || len >= PC_FUSION_LABEL_MAX) return 0;

    size_t i = 0u;
    while (i < len) {
        uint8_t c0 = (uint8_t)s[i];
        if (c0 < 0x80u) {
            if (c0 < 0x20u || c0 == 0x7fu || c0 == '"' || c0 == '\\') return 0;
            i += 1u;
        } else if (c0 >= 0xC2u && c0 <= 0xDFu) {
            if (i + 2u > len) return 0;
            uint8_t c1 = (uint8_t)s[i + 1u];
            if ((c1 & 0xC0u) != 0x80u) return 0;
            i += 2u;
        } else if (c0 >= 0xE0u && c0 <= 0xEFu) {
            if (i + 3u > len) return 0;
            uint8_t c1 = (uint8_t)s[i + 1u];
            uint8_t c2 = (uint8_t)s[i + 2u];
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u) return 0;
            /* 排除过长编码与 UTF-16 代理项区间 U+D800..U+DFFF */
            if (c0 == 0xE0u && c1 < 0xA0u) return 0;
            if (c0 == 0xEDu && c1 >= 0xA0u) return 0;
            i += 3u;
        } else if (c0 >= 0xF0u && c0 <= 0xF4u) {
            if (i + 4u > len) return 0;
            uint8_t c1 = (uint8_t)s[i + 1u];
            uint8_t c2 = (uint8_t)s[i + 2u];
            uint8_t c3 = (uint8_t)s[i + 3u];
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u || (c3 & 0xC0u) != 0x80u) return 0;
            /* 排除过长编码与超出 U+10FFFF 的码点 */
            if (c0 == 0xF0u && c1 < 0x90u) return 0;
            if (c0 == 0xF4u && c1 >= 0x90u) return 0;
            i += 4u;
        } else {
            return 0;
        }
    }
    return 1;
}

static inline void pc_fusion_reg_init(pc_fusion_registry_t *r) {
    if (!r) return;
    memset(r, 0, sizeof *r);
}

static inline int pc_fusion_reg_find_idx(const pc_fusion_registry_t *r, uint32_t session_id) {
    if (!r || session_id == 0u || session_id > PC_FUSION_MAX_SESSIONS) return -1;
    uint32_t idx = session_id - 1u;
    if (r->slots[idx].session_id != session_id) return -1;
    return (int)idx;
}

static inline const char *pc_fusion_sink_name(uint32_t state) {
    return state == PC_FUSION_FOREGROUND ? "DISPLAY" : "OFFSCREEN";
}

/* 校验注册表核心不变量：单一前台租约、全量 reported_display_id == 0、槽位与计数一致 */
static inline int pc_fusion_reg_check_invariants(const pc_fusion_registry_t *r) {
    if (!r) return -EINVAL;
    uint32_t live = 0u;
    uint32_t fg_count = 0u;
    uint32_t fg_id = 0u;
    for (uint32_t i = 0u; i < PC_FUSION_MAX_SESSIONS; i++) {
        const pc_fusion_session_t *s = &r->slots[i];
        if (s->session_id == 0u) continue;
        if (s->session_id != i + 1u) return -1;
        if (s->virtual_display_id != s->session_id) return -2;
        if (s->reported_display_id != 0u) return -3;
        if (s->reserved != 0u) return -4;
        if (!pc_fusion_vuid_valid(s->vuid)) return -5;
        if ((s->flags & ~PC_FUSION_FLAG_MASK) != 0u) return -6;
        if (s->state > PC_FUSION_FROZEN) return -7;
        if (!pc_fusion_label_valid(s->label)) return -8;
        live++;
        if (s->state == PC_FUSION_FOREGROUND) {
            fg_count++;
            fg_id = s->session_id;
        }
    }
    if (live != r->count) return -9;
    if (fg_count > 1u) return -10;
    if (fg_count == 0u && r->active_session_id != 0u) return -11;
    if (fg_count == 1u && r->active_session_id != fg_id) return -12;
    return 0;
}

/* 创建会话：分配最小空闲 ID（1..4），首个会话自动获得前台租约，后续会话挂入 OFFSCREEN 后台 */
static inline int pc_fusion_reg_create(pc_fusion_registry_t *r,
                                       uint32_t vuid,
                                       int32_t host_task_id,
                                       uint32_t flags,
                                       const char *label,
                                       uint32_t *out_id) {
    if (!r) return -EINVAL;
    if (!pc_fusion_vuid_valid(vuid) || (flags & ~PC_FUSION_FLAG_MASK) != 0u || !pc_fusion_label_valid(label)) {
        r->reject_invalid++;
        return -EINVAL;
    }
    int free_idx = -1;
    for (uint32_t i = 0u; i < PC_FUSION_MAX_SESSIONS; i++) {
        if (r->slots[i].session_id == 0u) {
            free_idx = (int)i;
            break;
        }
    }
    if (free_idx < 0) {
        r->reject_cap++;
        return -ENOSPC;
    }
    pc_fusion_session_t *s = &r->slots[free_idx];
    memset(s, 0, sizeof *s);
    s->session_id = (uint32_t)free_idx + 1u;
    s->vuid = vuid;
    s->host_task_id = host_task_id;
    s->virtual_display_id = s->session_id;
    s->reported_display_id = 0u;
    s->flags = flags;
    s->reserved = 0u;
    size_t n = strlen(label);
    memcpy(s->label, label, n + 1u);
    if (r->active_session_id == 0u) {
        s->state = PC_FUSION_FOREGROUND;
        r->active_session_id = s->session_id;
        r->lease_gen++;
    } else {
        s->state = PC_FUSION_BACKGROUND;
    }
    r->count++;
    if (out_id) *out_id = s->session_id;
    return 0;
}

/* 切换前台租约：先将旧前台降级为 BACKGROUND(OFFSCREEN)，再激活目标会话 */
static inline int pc_fusion_reg_focus(pc_fusion_registry_t *r, uint32_t session_id) {
    if (!r) return -EINVAL;
    int idx = pc_fusion_reg_find_idx(r, session_id);
    if (idx < 0) {
        r->reject_invalid++;
        return -ENOENT;
    }
    if (r->active_session_id != 0u && r->active_session_id != session_id) {
        int old_idx = pc_fusion_reg_find_idx(r, r->active_session_id);
        if (old_idx >= 0 && r->slots[old_idx].state == PC_FUSION_FOREGROUND) {
            r->slots[old_idx].state = PC_FUSION_BACKGROUND;
        }
        r->active_session_id = 0u;
    }
    pc_fusion_session_t *s = &r->slots[idx];
    int changed = (r->active_session_id != session_id || s->state != PC_FUSION_FOREGROUND);
    s->state = PC_FUSION_FOREGROUND;
    r->active_session_id = session_id;
    if (changed) r->lease_gen++;
    return 0;
}

/* 将指定会话退回后台（若持有前台租约则释放） */
static inline int pc_fusion_reg_background(pc_fusion_registry_t *r, uint32_t session_id) {
    if (!r) return -EINVAL;
    int idx = pc_fusion_reg_find_idx(r, session_id);
    if (idx < 0) {
        r->reject_invalid++;
        return -ENOENT;
    }
    pc_fusion_session_t *s = &r->slots[idx];
    if (r->active_session_id == session_id) {
        r->active_session_id = 0u;
        r->lease_gen++;
    }
    s->state = PC_FUSION_BACKGROUND;
    return 0;
}

/* 切换会话冻结/唤醒状态（frozen=1 释放前台租约；frozen=0 回到 BACKGROUND） */
static inline int pc_fusion_reg_set_frozen(pc_fusion_registry_t *r, uint32_t session_id, int frozen) {
    if (!r) return -EINVAL;
    int idx = pc_fusion_reg_find_idx(r, session_id);
    if (idx < 0) {
        r->reject_invalid++;
        return -ENOENT;
    }
    pc_fusion_session_t *s = &r->slots[idx];
    if (frozen) {
        if (r->active_session_id == session_id) {
            r->active_session_id = 0u;
            r->lease_gen++;
        }
        s->state = PC_FUSION_FROZEN;
    } else if (s->state == PC_FUSION_FROZEN) {
        s->state = PC_FUSION_BACKGROUND;
    }
    return 0;
}

/* 更新会话元数据（task_id/flags/label）；绝不修改 reported_display_id */
static inline int pc_fusion_reg_update(pc_fusion_registry_t *r,
                                       uint32_t session_id,
                                       int has_task_id,
                                       int32_t host_task_id,
                                       int has_flags,
                                       uint32_t flags,
                                       const char *label) {
    if (!r) return -EINVAL;
    int idx = pc_fusion_reg_find_idx(r, session_id);
    if (idx < 0) {
        r->reject_invalid++;
        return -ENOENT;
    }
    if (has_flags && (flags & ~PC_FUSION_FLAG_MASK) != 0u) {
        r->reject_invalid++;
        return -EINVAL;
    }
    if (label && !pc_fusion_label_valid(label)) {
        r->reject_invalid++;
        return -EINVAL;
    }
    pc_fusion_session_t *s = &r->slots[idx];
    if (has_task_id) s->host_task_id = host_task_id;
    if (has_flags) s->flags = flags;
    if (label) {
        size_t n = strlen(label);
        memset(s->label, 0, sizeof s->label);
        memcpy(s->label, label, n + 1u);
    }
    s->reported_display_id = 0u;
    return 0;
}

/* 销毁会话并释放对应前台租约 */
static inline int pc_fusion_reg_destroy(pc_fusion_registry_t *r, uint32_t session_id) {
    if (!r) return -EINVAL;
    int idx = pc_fusion_reg_find_idx(r, session_id);
    if (idx < 0) {
        r->reject_invalid++;
        return -ENOENT;
    }
    if (r->active_session_id == session_id) {
        r->active_session_id = 0u;
        r->lease_gen++;
    }
    memset(&r->slots[idx], 0, sizeof r->slots[idx]);
    if (r->count > 0u) r->count--;
    return 0;
}

/* 清空全部会话但保留历史拒绝计数与代次单调递增 */
static inline void pc_fusion_reg_clear(pc_fusion_registry_t *r) {
    if (!r) return;
    if (r->active_session_id != 0u) r->lease_gen++;
    memset(r->slots, 0, sizeof r->slots);
    r->count = 0u;
    r->active_session_id = 0u;
}

#endif /* PC_FUSION_H */
