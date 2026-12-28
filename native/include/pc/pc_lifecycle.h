/* PhantomCore Phase 4 (M4-0b): 进程生命周期与空闲 SIGSTOP/SIGCONT 冻结协议（架构 4.2 节） */
#ifndef PC_LIFECYCLE_H
#define PC_LIFECYCLE_H

#include <errno.h>
#include <stdint.h>
#include <string.h>

/* 后台空闲冻结默认超时（q4-1 拍板 A：30s，QA 允许 5..300s 可配） */
#define PC_LIFECYCLE_IDLE_MIN_MS     5000u
#define PC_LIFECYCLE_IDLE_DEFAULT_MS 30000u
#define PC_LIFECYCLE_IDLE_MAX_MS     300000u

/* 冻结/唤醒状态同步等待上限（毫秒） */
#define PC_LIFECYCLE_STOP_WAIT_MS    50u
#define PC_LIFECYCLE_RESUME_WAIT_MS  100u

enum pc_freeze_action {
    PC_FREEZE_RESUME = 0, /* 发送 SIGCONT 唤醒 */
    PC_FREEZE_STOP   = 1, /* 发送 SIGSTOP 冻结 */
    PC_FREEZE_SWEEP  = 2  /* 停机前全量 SIGCONT 清理 */
};

enum pc_lifecycle_proc_state {
    PC_LC_RUNNING   = 0,
    PC_LC_STOPPED   = 1,
    PC_LC_PROTECTED = 2,
    PC_LC_EXITED    = 3
};

typedef struct pc_freeze_req {
    int32_t  vpid;            /* 目标虚拟 PID */
    uint32_t action;          /* enum pc_freeze_action */
    uint64_t host_starttime;  /* 期望的 /proc/<pid>/stat 第 22 字段 */
    uint32_t idle_timeout_ms; /* 仅自动策略使用：5000..300000ms，默认 30000ms */
    uint32_t flags;           /* 保留位，须为 0 */
} pc_freeze_req_t;

typedef struct pc_lifecycle_state {
    int32_t  vpid;
    int32_t  host_pid;
    uint64_t host_starttime;
    uint32_t state;          /* 0=RUNNING, 1=STOPPED, 2=PROTECTED, 3=EXITED */
    uint32_t protected_flag; /* 1=核心守护豁免，严禁冻结 */
    uint64_t last_active_ns; /* 最近一次活跃单调时钟戳 */
} pc_lifecycle_state_t;

_Static_assert(sizeof(pc_freeze_req_t) == 24, "pc_freeze_req_t abi");
_Static_assert(sizeof(pc_lifecycle_state_t) == 32, "pc_lifecycle_state_t abi");

/* 判定可执行路径是否为不可变核心守护豁免项（1=豁免禁冻，0=允许冻结） */
static inline int pc_lifecycle_is_protected_exe(int32_t vpid, const char *exe) {
    if (vpid <= 1) return 1;
    if (!exe || exe[0] == '\0') return 1;
    const char *base = strrchr(exe, '/');
    base = base ? (base + 1) : exe;
    if (base[0] == '\0') return 1;
    static const char *const k_exempt[] = {
        "guest_init",
        "servicemanager",
        "pc_testservice",
        "pc_codecd",
        "binderd",
        "libphantom_binderd.so",
        "libphantom_init.so",
        "sh",
        "mksh"
    };
    for (size_t i = 0; i < sizeof(k_exempt) / sizeof(k_exempt[0]); i++) {
        if (strcmp(base, k_exempt[i]) == 0) return 1;
    }
    return 0;
}

/* 解析无符号十进制字段，拒绝非数字与溢出 */
static inline int pc_lifecycle_parse_u64_token(const char **pp, uint64_t *out) {
    const char *p = *pp;
    while (*p == ' ') p++;
    if (*p < '0' || *p > '9') return -1;
    uint64_t val = 0u;
    while (*p >= '0' && *p <= '9') {
        uint64_t d = (uint64_t)(*p - '0');
        if (val > (UINT64_MAX - d) / 10u) return -1;
        val = val * 10u + d;
        p++;
    }
    if (*p != ' ' && *p != '\0' && *p != '\n' && *p != '\r') return -1;
    *pp = p;
    *out = val;
    return 0;
}

