/* PhantomCore M2-3: 媒体与基础外设公共协议及无锁环形缓冲（C17，小端，AArch64 自然对齐，§6.1–§6.5） */
#ifndef PC_HW_H
#define PC_HW_H
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "pc_poly.h"

#define PC_HW_MAGIC            PC_POLY_HW_MAGIC /* 运行时多态 HW 协议魔数 */
#define PC_HW_VERSION          1u
#define PC_HW_MAX_FDS          4u
#define PC_HW_MAX_MSG          4608u       /* PC_ALLOW: 控制消息上限（含 IME 头与 4096 B 文本），与页大小无关 */
#define PC_RING_MAGIC          PC_POLY_RING_MAGIC /* 运行时多态环形缓冲魔数 */
#define PC_HW_MAX_CONNS        16u
#define PC_HW_MAX_INFLIGHT_FDS 8u

#define PC_CODEC_FLAG_FORCE_SW 1u          /* 测试开关：强制走宿主软解 */
#define PC_CODEC_BUF_CSD       1u          /* 编解码配置参数（SPS/PPS/VPS） */
#define PC_CODEC_BUF_EOS       2u          /* 流结束标志 */
#define PC_INPUT_ROLE_SUBSCRIBER 1u        /* 触控订阅端（Guest） */
#define PC_INPUT_ROLE_SOURCE     2u        /* 触控事件源（宿主主进程） */
#define PC_IME_ROLE_SUBSCRIBER   1u        /* IME 订阅端（Guest） */
#define PC_IME_ROLE_SOURCE       2u        /* IME 事件源（宿主主进程） */
#define PC_IME_MAX_TEXT_BYTES    4096u     /* PC_ALLOW: IME 单次提交文本上限，与页大小无关 */

/* 通道枚举 */
enum pc_hw_channel {
    PC_CH_CODEC  = 1,
    PC_CH_AUDIO  = 2,
    PC_CH_SENSOR = 3,
    PC_CH_INPUT  = 4,
    PC_CH_IME    = 5,
    PC_CH_BRIDGE = 6
};

/* 消息类型枚举 */
enum pc_hw_type {
    PC_HW_HELLO          = 1,
    PC_HW_OPEN           = 2,
    PC_HW_OPENED         = 3,
    PC_HW_CLOSE          = 4,
    PC_HW_ERROR          = 5,
    PC_HW_STATS          = 6,

    PC_CODEC_LIST        = 16,
    PC_CODEC_LIST_REPLY  = 17,
    PC_CODEC_INPUT       = 18,
    PC_CODEC_INPUT_DONE  = 19,
    PC_CODEC_OUTPUT      = 20,
    PC_CODEC_OUTPUT_DONE = 21,
    PC_CODEC_EOS         = 22,

    PC_AUDIO_KICK        = 32,
    PC_AUDIO_DRAIN       = 33,
    PC_AUDIO_DRAINED     = 34,

    PC_SENSOR_KICK       = 48,

    PC_INPUT_EVENT       = 64,

    PC_IME_EVENT         = 80,
    PC_IME_ACK           = 81,

    PC_BRIDGE_NOTIFY_POST   = 96,
    PC_BRIDGE_NOTIFY_CANCEL = 97,
    PC_BRIDGE_INTENT_OPEN   = 98,
    PC_BRIDGE_INTENT_SHARE  = 99,
    PC_BRIDGE_REPLY         = 100
};

/* 错误码枚举 */
enum pc_hw_status {
    PC_HW_OK            = 0,
    PC_HW_E_PROTO       = -1,
    PC_HW_E_VERSION     = -2,
    PC_HW_E_SIZE        = -3,
    PC_HW_E_FD          = -4,
    PC_HW_E_NOMEM       = -5,
    PC_HW_E_UNSUPPORTED = -6,
    PC_HW_E_DEVICE      = -7,
    PC_HW_E_TIMEOUT     = -8,
    PC_HW_E_LIMIT       = -9,
    PC_HW_E_PEER_GONE   = -10
};

/* 视频编码格式 */
enum pc_mime {
    PC_MIME_AVC  = 1,
    PC_MIME_HEVC = 2
};

/* 传感器类型 */
enum pc_sensor_kind {
    PC_SENSOR_ACCEL = 1,
    PC_SENSOR_GYRO  = 2
};

