/* PhantomCore M2-3: pc_hw.h 协议 ABI、消息头校验与 SPSC 环形缓冲单测 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pc/pc_hw.h"

static int g_pass, g_fail;

static void expect(const char *name, int cond) {
    if (cond) {
        g_pass++;
        printf("PASS %s\n", name);
    } else {
        g_fail++;
        printf("FAIL %s\n", name);
    }
}

int main(void) {
    /* 1. 全部 11 个结构体 ABI 尺寸 */
    expect("abi_hdr_24", sizeof(pc_hw_hdr_t) == 24);
    expect("abi_ring_256", sizeof(pc_ring_t) == 256);
    expect("abi_codec_info_144", sizeof(pc_codec_info_t) == 144);
    expect("abi_codec_open_32", sizeof(pc_codec_open_t) == 32);
    expect("abi_codec_buf_40", sizeof(pc_codec_buf_t) == 40);
    expect("abi_audio_open_16", sizeof(pc_audio_open_t) == 16);
    expect("abi_audio_drain_32", sizeof(pc_audio_drain_t) == 32);
    expect("abi_sensor_open_16", sizeof(pc_sensor_open_t) == 16);
    expect("abi_sensor_opened_16", sizeof(pc_sensor_opened_t) == 16);
    expect("abi_sensor_sample_40", sizeof(pc_sensor_sample_t) == 40);
    expect("abi_touch_event_48", sizeof(pc_touch_event_t) == 48);
    expect("abi_input_open_8", sizeof(pc_input_open_t) == 8);
    expect("abi_hw_stats_32", sizeof(pc_hw_stats_t) == 32);

    /* 2. 消息头校验 */
    pc_hw_hdr_t h = { PC_HW_MAGIC, PC_HW_VERSION, PC_HW_HELLO, PC_CH_CODEC, 0, 1, 0, 0 };
    expect("hdr_ok", pc_hw_validate_hdr(&h) == PC_HW_OK);
    h.magic = 0x12345678u;
    expect("hdr_bad_magic", pc_hw_validate_hdr(&h) == PC_HW_E_PROTO);
    h.magic = PC_HW_MAGIC;
    h.version = 2;
    expect("hdr_bad_version", pc_hw_validate_hdr(&h) == PC_HW_E_VERSION);
    h.version = PC_HW_VERSION;
    h.len = PC_HW_MAX_MSG + 1u;
    expect("hdr_len_overflow", pc_hw_validate_hdr(&h) == PC_HW_E_SIZE);
    h.len = 0;
    h.n_fds = PC_HW_MAX_FDS + 1u;
    expect("hdr_too_many_fds", pc_hw_validate_hdr(&h) == PC_HW_E_FD);
    expect("hdr_null", pc_hw_validate_hdr(0) == PC_HW_E_PROTO);

    /* 3. 环形缓冲初始化：4KB 与 16KB 页大小、非 2 的幂与未对齐拒绝 */
    uint8_t *buf = calloc(1, 65536u + 16384u);
    if (!buf) return 2;
    pc_ring_t *r = (pc_ring_t *)(void *)buf;
    expect("ring_init_4k", pc_ring_init(r, 4096u, 16384u, 40u) == PC_HW_OK && r->data_off == 4096u); /* PC_ALLOW: 单测 4KB 页 */
    expect("ring_init_16k", pc_ring_init(r, 16384u, 65536u, 40u) == PC_HW_OK && r->data_off == 16384u);
    expect("ring_init_non_pow2", pc_ring_init(r, 16384u, 49152u, 40u) == PC_HW_E_SIZE);
    expect("ring_init_unaligned", pc_ring_init(r, 16384u, 8192u, 40u) == PC_HW_E_SIZE);

    /* 4. SPSC 跨环尾读写、满拒绝、空拒绝 */
    expect("ring_init_wrap_test", pc_ring_init(r, 16384u, 16384u, 1u) == PC_HW_OK);
    uint8_t pattern[10000];
    uint8_t out[10000];
    for (size_t i = 0; i < sizeof pattern; i++) pattern[i] = (uint8_t)(i * 37u + 11u);
    expect("ring_empty_read", pc_ring_read(r, buf, out, 16u) == 0);
    expect("ring_write_10k", pc_ring_write(r, buf, pattern, 10000u) == 10000u);
    expect("ring_full_reject", pc_ring_write(r, buf, pattern, 7000u) == 0);
    memset(out, 0, sizeof out);
    expect("ring_read_10k", pc_ring_read(r, buf, out, 10000u) == 10000u && memcmp(out, pattern, 10000u) == 0);
    /* 第二轮必跨 16384 边界回绕 */
    expect("ring_write_wrap_10k", pc_ring_write(r, buf, pattern, 10000u) == 10000u);
    memset(out, 0, sizeof out);
    expect("ring_read_wrap_10k", pc_ring_read(r, buf, out, 10000u) == 10000u && memcmp(out, pattern, 10000u) == 0);
    expect("ring_end_empty", pc_ring_read(r, buf, out, 1u) == 0);

    free(buf);
    printf("hw_proto_test: pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
