/* PhantomCore M2-2: GPU 指令流与 AHB 槽位协议（小端，AArch64 自然对齐，§5.4） */
#ifndef PC_GPU_H
#define PC_GPU_H
#include <math.h>
#include <stdint.h>
#include <string.h>
#include "pc_poly.h"

#define PC_GPU_MAGIC        PC_POLY_GPU_MAGIC /* 运行时多态 GPU 协议魔数 */
#define PC_GPU_VERSION      1u
#define PC_GPU_MAX_PAYLOAD  (1u << 20)  /* 负载上限 1 MiB */
#define PC_GPU_SLOTS        3u          /* 三槽 AHB 池 */
#define PC_GPU_MAX_INFLIGHT 2u          /* 最多 2 帧在途 */
#define PC_GPU_MAX_DIM      8192u       /* 视口/裁剪尺寸安全上限 */

/* Guest <-> :gpu_slot 消息类型 */
enum pc_gpu_msg {
    PC_GPU_HELLO      = 1,
    PC_GPU_BACKEND    = 2,
    PC_GPU_CMDS       = 3,
    PC_GPU_PRESENT    = 4,
    PC_GPU_FRAME_DONE = 5,
    PC_GPU_ERROR      = 6,
    PC_GPU_VK_PRESENT = 7,
    PC_GPU_SET_PACE   = 8,
    PC_GPU_SET_SINK   = 9
};

/* GLES 3.0 最小指令子集（白名单） */
enum pc_gpu_op {
    PC_GL_VIEWPORT    = 1,
    PC_GL_ENABLE      = 2,
    PC_GL_DISABLE     = 3,
    PC_GL_SCISSOR     = 4,
    PC_GL_CLEAR_COLOR = 5,
    PC_GL_CLEAR       = 6
};

/* 后端标识 */
enum pc_gpu_backend_id {
    PC_GPU_BE_SHM  = 0,
    PC_GPU_BE_GLES = 1,
    PC_GPU_BE_VK   = 2
};

/* :gpu_slot <-> 主进程 gpu_out.sock 消息类型 */
enum pc_gpu_out_msg {
    PC_OUT_HELLO   = 1,
    PC_OUT_FRAME   = 2,
    PC_OUT_RELEASE = 3,
    PC_OUT_PACE    = 4,
    PC_OUT_SINK    = 5
};

/* 离屏渲染槽（OffscreenSink）模式与后台节流范围（M4-0a，PHASE4_ARCH.md §4.1） */
#define PC_GPU_SINK_MIN_BG_HZ     1u
#define PC_GPU_SINK_DEFAULT_BG_HZ 1u
#define PC_GPU_SINK_MAX_BG_HZ     5u

enum pc_gpu_sink_mode {
    PC_SINK_DISPLAY   = 0, /* 正常上屏至宿主 SurfaceView */
    PC_SINK_OFFSCREEN = 1  /* 离屏槽排空模式（Surface 销毁或退后台） */
};

/* 高刷呈现节拍范围（M3-0c，PHASE3_ARCH.md §4.3） */
#define PC_GPU_PACE_MIN_HZ      30u
#define PC_GPU_PACE_MAX_HZ      185u
#define PC_GPU_PACE_DEFAULT_HZ  30u
#define PC_GPU_PACE_SAFE_MAX_HZ 60u

/* 常用 GL 常量（避免协议头文件依赖 GL 头文件） */
#define PC_GL_SCISSOR_TEST_VAL      0x0C11u
#define PC_GL_COLOR_BUFFER_BIT_VAL  0x00004000u

typedef struct pc_gpu_hdr {
    uint32_t magic;
    uint16_t version;
    uint16_t type;
    uint32_t seq;
    uint32_t len;     /* 头之后的负载字节数，上限 PC_GPU_MAX_PAYLOAD */
    int32_t  status;
    uint32_t n_fds;
} pc_gpu_hdr_t;

/* 浮点参数按位存入 arg[]，通过 memcpy 互转避免严格别名问题 */
typedef struct pc_gpu_cmd {
    uint16_t op;
    uint16_t argc;
    uint32_t arg[4];
} pc_gpu_cmd_t;

typedef struct pc_gpu_frame {
    uint64_t frame_seq;
    uint64_t guest_mono_ns;
    uint32_t slot;
    uint32_t width;
    uint32_t height;
    uint32_t crc32;   /* 仅抽样帧非 0，其余帧为 0 */
} pc_gpu_frame_t;

/* PC_GPU_BACKEND 应答负载（附带会话起始 seq，保证重启 pc_gfxdemo 后 seq 递增） */
typedef struct pc_gpu_backend_info {
    uint32_t backend_id;
    uint32_t width;
    uint32_t height;
    uint32_t slots;
    uint64_t start_seq;
} pc_gpu_backend_info_t;