/* 触控动作 */
enum pc_touch_action {
    PC_TOUCH_DOWN   = 0,
    PC_TOUCH_UP     = 1,
    PC_TOUCH_MOVE   = 2,
    PC_TOUCH_CANCEL = 3
};

/* 控制消息头（24 字节，无隐式填充） */
typedef struct pc_hw_hdr {
    uint32_t magic;
    uint16_t version;
    uint16_t type;
    uint16_t channel;
    uint16_t n_fds;
    uint32_t seq;
    uint32_t len;     /* 头之后的负载字节数 */
    int32_t  status;
} pc_hw_hdr_t;

/* 单生产者单消费者无锁环形缓冲头（256 字节，位于共享内存首页） */
typedef struct pc_ring {
    uint32_t magic;
    uint32_t version;
    uint32_t data_off;   /* 按运行时页大小向上对齐 */
    uint32_t data_len;   /* 2 的幂且为页大小整数倍 */
    uint32_t elem_size;
    uint32_t reserved;
    _Alignas(64) _Atomic uint64_t head;     /* 生产者累计字节 */
    _Alignas(64) _Atomic uint64_t tail;     /* 消费者累计字节 */
    _Alignas(64) _Atomic uint64_t overrun;
    _Atomic uint64_t underrun;
} pc_ring_t;

/* Codec2 代理组件信息（144 字节） */
typedef struct pc_codec_info {
    char     name[64];       /* Guest 组件名 */
    char     host_name[64];  /* 宿主解码器名 */
    uint32_t mime;
    uint32_t hardware;       /* 1 硬件 / 0 软件 */
    uint32_t max_width;
    uint32_t max_height;
} pc_codec_info_t;

/* Codec2 打开请求（32 字节，随消息附带 1 个共享内存 fd） */
typedef struct pc_codec_open {
    uint32_t mime;
    uint32_t width;
    uint32_t height;
    uint32_t flags;          /* bit0: 强制软解 */
    uint32_t in_slots;
    uint32_t in_slot_size;
    uint32_t out_slots;
    uint32_t out_slot_size;
} pc_codec_open_t;

/* Codec2 缓冲描述符（40 字节） */
typedef struct pc_codec_buf {
    uint32_t slot;
    uint32_t size;
    int64_t  pts_us;
    uint32_t flags;          /* bit0 CSD, bit1 EOS */
    uint32_t width;
    uint32_t height;
    uint32_t stride;         /* 输出：裁剪后的紧排 NV12 行宽 */
    uint32_t frame_index;
    uint32_t reserved;
} pc_codec_buf_t;

/* 音频打开请求（16 字节，附带 1 个环形缓冲 shm fd） */
typedef struct pc_audio_open {
    uint32_t sample_rate;
    uint16_t channels;
    uint16_t format;         /* 1 = S16LE 交错 */
    uint32_t ring_bytes;
    uint32_t reserved;
} pc_audio_open_t;

/* 音频排空应答（32 字节） */
typedef struct pc_audio_drain {
    uint64_t frames_written;
    uint64_t frames_played;
    uint64_t xrun;
    uint64_t underrun;
} pc_audio_drain_t;

/* 传感器打开请求（16 字节） */
typedef struct pc_sensor_open {
    uint32_t kind_mask;
    uint32_t period_us;
    uint32_t ring_bytes;
    uint32_t reserved;
} pc_sensor_open_t;

/* 传感器样本（40 字节） */
typedef struct pc_sensor_sample {
    uint64_t seq;
    int64_t  host_ts_ns;
    uint32_t kind;
    uint32_t accuracy;
    float    v[3];
    uint32_t reserved;
} pc_sensor_sample_t;

/* 触控事件（48 字节） */
typedef struct pc_touch_event {
    uint64_t seq;
    int64_t  event_time_ns;
    uint32_t action;
    uint32_t pointer_id;
    int32_t  x;
    int32_t  y;
    float    view_x;
    float    view_y;
    uint32_t view_w;
    uint32_t view_h;
} pc_touch_event_t;

/* 传感器打开应答（16 字节，返回硬件最小采样间隔） */
typedef struct pc_sensor_opened {
    uint32_t accel_min_delay_us;
    uint32_t gyro_min_delay_us;
    uint32_t enabled_mask;
    uint32_t reserved;
} pc_sensor_opened_t;

