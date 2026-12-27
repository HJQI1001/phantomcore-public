/* PhantomCore 宿主单测：vpid_test —— vpid 表分配/发布/查找/释放与多线程并发。 */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pc/pc_vpid_ops.h"

static int g_fail = 0, g_cases = 0;
#define CHECK(cond, name) do { g_cases++; if (!(cond)) { g_fail++; printf("FAIL %s (line %d)\n", name, __LINE__); } } while (0)

static pc_vpid_table_t *g_t;

#define NTHREAD 8
#define NITER 20000
static _Atomic int g_err;
static _Atomic long g_done;

static void *worker(void *arg) {
    long id = (long)arg;
    for (long i = 0; i < NITER; i++) {
        int32_t host = (int32_t)(100000 + id * NITER + i); /* 每个宿主 pid 唯一 */
        int s = pc_vpid_reserve(g_t, 1, 2000, 2000, 1, 1);
        if (s < 0) { atomic_fetch_add(&g_err, 1); continue; }
        int32_t v = g_t->e[s].vpid;
        pc_vpid_publish(g_t, s, v, host, 0);
        if (v <= 0) { atomic_fetch_add(&g_err, 1); continue; }
        if (pc_vpid_find_host(g_t, host) != s) atomic_fetch_add(&g_err, 1);
        if (pc_vpid_find_vpid(g_t, v) != s) atomic_fetch_add(&g_err, 1);
        pc_vpid_release(g_t, s, v);
        if (pc_vpid_find_host(g_t, host) >= 0) atomic_fetch_add(&g_err, 1);
        atomic_fetch_add(&g_done, 1);
    }
    return 0;
}

int main(void) {
    g_t = calloc(1, sizeof *g_t);
    pc_vpid_table_init(g_t);
    CHECK(g_t->magic == PC_VPID_MAGIC, "magic");

    /* guest_init = vpid 1 */
    int s1 = pc_vpid_reserve(g_t, 0, 2000, 2000, 1, 1);
    int32_t v1 = g_t->e[s1].vpid;
    pc_vpid_publish(g_t, s1, v1, 5000, 0);
    CHECK(s1 >= 0 && v1 == 1, "first vpid is 1");
    CHECK(pc_vpid_find_host(g_t, 5000) == s1, "find by host pid");
    CHECK(pc_vpid_find_vpid(g_t, 1) == s1, "find by vpid");
    CHECK(atomic_load(&g_t->live_count) == 1, "live=1");

    int s2 = pc_vpid_reserve(g_t, 1, 2000, 2000, 1, 1);
    int32_t v2 = g_t->e[s2].vpid;
    pc_vpid_publish(g_t, s2, v2, 5001, 0);
    CHECK(v2 == 2, "second vpid is 2");
    pc_vpid_release(g_t, s2, v2);
    CHECK(pc_vpid_find_vpid(g_t, 2) < 0, "released vpid not found");
    int s3 = pc_vpid_reserve(g_t, 1, 2000, 2000, 1, 1);
    int32_t v3 = g_t->e[s3].vpid;
    pc_vpid_publish(g_t, s3, v3, 5002, 0);
    CHECK(v3 == 3, "vpids are monotonic, not reused");
    pc_vpid_release(g_t, s3, v3);
    pc_vpid_release(g_t, s3, v3); /* 重复释放不应重复计数 */
    CHECK(atomic_load(&g_t->live_count) == 1, "live back to 1 after double release");

    /* 并发 */
    pthread_t th[NTHREAD];
    for (long i = 0; i < NTHREAD; i++) pthread_create(&th[i], 0, worker, (void *)i);
    for (int i = 0; i < NTHREAD; i++) pthread_join(th[i], 0);
    CHECK(atomic_load(&g_err) == 0, "concurrent reserve/publish/release consistent");
    CHECK(atomic_load(&g_done) == NTHREAD * NITER, "all concurrent iterations completed");
    CHECK(atomic_load(&g_t->live_count) == 1, "live returns to baseline");
    CHECK(atomic_load(&g_t->total_alloc) - atomic_load(&g_t->total_release) == atomic_load(&g_t->live_count),
          "total_alloc - total_release == live");

    /* 表满 */
    int filled = 0, slots[PC_VPID_SLOTS];
    for (;;) {
        int s = pc_vpid_reserve(g_t, 1, 2000, 2000, 1, 1);
        if (s < 0) break;
        pc_vpid_publish(g_t, s, g_t->e[s].vpid, 200000 + filled, 0);
        slots[filled++] = s;
        if (filled > (int)PC_VPID_SLOTS) break;
    }
    CHECK(filled == (int)PC_VPID_SLOTS - 1, "table fills up to 1024 slots");
    CHECK(pc_vpid_reserve(g_t, 1, 2000, 2000, 1, 1) < 0, "reserve fails when full");
    for (int i = 0; i < filled; i++) pc_vpid_release(g_t, slots[i], g_t->e[slots[i]].vpid);
    CHECK(atomic_load(&g_t->live_count) == 1, "live baseline after freeing all");

    printf("vpid_test: cases=%d fail=%d concurrent_ops=%ld errors=%d\n", g_cases, g_fail,
           (long)NTHREAD * NITER, atomic_load(&g_err));
    return g_fail != 0;
}