/* PC_OUT_FRAME 扩展标志：bit0 表示随消息附带 AHB 句柄，bit1 表示附带 acquire fence */
#define PC_OUT_FLAG_HAS_AHB    1u
#define PC_OUT_FLAG_HAS_FENCE  2u

/* :gpu_slot -> 主进程 gpu_out.sock 帧通知负载 */
typedef struct pc_gpu_out_frame {
    pc_gpu_frame_t frame;
    uint64_t session_id;
    uint32_t flags;
    uint32_t reserved;
} pc_gpu_out_frame_t;

/* 主进程 -> :gpu_slot 槽位归还负载（可附带 release fence fd） */
typedef struct pc_gpu_out_release {
    uint32_t slot;
    uint32_t has_fence;
    uint64_t frame_seq;
} pc_gpu_out_release_t;

/* Guest -> :gpu_slot Vulkan 帧呈现请求（携带 gfxstream 宿主 VkImage 句柄） */
typedef struct pc_gpu_vk_present {
    pc_gpu_frame_t frame;
    uint64_t guest_vk_image;
} pc_gpu_vk_present_t;

/* 高刷呈现节拍消息负载（M3-0c，PHASE3_ARCH.md §4.3） */
typedef struct pc_gpu_pace {
    uint32_t target_hz;   /* 请求档位：30 / 60 / 90 / 120 / 144 / 185 */
    uint32_t clamped_hz;  /* 经宿主 Display.Mode 物理上限钳制后的实际档位 */
    uint64_t interval_ns; /* 1000000000ULL / clamped_hz */
} pc_gpu_pace_t;

/* 离屏渲染槽切换消息负载（M4-0a，PHASE4_ARCH.md §4.1） */
typedef struct pc_gpu_sink {
    uint32_t mode;       /* enum pc_gpu_sink_mode */
    uint32_t max_bg_hz;  /* 后台节流上限（默认 1Hz，范围 1..5Hz） */
    uint32_t session_id; /* 融合会话 ID，0 表示默认主会话 */
    uint32_t flags;      /* 保留位，须为 0 */
} pc_gpu_sink_t;

_Static_assert(sizeof(pc_gpu_hdr_t) == 24, "pc_gpu_hdr_t abi");
_Static_assert(sizeof(pc_gpu_cmd_t) == 20, "pc_gpu_cmd_t abi");
_Static_assert(sizeof(pc_gpu_frame_t) == 32, "pc_gpu_frame_t abi");
_Static_assert(sizeof(pc_gpu_backend_info_t) == 24, "pc_gpu_backend_info_t abi");
_Static_assert(sizeof(pc_gpu_out_frame_t) == 48, "pc_gpu_out_frame_t abi");
_Static_assert(sizeof(pc_gpu_out_release_t) == 16, "pc_gpu_out_release_t abi");
_Static_assert(sizeof(pc_gpu_vk_present_t) == 40, "pc_gpu_vk_present_t abi");
_Static_assert(sizeof(pc_gpu_pace_t) == 16, "pc_gpu_pace_t abi");
_Static_assert(sizeof(pc_gpu_sink_t) == 16, "pc_gpu_sink_t abi");

/* 规范化离屏槽参数（将后台节流率钳制在 1..5Hz） */
static inline pc_gpu_sink_t pc_gpu_normalize_sink(uint32_t mode, uint32_t max_bg_hz, uint32_t session_id) {
    pc_gpu_sink_t s;
    s.mode = (mode == (uint32_t)PC_SINK_OFFSCREEN) ? (uint32_t)PC_SINK_OFFSCREEN : (uint32_t)PC_SINK_DISPLAY;
    if (max_bg_hz < PC_GPU_SINK_MIN_BG_HZ) max_bg_hz = PC_GPU_SINK_DEFAULT_BG_HZ;
    if (max_bg_hz > PC_GPU_SINK_MAX_BG_HZ) max_bg_hz = PC_GPU_SINK_MAX_BG_HZ;
    s.max_bg_hz = max_bg_hz;
    s.session_id = session_id;
    s.flags = 0u;
    return s;
}

/* 严格校验离屏槽消息字段边界 */
static inline int pc_gpu_validate_sink(const pc_gpu_sink_t *s) {
    if (!s) return -1;
    if (s->mode > (uint32_t)PC_SINK_OFFSCREEN) return -2;
    if (s->flags != 0u) return -3;
    if (s->max_bg_hz > PC_GPU_SINK_MAX_BG_HZ) return -4;
    if (s->mode == (uint32_t)PC_SINK_OFFSCREEN && s->max_bg_hz < PC_GPU_SINK_MIN_BG_HZ) return -5;
    return 0;
}