/* 触控通道打开请求（8 字节，区分订阅端与事件源） */
typedef struct pc_input_open {
    uint32_t role;
    uint32_t reserved;
} pc_input_open_t;

/* 宿主 :hw_bridge 运行统计（32 字节） */
typedef struct pc_hw_stats {
    uint64_t open_fds;
    uint64_t active_conns;
    uint64_t total_msgs;
    uint64_t total_errors;
} pc_hw_stats_t;

_Static_assert(sizeof(pc_hw_hdr_t) == 24, "pc_hw_hdr_t abi");
_Static_assert(sizeof(pc_ring_t) == 256, "pc_ring_t abi");
_Static_assert(sizeof(pc_codec_info_t) == 144, "pc_codec_info_t abi");
_Static_assert(sizeof(pc_codec_open_t) == 32, "pc_codec_open_t abi");
_Static_assert(sizeof(pc_codec_buf_t) == 40, "pc_codec_buf_t abi");
_Static_assert(sizeof(pc_audio_open_t) == 16, "pc_audio_open_t abi");
_Static_assert(sizeof(pc_audio_drain_t) == 32, "pc_audio_drain_t abi");
_Static_assert(sizeof(pc_sensor_open_t) == 16, "pc_sensor_open_t abi");
_Static_assert(sizeof(pc_sensor_opened_t) == 16, "pc_sensor_opened_t abi");
_Static_assert(sizeof(pc_sensor_sample_t) == 40, "pc_sensor_sample_t abi");
_Static_assert(sizeof(pc_touch_event_t) == 48, "pc_touch_event_t abi");
_Static_assert(sizeof(pc_input_open_t) == 8, "pc_input_open_t abi");
_Static_assert(sizeof(pc_hw_stats_t) == 32, "pc_hw_stats_t abi");

/* 校验控制消息头魔数、版本、负载上限与附带 fd 数量 */
static inline int pc_hw_validate_hdr(const pc_hw_hdr_t *h) {
    if (!h) return PC_HW_E_PROTO;
    if (h->magic != PC_HW_MAGIC) return PC_HW_E_PROTO;
    if (h->version != PC_HW_VERSION) return PC_HW_E_VERSION;
    if (h->len > PC_HW_MAX_MSG) return PC_HW_E_SIZE;
    if (h->n_fds > PC_HW_MAX_FDS) return PC_HW_E_FD;
    return PC_HW_OK;
}

/* 初始化共享内存环形缓冲头：要求 data_len 为 2 的幂且是运行时页大小的整数倍 */
static inline int pc_ring_init(pc_ring_t *r, size_t page_size, uint32_t data_len, uint32_t elem_size) {
    if (!r || page_size == 0 || (page_size & (page_size - 1u)) != 0) return PC_HW_E_SIZE;
    if (data_len == 0 || (data_len & (data_len - 1u)) != 0) return PC_HW_E_SIZE;
    if ((data_len % (uint32_t)page_size) != 0) return PC_HW_E_SIZE;
    if (elem_size == 0 || elem_size > data_len) return PC_HW_E_SIZE;
    memset(r, 0, sizeof *r);
    r->magic = PC_RING_MAGIC;
    r->version = PC_HW_VERSION;
    r->data_off = (uint32_t)((sizeof(pc_ring_t) + page_size - 1u) & ~(page_size - 1u));
    r->data_len = data_len;
    r->elem_size = elem_size;
    atomic_init(&r->head, 0);
    atomic_init(&r->tail, 0);
    atomic_init(&r->overrun, 0);
    atomic_init(&r->underrun, 0);
    return PC_HW_OK;
}

/* 单生产者写入：空间不足时不覆盖，返回 0；成功写入 bytes 返回 bytes */
static inline uint32_t pc_ring_write(pc_ring_t *r, uint8_t *base, const void *src, uint32_t bytes) {
    if (!r || !base || !src || bytes == 0 || r->data_len == 0) return 0;
    uint64_t head = atomic_load_explicit(&r->head, memory_order_relaxed);
    uint64_t tail = atomic_load_explicit(&r->tail, memory_order_acquire);
    uint64_t used = head - tail;
    if (used > r->data_len || (uint64_t)bytes > (uint64_t)r->data_len - used) {
        return 0;
    }
    uint32_t mask = r->data_len - 1u;
    uint32_t pos = (uint32_t)(head & mask);
    uint32_t first = r->data_len - pos;
    if (first > bytes) first = bytes;
    uint8_t *data = base + r->data_off;
    memcpy(data + pos, src, first);
    if (bytes > first) {
        memcpy(data, (const uint8_t *)src + first, bytes - first);
    }
    atomic_store_explicit(&r->head, head + bytes, memory_order_release);
    return bytes;
}