/* 跳过一个以空格分隔的字段 */
static inline int pc_lifecycle_skip_token(const char **pp) {
    const char *p = *pp;
    while (*p == ' ') p++;
    if (*p == '\0' || *p == '\n' || *p == '\r') return -1;
    while (*p != '\0' && *p != ' ' && *p != '\n' && *p != '\r') p++;
    *pp = p;
    return 0;
}

/* 解析 /proc/<pid>/stat 单行文本：定位最后一个 ')'，提取状态字符、utime+stime 与第 22 字段 starttime */
static inline int pc_lifecycle_parse_proc_stat(const char *stat_line,
                                               char *out_state,
                                               uint64_t *out_ticks,
                                               uint64_t *out_starttime) {
    if (!stat_line) return -1;
    const char *rp = strrchr(stat_line, ')');
    if (!rp || rp == stat_line) return -1;
    const char *p = rp + 1;
    while (*p == ' ') p++;
    if (*p == '\0' || *p == '\n' || *p == '\r') return -1;
    char st = *p++;
    if (*p != ' ' && *p != '\0' && *p != '\n' && *p != '\r') return -1;
    /* 当前刚读完第 3 字段 state，跳过第 4..13 字段（共 10 个） */
    for (int f = 4; f <= 13; f++) {
        if (pc_lifecycle_skip_token(&p) != 0) return -1;
    }
    uint64_t utime = 0u, stime = 0u;
    if (pc_lifecycle_parse_u64_token(&p, &utime) != 0) return -1;
    if (pc_lifecycle_parse_u64_token(&p, &stime) != 0) return -1;
    /* 跳过第 16..21 字段（共 6 个），再读第 22 字段 starttime */
    for (int f = 16; f <= 21; f++) {
        if (pc_lifecycle_skip_token(&p) != 0) return -1;
    }
    uint64_t starttime = 0u;
    if (pc_lifecycle_parse_u64_token(&p, &starttime) != 0) return -1;
    if (out_state) *out_state = st;
    if (out_ticks) *out_ticks = utime + stime;
    if (out_starttime) *out_starttime = starttime;
    return 0;
}

/* 校验冻结控制请求合法性（返回 0 或 -EINVAL） */
static inline int pc_lifecycle_validate_freeze_req(const pc_freeze_req_t *req) {
    if (!req) return -EINVAL;
    if (req->flags != 0u) return -EINVAL;
    if (req->action > (uint32_t)PC_FREEZE_SWEEP) return -EINVAL;
    if (req->idle_timeout_ms != 0u &&
        (req->idle_timeout_ms < PC_LIFECYCLE_IDLE_MIN_MS ||
         req->idle_timeout_ms > PC_LIFECYCLE_IDLE_MAX_MS)) {
        return -EINVAL;
    }
    if (req->action != (uint32_t)PC_FREEZE_SWEEP) {
        if (req->vpid <= 0) return -EINVAL;
        if (req->action == (uint32_t)PC_FREEZE_STOP && req->host_starttime == 0u) {
            return -EINVAL;
        }
    }
    return 0;
}

/* 裁剪自动冻结超时到合法区间 [5000, 300000]；0 返回默认 30000ms */
static inline uint32_t pc_lifecycle_clamp_idle_ms(uint32_t ms) {
    if (ms == 0u) return PC_LIFECYCLE_IDLE_DEFAULT_MS;
    if (ms < PC_LIFECYCLE_IDLE_MIN_MS) return PC_LIFECYCLE_IDLE_MIN_MS;
    if (ms > PC_LIFECYCLE_IDLE_MAX_MS) return PC_LIFECYCLE_IDLE_MAX_MS;
    return ms;
}

/* 判定某进程在当前策略下是否应当触发自动 SIGSTOP */
static inline int pc_lifecycle_should_auto_freeze(int in_bg,
                                                  int disable_auto_freeze,
                                                  int is_protected,
                                                  int is_stopped,
                                                  uint64_t bg_elapsed_ms,
                                                  uint32_t idle_timeout_ms) {
    if (!in_bg || disable_auto_freeze || is_protected || is_stopped) return 0;
    uint32_t limit = pc_lifecycle_clamp_idle_ms(idle_timeout_ms);
    return bg_elapsed_ms >= (uint64_t)limit ? 1 : 0;
}

#endif /* PC_LIFECYCLE_H */