/* 返回后台离屏槽节流间隔（纳秒）；前台 DISPLAY 模式返回 0 */
static inline uint64_t pc_gpu_sink_bg_interval_ns(const pc_gpu_sink_t *s) {
    if (!s || s->mode != (uint32_t)PC_SINK_OFFSCREEN) return 0ull;
    uint32_t hz = s->max_bg_hz;
    if (hz < PC_GPU_SINK_MIN_BG_HZ) hz = PC_GPU_SINK_DEFAULT_BG_HZ;
    if (hz > PC_GPU_SINK_MAX_BG_HZ) hz = PC_GPU_SINK_MAX_BG_HZ;
    return 1000000000ull / (uint64_t)hz;
}

/* 按宿主物理刷新率上限与怪癖标志钳制目标帧率，禁止虚报超限档位 */
static inline pc_gpu_pace_t pc_gpu_clamp_pace(uint32_t target_hz,
                                              uint32_t max_supported_hz,
                                              int disable_high_refresh) {
    uint32_t req = (target_hz == 0u) ? PC_GPU_PACE_DEFAULT_HZ : target_hz;
    if (req > PC_GPU_PACE_MAX_HZ) req = PC_GPU_PACE_MAX_HZ;
    uint32_t cap = (max_supported_hz < PC_GPU_PACE_MIN_HZ) ? PC_GPU_PACE_SAFE_MAX_HZ : max_supported_hz;
    if (cap > PC_GPU_PACE_MAX_HZ) cap = PC_GPU_PACE_MAX_HZ;
    if (disable_high_refresh != 0 && cap > PC_GPU_PACE_SAFE_MAX_HZ) {
        cap = PC_GPU_PACE_SAFE_MAX_HZ;
    }
    uint32_t clamped = (req > cap) ? cap : req;
    if (clamped < 1u) clamped = 1u;
    pc_gpu_pace_t p;
    p.target_hz = req;
    p.clamped_hz = clamped;
    p.interval_ns = 1000000000ull / (uint64_t)clamped;
    return p;
}

/* 校验节拍参数字段一致性与边界 */
static inline int pc_gpu_validate_pace(const pc_gpu_pace_t *p) {
    if (!p) return -1;
    if (p->target_hz < 1u || p->target_hz > PC_GPU_PACE_MAX_HZ) return -2;
    if (p->clamped_hz < 1u || p->clamped_hz > p->target_hz) return -3;
    if (p->interval_ns != 1000000000ull / (uint64_t)p->clamped_hz) return -4;
    return 0;
}

static inline uint32_t pc_gpu_f2u(float v) {
    uint32_t u = 0;
    memcpy(&u, &v, sizeof u);
    return u;
}

static inline float pc_gpu_u2f(uint32_t u) {
    float v = 0.0f;
    memcpy(&v, &u, sizeof v);
    return v;
}

/* 校验单条 GL 指令白名单、参数个数与数值范围；合法返回 0，非法返回负数 */
static inline int pc_gpu_validate_cmd(const pc_gpu_cmd_t *c) {
    if (!c) return -1;
    switch (c->op) {
    case PC_GL_VIEWPORT:
    case PC_GL_SCISSOR:
        if (c->argc != 4) return -2;
        if (c->arg[0] > PC_GPU_MAX_DIM || c->arg[1] > PC_GPU_MAX_DIM ||
            c->arg[2] > PC_GPU_MAX_DIM || c->arg[3] > PC_GPU_MAX_DIM) {
            return -3;
        }
        return 0;
    case PC_GL_ENABLE:
    case PC_GL_DISABLE:
        if (c->argc != 1) return -2;
        if (c->arg[0] != PC_GL_SCISSOR_TEST_VAL) return -4;
        return 0;
    case PC_GL_CLEAR_COLOR:
        if (c->argc != 4) return -2;
        for (int i = 0; i < 4; i++) {
            float f = pc_gpu_u2f(c->arg[i]);
            if (!isfinite(f) || f < 0.0f || f > 1.0f) return -5;
        }
        return 0;
    case PC_GL_CLEAR:
        if (c->argc != 1) return -2;
        if (c->arg[0] != PC_GL_COLOR_BUFFER_BIT_VAL) return -4;
        return 0;
    default:
        return -6;
    }
}

/* 校验消息头魔数、版本与负载长度 */
static inline int pc_gpu_validate_hdr(const pc_gpu_hdr_t *h) {
    if (!h) return -1;
    if (h->magic != PC_GPU_MAGIC) return -2;
    if (h->version != PC_GPU_VERSION) return -3;
    if (h->len > PC_GPU_MAX_PAYLOAD) return -4;
    if (h->n_fds > 2u) return -5;
    return 0;
}

#endif