/* 查询环形缓冲当前待读字节数 */
static inline uint64_t pc_ring_used(const pc_ring_t *r) {
    if (!r) return 0;
    uint64_t head = atomic_load_explicit(&r->head, memory_order_acquire);
    uint64_t tail = atomic_load_explicit(&r->tail, memory_order_acquire);
    return head >= tail ? head - tail : 0;
}

/* 单消费者读取：数据不足时返回 0；成功读取 bytes 返回 bytes */
static inline uint32_t pc_ring_read(pc_ring_t *r, const uint8_t *base, void *dst, uint32_t bytes) {
    if (!r || !base || !dst || bytes == 0 || r->data_len == 0) return 0;
    uint64_t tail = atomic_load_explicit(&r->tail, memory_order_relaxed);
    uint64_t head = atomic_load_explicit(&r->head, memory_order_acquire);
    uint64_t avail = head - tail;
    if (avail < (uint64_t)bytes) {
        return 0;
    }
    uint32_t mask = r->data_len - 1u;
    uint32_t pos = (uint32_t)(tail & mask);
    uint32_t first = r->data_len - pos;
    if (first > bytes) first = bytes;
    const uint8_t *data = base + r->data_off;
    memcpy(dst, data + pos, first);
    if (bytes > first) {
        memcpy((uint8_t *)dst + first, data, bytes - first);
    }
    atomic_store_explicit(&r->tail, tail + bytes, memory_order_release);
    return bytes;
}

/* M4-2a：宿主中文输入法桥接协议（PC_CH_IME = 5，架构 4.4 节） */
enum pc_ime_op {
    PC_IME_OP_COMPOSING = 1, /* 拼音/候选组合态文本 */
    PC_IME_OP_COMMIT    = 2, /* 确认提交文本（UTF-8 中文/Emoji） */
    PC_IME_OP_DELETE    = 3, /* 退格/选区删除 */
    PC_IME_OP_SELECTION = 4, /* 光标与选区变更 */
    PC_IME_OP_ACTION    = 5  /* 回车/搜索/发送等编辑器动作 */
};

typedef struct pc_ime_open {
    uint32_t role;     /* PC_IME_ROLE_SUBSCRIBER 或 PC_IME_ROLE_SOURCE */
    uint32_t reserved; /* 保留位，须为 0 */
} pc_ime_open_t;

typedef struct pc_ime_event {
    uint32_t session_id;
    uint16_t op;        /* enum pc_ime_op */
    uint16_t flags;     /* 保留位，须为 0 */
    int32_t  sel_start; /* 光标或选区起点（DELETE 时为 beforeLength） */
    int32_t  sel_end;   /* 光标或选区终点（DELETE 时为 afterLength） */
    uint32_t text_len;  /* 紧随头部之后的 UTF-8 字节长度（<= PC_IME_MAX_TEXT_BYTES） */
    uint32_t action_id; /* EditorInfo IME_ACTION_* */
} pc_ime_event_t;

typedef struct pc_ime_ack {
    uint32_t session_id;
    uint16_t op;
    uint16_t accepted; /* 1=已接受校验通过，0=已拒收 */
    int32_t  err_code; /* enum pc_hw_status */
    uint32_t reserved;
} pc_ime_ack_t;

_Static_assert(sizeof(pc_ime_open_t) == 8, "pc_ime_open_t abi");
_Static_assert(sizeof(pc_ime_event_t) == 24, "pc_ime_event_t abi");
_Static_assert(sizeof(pc_ime_ack_t) == 16, "pc_ime_ack_t abi");

