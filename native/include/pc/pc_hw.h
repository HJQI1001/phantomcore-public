/* PhantomCore M2-3: 媒体与基础外设公共协议及无锁环形缓冲（C17，小端，AArch64 自然对齐，§6.1–§6.5） */
#ifndef PC_HW_H
#define PC_HW_H
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define PC_HW_MAGIC            0x57484350u /* "PCHW" */
#define PC_HW_VERSION          1u
#define PC_HW_MAX_FDS          4u
#define PC_HW_MAX_MSG          4608u       /* PC_ALLOW: 控制消息上限（含 IME 头与 4096 B 文本），与页大小无关 */
#define PC_RING_MAGIC          0x474E5250u /* "PRNG" */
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
    PC_CH_IME    = 5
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
    PC_IME_ACK           = 81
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

#endif
