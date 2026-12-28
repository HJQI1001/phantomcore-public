/* PhantomCore: 共享三缓冲帧协议（架构 3.1 节原文） */
#ifndef PC_GFX_H
#define PC_GFX_H
#include <stdatomic.h>
#include <stdint.h>
#include "pc_poly.h"

#define PC_FB_MAGIC PC_POLY_FB_MAGIC /* 运行时多态共享帧缓冲魔数 */
#define PC_FB_SLOTS 3u
#define PC_FB_NONE  0xFFFFFFFFu

typedef struct pc_fb_slot { uint64_t frame_seq; uint64_t mono_ns; uint32_t crc32; uint32_t pad; } pc_fb_slot_t;
typedef struct pc_fb_header {         /* memfd 首页；像素区从 data_off 起 */
    uint32_t magic, version;
    uint32_t width, height;           /* 默认 720x1280 */
    uint32_t stride_bytes;            /* width*4, RGBA8888 */
    uint32_t data_off;                /* = PC_PAGE_ALIGN_UP(sizeof(hdr)) */
    uint32_t slot_bytes;              /* = PC_PAGE_ALIGN_UP(stride*height) */
    _Atomic uint32_t latest;          /* 最新完整帧槽位，初始 PC_FB_NONE */
    _Atomic uint32_t reading;         /* 宿主正在读的槽位 */
    _Atomic uint64_t produced, consumed, dropped;
    pc_fb_slot_t slot[PC_FB_SLOTS];
} pc_fb_header_t;

/* 生产者：选一个既非 latest 也非 reading 的槽 */
static inline uint32_t pc_fb_acquire_write(pc_fb_header_t *h) {
    uint32_t l = atomic_load(&h->latest), r = atomic_load(&h->reading);
    for (uint32_t i = 0; i < PC_FB_SLOTS; i++) if (i != l && i != r) return i;
    return 0; /* 3 槽下不可达 */
}
static inline void pc_fb_publish(pc_fb_header_t *h, uint32_t i) {
    atomic_store(&h->latest, i); atomic_fetch_add(&h->produced, 1);
}
/* 消费者：占位后复查，保证生产者不会覆写正在上传的槽 */
static inline uint32_t pc_fb_acquire_read(pc_fb_header_t *h) {
    uint32_t l;
    do { l = atomic_load(&h->latest); if (l == PC_FB_NONE) return l; atomic_store(&h->reading, l); }
    while (atomic_load(&h->latest) != l);
    return l;
}
static inline void pc_fb_release_read(pc_fb_header_t *h) { atomic_store(&h->reading, PC_FB_NONE); }
#include <stddef.h>
/* 帧校验 CRC32（多项式 0xedb88320）：生产者与消费者共用 256 项查表实现 */
static inline void pc_crc32_init(uint32_t table[256]) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
        table[i] = c;
    }
}
static inline uint32_t pc_crc32(const uint32_t table[256], const uint8_t *p, size_t n) {
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; i++) c = table[(c ^ p[i]) & 0xffu] ^ (c >> 8);
    return ~c;
}
#endif