/* 严格校验 RFC 3629 UTF-8 字节序列：拒绝 NUL(0x00)、过长编码、代理项、超 U+10FFFF 与截断 */
static inline int pc_ime_validate_utf8(const uint8_t *data, uint32_t len) {
    if (len > PC_IME_MAX_TEXT_BYTES) return PC_HW_E_SIZE;
    if (len == 0u) return PC_HW_OK;
    if (!data) return PC_HW_E_PROTO;
    uint32_t i = 0u;
    while (i < len) {
        uint8_t c0 = data[i];
        if (c0 == 0x00u) return PC_HW_E_PROTO; /* 禁内嵌 NUL 字节 */
        if (c0 < 0x80u) {
            i += 1u;
        } else if (c0 >= 0xC2u && c0 <= 0xDFu) {
            if (i + 2u > len) return PC_HW_E_PROTO;
            if ((data[i + 1u] & 0xC0u) != 0x80u) return PC_HW_E_PROTO;
            i += 2u;
        } else if (c0 >= 0xE0u && c0 <= 0xEFu) {
            if (i + 3u > len) return PC_HW_E_PROTO;
            uint8_t c1 = data[i + 1u];
            uint8_t c2 = data[i + 2u];
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u) return PC_HW_E_PROTO;
            if (c0 == 0xE0u && c1 < 0xA0u) return PC_HW_E_PROTO;
            if (c0 == 0xEDu && c1 >= 0xA0u) return PC_HW_E_PROTO;
            i += 3u;
        } else if (c0 >= 0xF0u && c0 <= 0xF4u) {
            if (i + 4u > len) return PC_HW_E_PROTO;
            uint8_t c1 = data[i + 1u];
            uint8_t c2 = data[i + 2u];
            uint8_t c3 = data[i + 3u];
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u || (c3 & 0xC0u) != 0x80u) return PC_HW_E_PROTO;
            if (c0 == 0xF0u && c1 < 0x90u) return PC_HW_E_PROTO;
            if (c0 == 0xF4u && c1 >= 0x90u) return PC_HW_E_PROTO;
            i += 4u;
        } else {
            return PC_HW_E_PROTO;
        }
    }
    return PC_HW_OK;
}

/* 校验单条 IME 事件头与紧随 UTF-8 文本负载 */
static inline int pc_ime_validate_event(const pc_ime_event_t *ev, const uint8_t *text, uint32_t payload_len) {
    if (!ev) return PC_HW_E_PROTO;
    if (ev->flags != 0u) return PC_HW_E_PROTO;
    if (ev->op < (uint16_t)PC_IME_OP_COMPOSING || ev->op > (uint16_t)PC_IME_OP_ACTION) return PC_HW_E_UNSUPPORTED;
    if (ev->text_len > PC_IME_MAX_TEXT_BYTES) return PC_HW_E_SIZE;
    if (payload_len != (uint32_t)sizeof(*ev) + ev->text_len) return PC_HW_E_SIZE;
    if (ev->op == (uint16_t)PC_IME_OP_DELETE ||
        ev->op == (uint16_t)PC_IME_OP_SELECTION ||
        ev->op == (uint16_t)PC_IME_OP_ACTION) {
        if (ev->text_len != 0u) return PC_HW_E_PROTO;
    }
    if (ev->op == (uint16_t)PC_IME_OP_DELETE || ev->op == (uint16_t)PC_IME_OP_SELECTION) {
        if (ev->sel_start < 0 || ev->sel_end < 0) return PC_HW_E_PROTO;
    }
    if (ev->text_len > 0u) {
        return pc_ime_validate_utf8(text, ev->text_len);
    }
    return PC_HW_OK;
}

/* M4-2b：宿主通知代理与受控 Intent 桥接协议（PC_CH_BRIDGE = 6，架构 4.5 节） */
#define PC_BRIDGE_MAX_NOTIFY_RATE  5u    /* 每秒最多投递 5 条通知 */
#define PC_BRIDGE_MAX_ACTIVE_NOTIF 16u   /* 单会话同时最多活跃 16 条通知 */
#define PC_BRIDGE_MAX_SESSIONS     4u
#define PC_BRIDGE_MAX_TITLE_BYTES  128u
#define PC_BRIDGE_MAX_BODY_BYTES   512u
#define PC_BRIDGE_MAX_URI_BYTES    1024u
#define PC_BRIDGE_MAX_MIME_BYTES   128u
#define PC_BRIDGE_KIND_OPEN_URI    1u
#define PC_BRIDGE_KIND_SHARE_FILE  2u

