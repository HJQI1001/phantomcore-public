/* PhantomCore 宿主单测：fb_test —— 三缓冲协议无撕裂。
 * 生产者持续写帧：每个像素写入帧序号，帧尾写 crc32；消费者按 acquire_read 读取并校验。
 * 若读到的槽在读取期间被生产者覆写，像素不一致或 crc 不匹配即判定撕裂。 */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sched.h>
#include "pc/pc_gfx.h"

#define W 64u
#define H 64u
#define PIX (W * H)
#define NFRAMES 200000u

static pc_fb_header_t *g_h;
static uint32_t *g_pix[PC_FB_SLOTS];
static _Atomic int g_stop;
static long g_checked, g_torn, g_seq_regress;
static long g_bad_mixed, g_bad_crc, g_bad_seq; /* 诊断：撕裂类型 */

static uint32_t crc_of(const uint32_t *p) {
    uint32_t c = 0x811c9dc5u;
    for (uint32_t i = 0; i < PIX; i++) { c ^= p[i]; c *= 16777619u; }
    return c;
}

static void *producer(void *arg) {
    (void)arg;
    for (uint32_t f = 1; f <= NFRAMES; f++) {
        uint32_t s = pc_fb_acquire_write(g_h);
        for (uint32_t i = 0; i < PIX; i++) g_pix[s][i] = f;
        g_h->slot[s].crc32 = crc_of(g_pix[s]);
        g_h->slot[s].frame_seq = f;
        pc_fb_publish(g_h, s);
    }
    atomic_store(&g_stop, 1);
    return 0;
}

static void *consumer(void *arg) {
    (void)arg;
    uint64_t last = 0;
    while (!atomic_load(&g_stop) || atomic_load(&g_h->produced) > (uint64_t)g_checked) {
        uint32_t s = pc_fb_acquire_read(g_h);
        if (s == PC_FB_NONE) { sched_yield(); continue; }
        uint64_t seq = g_h->slot[s].frame_seq;
        uint32_t first = g_pix[s][0];
        int bad = 0;
        for (uint32_t i = 0; i < PIX; i++) if (g_pix[s][i] != first) { bad = 1; break; }
        if (bad) g_bad_mixed++;
        uint32_t crc_now = crc_of(g_pix[s]);
        if (crc_now != g_h->slot[s].crc32) { bad = 1; g_bad_crc++; }
        if (first != seq) { bad = 1; g_bad_seq++; }
        if (bad && g_torn < 3) printf("diag slot=%u seq=%llu first=%u crc_now=%08x crc_slot=%08x latest=%u reading=%u", s, (unsigned long long)seq, first, crc_now, g_h->slot[s].crc32, atomic_load(&g_h->latest), atomic_load(&g_h->reading));
        if (seq < last) g_seq_regress++;
        last = seq;
        pc_fb_release_read(g_h);
        g_checked++;
        if (bad) g_torn++;
        if (seq >= NFRAMES) break;
        if (g_checked > 20000000L) break;
    }
    return 0;
}

int main(void) {
    g_h = calloc(1, sizeof *g_h + 64);
    for (int i = 0; i < (int)PC_FB_SLOTS; i++) g_pix[i] = calloc(PIX, sizeof(uint32_t));
    g_h->magic = PC_FB_MAGIC;
    g_h->width = W; g_h->height = H;
    atomic_store(&g_h->latest, PC_FB_NONE);
    atomic_store(&g_h->reading, PC_FB_NONE);
    int fail = 0, cases = 0;

    /* 查表 CRC32 与标准校验值一致（多项式 0xedb88320） */
    uint32_t table[256];
    pc_crc32_init(table);
    cases++;
    if (pc_crc32(table, (const uint8_t *)"123456789", 9) != 0xcbf43926u) { fail++; printf("FAIL crc32 check value\n"); }

    /* 单线程基本语义 */
    cases++;
    if (pc_fb_acquire_read(g_h) != PC_FB_NONE) { fail++; printf("FAIL read before any frame\n"); }
    uint32_t a = pc_fb_acquire_write(g_h);
    g_h->slot[a].crc32 = crc_of(g_pix[a]); /* 初始帧像素全 0，写入对应 crc */
    pc_fb_publish(g_h, a);
    cases++;
    uint32_t r = pc_fb_acquire_read(g_h);
    if (r != a) { fail++; printf("FAIL read latest slot\n"); }
    pc_fb_release_read(g_h);
    cases++;
    uint32_t b = pc_fb_acquire_write(g_h);
    if (b == a) { fail++; printf("FAIL writer reuses latest slot\n"); }

    pthread_t p, c;
    pthread_create(&c, 0, consumer, 0);
    pthread_create(&p, 0, producer, 0);
    pthread_join(p, 0);
    pthread_join(c, 0);
    cases++;
    if (g_torn != 0) { fail++; printf("FAIL torn frames=%ld\n", g_torn); }
    cases++;
    if (g_seq_regress != 0) { fail++; printf("FAIL sequence regressions=%ld\n", g_seq_regress); }
    cases++;
    if (atomic_load(&g_h->produced) != NFRAMES + 1) /* 含测试开始时发布的初始帧 */ { fail++; printf("FAIL produced=%llu\n", (unsigned long long)atomic_load(&g_h->produced)); }

    printf("fb_test: cases=%d fail=%d produced=%u checked=%ld torn=%ld seq_regress=%ld mixed=%ld crc=%ld seqmis=%ld\n", cases, fail,
           NFRAMES, g_checked, g_torn, g_seq_regress, g_bad_mixed, g_bad_crc, g_bad_seq);
    return fail != 0;
}
