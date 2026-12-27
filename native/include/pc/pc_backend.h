/* PhantomCore M3-0b: 多后端抽象虚表与后端准入决策（C17，零外部依赖） */
#ifndef PC_BACKEND_H
#define PC_BACKEND_H

#include <stdint.h>
#include <string.h>
#include "pc/pc_probe.h"

/* 后端类型枚举（PHASE3_ARCH.md §4.2） */
typedef enum {
    PC_BACKEND_ULX_C17        = 0,  /* 默认主线：纯 C17 ULX + Seccomp-BPF + binderd */
    PC_BACKEND_GVISOR_SYSTRAP = 1   /* 双引擎高兼容后端：Apache-2.0 gVisor systrap */
} pc_backend_kind_e;

/* 启动模式枚举 */
typedef enum {
    PC_BACKEND_BOOT_NORMAL   = 0,   /* 常规 Guest 启动 */
    PC_BACKEND_BOOT_SELFTEST = 1    /* 沙箱内隔离自检模式 */
} pc_backend_boot_mode_e;

/* 后端准入/回落原因码 */
typedef enum {
    PC_BACKEND_REASON_DEFAULT_ULX      = 0,
    PC_BACKEND_REASON_GVISOR_SELECTED  = 1,
    PC_BACKEND_REASON_FALLBACK_PAGE    = 2,
    PC_BACKEND_REASON_FALLBACK_QUIRK   = 3,
    PC_BACKEND_REASON_FALLBACK_MISSING = 4,
    PC_BACKEND_REASON_FALLBACK_UNAUTH  = 5
} pc_backend_reason_e;

/* 后端选择结果快照 */
typedef struct pc_backend_decision {
    pc_backend_kind_e   requested;
    pc_backend_kind_e   selected;
    pc_backend_reason_e reason;
} pc_backend_decision_t;

typedef struct pc_backend_ctx pc_backend_ctx_t;

/* 统一多后端虚表（PHASE3_ARCH.md §4.2） */
typedef struct pc_backend_ops {
    pc_backend_kind_e kind;
    int  (*init)(pc_backend_ctx_t **out, const char *instance_dir, const pc_host_caps_t *caps);
    int  (*start_guest)(pc_backend_ctx_t *ctx, int boot_mode);
    int  (*pause_guest)(pc_backend_ctx_t *ctx);
    int  (*resume_guest)(pc_backend_ctx_t *ctx);
    int  (*stop_guest)(pc_backend_ctx_t *ctx, uint32_t timeout_ms);
    void (*destroy)(pc_backend_ctx_t *ctx);
} pc_backend_ops_t;

/* 解析启动参数或 Intent 传入的后端名；未知值一律归为默认 ULX */
static inline pc_backend_kind_e pc_backend_parse_name(const char *name) {
    if (!name || !*name) return PC_BACKEND_ULX_C17;
    if (strcmp(name, "gvisor") == 0 || strcmp(name, "gvisor_systrap") == 0) {
        return PC_BACKEND_GVISOR_SYSTRAP;
    }
    return PC_BACKEND_ULX_C17;
}

/* 后端类型可读名称 */
static inline const char *pc_backend_kind_name(pc_backend_kind_e kind) {
    return (kind == PC_BACKEND_GVISOR_SYSTRAP) ? "gvisor" : "ulx";
}

/* 准入/回落原因可读名称 */
static inline const char *pc_backend_reason_name(pc_backend_reason_e reason) {
    switch (reason) {
    case PC_BACKEND_REASON_DEFAULT_ULX:      return "default_ulx";
    case PC_BACKEND_REASON_GVISOR_SELECTED:  return "gvisor_selected";
    case PC_BACKEND_REASON_FALLBACK_PAGE:    return "fallback_page_size";
    case PC_BACKEND_REASON_FALLBACK_QUIRK:   return "fallback_quirk_blocked";
    case PC_BACKEND_REASON_FALLBACK_MISSING: return "fallback_binary_missing";
    case PC_BACKEND_REASON_FALLBACK_UNAUTH:  return "fallback_unauth";
    default:                                 return "unknown";
    }
}

/* 纯函数后端准入判断：默认 ULX；gVisor 需显式授权、产物就位、4KB 页且未命中高危怪癖 */
static inline pc_backend_decision_t pc_backend_select(pc_backend_kind_e requested,
                                                      const pc_host_caps_t *caps,
                                                      int gvisor_bin_present,
                                                      int allow_experimental) {
    pc_backend_decision_t d;
    d.requested = requested;
    d.selected = PC_BACKEND_ULX_C17;
    d.reason = PC_BACKEND_REASON_DEFAULT_ULX;
    if (requested != PC_BACKEND_GVISOR_SYSTRAP) {
        return d;
    }
    if (!allow_experimental) {
        d.reason = PC_BACKEND_REASON_FALLBACK_UNAUTH;
        return d;
    }
    if (!gvisor_bin_present) {
        d.reason = PC_BACKEND_REASON_FALLBACK_MISSING;
        return d;
    }
    if (!caps || caps->host_page_size != 4096u /* PC_ALLOW: gVisor arm64 4KB 页准入判断 */) {
        d.reason = PC_BACKEND_REASON_FALLBACK_PAGE;
        return d;
    }
    if (caps->quirk_blocked_aggressive != 0u) {
        d.reason = PC_BACKEND_REASON_FALLBACK_QUIRK;
        return d;
    }
    d.selected = PC_BACKEND_GVISOR_SYSTRAP;
    d.reason = PC_BACKEND_REASON_GVISOR_SELECTED;
    return d;
}

#endif