typedef struct pc_bridge_notify {
    uint32_t session_id;
    uint32_t notify_id;
    uint16_t title_len; /* <= 128 B */
    uint16_t body_len;  /* <= 512 B */
    uint32_t flags;     /* 保留位，须为 0 */
} pc_bridge_notify_t;

typedef struct pc_bridge_intent {
    uint32_t session_id;
    uint16_t kind;     /* 1=OPEN_URI, 2=SHARE_FILE */
    uint16_t uri_len;  /* <= 1024 B */
    uint32_t mime_len; /* <= 128 B */
    uint32_t flags;    /* 保留位，须为 0 */
} pc_bridge_intent_t;

typedef struct pc_bridge_reply {
    uint32_t session_id;
    uint16_t op;
    uint16_t accepted; /* 1=通过并执行，0=已拒收 */
    int32_t  err_code; /* enum pc_hw_status */
    uint32_t reserved;
} pc_bridge_reply_t;

_Static_assert(sizeof(pc_bridge_notify_t) == 16, "pc_bridge_notify_t abi");
_Static_assert(sizeof(pc_bridge_intent_t) == 16, "pc_bridge_intent_t abi");
_Static_assert(sizeof(pc_bridge_reply_t) == 16, "pc_bridge_reply_t abi");

/* 单会话通知限流与活跃 ID 追踪器（0..4 共 5 个槽位） */
typedef struct pc_bridge_notif_bucket {
    uint64_t rate_ts[PC_BRIDGE_MAX_NOTIFY_RATE];
    uint32_t active_ids[PC_BRIDGE_MAX_ACTIVE_NOTIF];
    uint8_t  active_used[PC_BRIDGE_MAX_ACTIVE_NOTIF];
} pc_bridge_notif_bucket_t;

typedef struct pc_bridge_notif_limiter {
    pc_bridge_notif_bucket_t b[PC_BRIDGE_MAX_SESSIONS + 1u];
} pc_bridge_notif_limiter_t;

static inline void pc_bridge_notif_limiter_init(pc_bridge_notif_limiter_t *lim) {
    if (!lim) return;
    memset(lim, 0, sizeof *lim);
}

static inline int pc_bridge_notif_try_post(pc_bridge_notif_limiter_t *lim,
                                           uint32_t session_id,
                                           uint32_t notify_id,
                                           uint64_t now_ns,
                                           int *out_inserted_slot) {
    if (out_inserted_slot) *out_inserted_slot = -1;
    if (!lim || session_id > PC_BRIDGE_MAX_SESSIONS) return PC_HW_E_PROTO;
    pc_bridge_notif_bucket_t *bk = &lim->b[session_id];
    const uint64_t window_ns = 1000000000ull;

    /* 1. 滑动 1 秒窗口速率限制（<= 5 条/秒） */
    int free_rate = -1;
    for (uint32_t i = 0u; i < PC_BRIDGE_MAX_NOTIFY_RATE; i++) {
        if (bk->rate_ts[i] == 0u || now_ns < bk->rate_ts[i] || (now_ns - bk->rate_ts[i]) >= window_ns) {
            free_rate = (int)i;
            break;
        }
    }
    if (free_rate < 0) return PC_HW_E_LIMIT;

    /* 2. 活跃通知上限（<= 16 条，更新同 ID 不占新槽位） */
    int existing = -1;
    int free_active = -1;
    for (uint32_t i = 0u; i < PC_BRIDGE_MAX_ACTIVE_NOTIF; i++) {
        if (bk->active_used[i] && bk->active_ids[i] == notify_id) {
            existing = (int)i;
            break;
        }
        if (!bk->active_used[i] && free_active < 0) {
            free_active = (int)i;
        }
    }
    if (existing < 0) {
        if (free_active < 0) return PC_HW_E_LIMIT;
        bk->active_used[free_active] = 1u;
        bk->active_ids[free_active] = notify_id;
        if (out_inserted_slot) *out_inserted_slot = free_active;
    }
    bk->rate_ts[free_rate] = now_ns;
    return PC_HW_OK;
}

static inline void pc_bridge_notif_rollback(pc_bridge_notif_limiter_t *lim,
                                            uint32_t session_id,
                                            int slot) {
    if (!lim || session_id > PC_BRIDGE_MAX_SESSIONS) return;
    if (slot < 0 || slot >= (int)PC_BRIDGE_MAX_ACTIVE_NOTIF) return;
    lim->b[session_id].active_used[slot] = 0u;
    lim->b[session_id].active_ids[slot] = 0u;
}

