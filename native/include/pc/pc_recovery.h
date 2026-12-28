/* PhantomCore M3-2b: 事务级 Recovery v3 状态机、回滚保留策略与路径校验单头接口（纯 C17）。 */
#ifndef PC_RECOVERY_H
#define PC_RECOVERY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 事务状态机枚举（与 RecoveryManager.kt 严格对应） */
typedef enum pc_rec_state {
    PC_REC_STAGING     = 0,
    PC_REC_VERIFYING   = 1,
    PC_REC_APPLYING    = 2,
    PC_REC_COMMITTED   = 3,
    PC_REC_ROLLED_BACK = 4,
    PC_REC_FAILED      = 5
} pc_rec_state_t;

/* 自动清理阈值：超过 7 天、至少 3 次成功冷启、最近一次冷启成功、且仅在停机阶段执行 */
#define PC_REC_RETENTION_MAX_AGE_MS (7ULL * 24ULL * 3600ULL * 1000ULL)
#define PC_REC_MIN_COLD_BOOTS       3u

/* 校验状态转移是否符合 STAGING -> VERIFYING -> APPLYING -> COMMITTED / ROLLED_BACK -> FAILED */
static inline int pc_rec_transition_ok(pc_rec_state_t from, pc_rec_state_t to) {
    if (from == PC_REC_STAGING && (to == PC_REC_VERIFYING || to == PC_REC_ROLLED_BACK)) return 1;
    if (from == PC_REC_VERIFYING && (to == PC_REC_APPLYING || to == PC_REC_ROLLED_BACK)) return 1;
    if (from == PC_REC_APPLYING && (to == PC_REC_COMMITTED || to == PC_REC_ROLLED_BACK)) return 1;
    if (from == PC_REC_ROLLED_BACK && to == PC_REC_FAILED) return 1;
    return 0;
}

/* 判断启动时该事务状态是否属于未完成中断事务、须立即自动回滚至基线 */
static inline int pc_rec_needs_boot_rollback(pc_rec_state_t state) {
    return (state == PC_REC_STAGING || state == PC_REC_VERIFYING || state == PC_REC_APPLYING) ? 1 : 0;
}

/* 判定指定回滚快照是否允许自动清理（pinnedByUser 恒保留） */
static inline int pc_rec_should_prune_backup(uint64_t created_ms, uint64_t now_ms,
                                             int pinned_by_user,
                                             uint32_t successful_cold_boots,
                                             int last_boot_succeeded,
                                             int is_shutdown) {
    if (!is_shutdown) return 0;
    if (pinned_by_user) return 0;
    if (!last_boot_succeeded) return 0;
    if (successful_cold_boots < PC_REC_MIN_COLD_BOOTS) return 0;
    if (now_ms <= created_ms) return 0;
    return ((now_ms - created_ms) > PC_REC_RETENTION_MAX_AGE_MS) ? 1 : 0;
}

/* 校验实例 ID：仅允许 [A-Za-z0-9._-]，长度 1..64，禁止以 '.' 开头 */
static inline int pc_rec_instance_id_ok(const char *id) {
    if (!id || id[0] == '\0' || id[0] == '.') return 0;
    size_t len = 0u;
    for (; id[len] != '\0'; len++) {
        char c = id[len];
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return 0;
        if (len >= 64u) return 0;
    }
    return (len >= 1u && len <= 64u) ? 1 : 0;
}

/* 校验补丁目标 Guest 路径：须为绝对路径，禁止 '..'、控制字符及 /proc /sys /dev 伪目录 */
static inline int pc_rec_guest_path_ok(const char *path) {
    if (!path || path[0] != '/' || path[1] == '\0') return 0;
    size_t len = 0u;
    for (; path[len] != '\0'; len++) {
        unsigned char c = (unsigned char)path[len];
        if (c < 0x21u || c > 0x7Eu || c == '\\') return 0;
        if (path[len] == '/' && path[len + 1] == '.' && path[len + 2] == '.' &&
            (path[len + 3] == '\0' || path[len + 3] == '/')) {
            return 0;
        }
        if (len >= 255u) return 0;
    }
    if (len < 2u || path[len - 1u] == '/') return 0;
    if ((len >= 5u && path[1] == 'p' && path[2] == 'r' && path[3] == 'o' && path[4] == 'c' &&
         (len == 5u || path[5] == '/')) ||
        (len >= 4u && path[1] == 's' && path[2] == 'y' && path[3] == 's' &&
         (len == 4u || path[4] == '/')) ||
        (len >= 4u && path[1] == 'd' && path[2] == 'e' && path[3] == 'v' &&
         (len == 4u || path[4] == '/'))) {
        return 0;
    }
    return 1;
}

#ifdef __cplusplus
}
#endif

#endif /* PC_RECOVERY_H */