static inline int pc_bridge_notif_cancel(pc_bridge_notif_limiter_t *lim,
                                         uint32_t session_id,
                                         uint32_t notify_id) {
    if (!lim || session_id > PC_BRIDGE_MAX_SESSIONS) return PC_HW_E_PROTO;
    pc_bridge_notif_bucket_t *bk = &lim->b[session_id];
    for (uint32_t i = 0u; i < PC_BRIDGE_MAX_ACTIVE_NOTIF; i++) {
        if (bk->active_used[i] && bk->active_ids[i] == notify_id) {
            bk->active_used[i] = 0u;
            bk->active_ids[i] = 0u;
            return 0;
        }
    }
    return 0;
}

static inline int pc_bridge_ascii_lower(uint8_t c) {
    return (c >= 'A' && c <= 'Z') ? (int)(c + 32u) : (int)c;
}

static inline int pc_bridge_starts_with_ci(const uint8_t *s, uint32_t len, const char *prefix) {
    size_t pl = strlen(prefix);
    if ((size_t)len < pl) return 0;
    for (size_t i = 0u; i < pl; i++) {
        if (pc_bridge_ascii_lower(s[i]) != pc_bridge_ascii_lower((uint8_t)prefix[i])) return 0;
    }
    return 1;
}

static inline int pc_bridge_contains_ci(const uint8_t *s, uint32_t len, const char *needle) {
    size_t nl = strlen(needle);
    if (nl == 0u || (size_t)len < nl) return 0;
    for (size_t i = 0u; i + nl <= (size_t)len; i++) {
        size_t j = 0u;
        while (j < nl && pc_bridge_ascii_lower(s[i + j]) == pc_bridge_ascii_lower((uint8_t)needle[j])) j++;
        if (j == nl) return 1;
    }
    return 0;
}

static inline int pc_bridge_validate_notify(const pc_bridge_notify_t *n,
                                            const uint8_t *payload,
                                            uint32_t payload_len,
                                            int is_cancel) {
    if (!n || n->flags != 0u || n->session_id > PC_BRIDGE_MAX_SESSIONS) return PC_HW_E_PROTO;
    if (is_cancel) {
        return (n->title_len == 0u && n->body_len == 0u && payload_len == sizeof(*n))
               ? PC_HW_OK : PC_HW_E_PROTO;
    }
    if (n->title_len == 0u || n->title_len > PC_BRIDGE_MAX_TITLE_BYTES) {
        return n->title_len > PC_BRIDGE_MAX_TITLE_BYTES ? PC_HW_E_SIZE : PC_HW_E_PROTO;
    }
    if (n->body_len > PC_BRIDGE_MAX_BODY_BYTES) return PC_HW_E_SIZE;
    if (payload_len != (uint32_t)sizeof(*n) + n->title_len + n->body_len) return PC_HW_E_SIZE;
    if (!payload) return PC_HW_E_PROTO;
    if (pc_ime_validate_utf8(payload, n->title_len) != PC_HW_OK) return PC_HW_E_PROTO;
    for (uint32_t i = 0u; i < n->title_len; i++) {
        if (payload[i] < 0x20u || payload[i] == 0x7fu) return PC_HW_E_PROTO;
    }
    if (n->body_len > 0u) {
        const uint8_t *body = payload + n->title_len;
        if (pc_ime_validate_utf8(body, n->body_len) != PC_HW_OK) return PC_HW_E_PROTO;
        for (uint32_t i = 0u; i < n->body_len; i++) {
            if ((body[i] < 0x20u && body[i] != '\n') || body[i] == 0x7fu) return PC_HW_E_PROTO;
        }
    }
    return PC_HW_OK;
}

static inline int pc_bridge_validate_open_uri(const uint8_t *uri, uint32_t len) {
    if (!uri || len < 5u || len > PC_BRIDGE_MAX_URI_BYTES) return PC_HW_E_PROTO;
    if (pc_ime_validate_utf8(uri, len) != PC_HW_OK) return PC_HW_E_PROTO;
    for (uint32_t i = 0u; i < len; i++) {
        if (uri[i] <= 0x20u || uri[i] == 0x7fu || uri[i] == '\\') return PC_HW_E_PROTO;
    }
    if (pc_bridge_contains_ci(uri, len, "#intent") ||
        pc_bridge_contains_ci(uri, len, "intent:") ||
        pc_bridge_contains_ci(uri, len, "component=")) {
        return PC_HW_E_PROTO;
    }
    if (pc_bridge_starts_with_ci(uri, len, "https://")) {
        return len > 8u ? PC_HW_OK : PC_HW_E_PROTO;
    }
    if (pc_bridge_starts_with_ci(uri, len, "mailto:")) {
        return memchr(uri + 7u, '@', len - 7u) != NULL ? PC_HW_OK : PC_HW_E_PROTO;
    }
    if (pc_bridge_starts_with_ci(uri, len, "geo:")) {
        uint8_t c4 = uri[4];
        return ((c4 >= '0' && c4 <= '9') || c4 == '-') ? PC_HW_OK : PC_HW_E_PROTO;
    }
    return PC_HW_E_PROTO;
}

static inline int pc_bridge_validate_share_path(const uint8_t *path, uint32_t len) {
    static const char *const k_prefix = "/data/local/tmp/";
    const uint32_t plen = 16u;
    if (!path || len <= plen || len > PC_BRIDGE_MAX_URI_BYTES) return PC_HW_E_PROTO;
    if (pc_ime_validate_utf8(path, len) != PC_HW_OK) return PC_HW_E_PROTO;
    if (memcmp(path, k_prefix, plen) != 0) return PC_HW_E_PROTO;
    for (uint32_t i = 0u; i < len; i++) {
        if (path[i] < 0x20u || path[i] == 0x7fu || path[i] == '\\') return PC_HW_E_PROTO;
    }
    /* 按 '/' 逐段禁止 '.' 与 '..' 穿越 */
    uint32_t seg_start = plen;
    for (uint32_t i = plen; i <= len; i++) {
        if (i == len || path[i] == '/') {
            uint32_t sl = i - seg_start;
            if (sl == 0u) return PC_HW_E_PROTO;
            if (sl == 1u && path[seg_start] == '.') return PC_HW_E_PROTO;
            if (sl == 2u && path[seg_start] == '.' && path[seg_start + 1u] == '.') return PC_HW_E_PROTO;
            seg_start = i + 1u;
        }
    }
    return PC_HW_OK;
}

static inline int pc_bridge_validate_mime(const uint8_t *mime, uint32_t len) {
    if (!mime || len < 3u || len > PC_BRIDGE_MAX_MIME_BYTES) return PC_HW_E_PROTO;
    int slashes = 0;
    uint32_t slash_pos = 0u;
    for (uint32_t i = 0u; i < len; i++) {
        uint8_t c = mime[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '.' || c == '+' || c == '-' || c == '/';
        if (!ok) return PC_HW_E_PROTO;
        if (c == '/') {
            slashes++;
            slash_pos = i;
        }
    }
    if (slashes != 1 || slash_pos == 0u || slash_pos + 1u >= len) return PC_HW_E_PROTO;
    return PC_HW_OK;
}

static inline int pc_bridge_validate_intent(const pc_bridge_intent_t *req,
                                            const uint8_t *payload,
                                            uint32_t payload_len) {
    if (!req || req->flags != 0u || req->session_id > PC_BRIDGE_MAX_SESSIONS) return PC_HW_E_PROTO;
    if (req->uri_len > PC_BRIDGE_MAX_URI_BYTES || req->mime_len > PC_BRIDGE_MAX_MIME_BYTES) {
        return PC_HW_E_SIZE;
    }
    if (payload_len != (uint32_t)sizeof(*req) + req->uri_len + req->mime_len) return PC_HW_E_SIZE;
    if (!payload) return PC_HW_E_PROTO;
    if (req->kind == PC_BRIDGE_KIND_OPEN_URI) {
        if (req->mime_len != 0u) return PC_HW_E_PROTO;
        return pc_bridge_validate_open_uri(payload, req->uri_len);
    }
    if (req->kind == PC_BRIDGE_KIND_SHARE_FILE) {
        int prc = pc_bridge_validate_share_path(payload, req->uri_len);
        if (prc != PC_HW_OK) return prc;
        return pc_bridge_validate_mime(payload + req->uri_len, req->mime_len);
    }
    return PC_HW_E_UNSUPPORTED;
}

#endif
