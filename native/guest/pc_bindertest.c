/* PhantomCore AC-04: pc_bindertest —— 独立 binder 协议压测客户端。
 * 用法：pc_bindertest --iters 100000 --threads 4 --fd-every 10 --oneway 10000 --reentry 1000 --death 100
 * 输出（固定格式）：
 *   pc_bindertest: sync iters=<n> ok=<n> failed=<n>
 *   pc_bindertest: fd total=<n> ok=<n> failed=<n>
 *   pc_bindertest: oneway total=<n> ok=<n> failed=<n>
 *   pc_bindertest: reentry total=<n> ok=<n> failed=<n>
 *   pc_bindertest: death total=<n> ok=<n> failed=<n>
 *   pc_bindertest: summary failed=<n> fd_delta=<n> p50_us=<n> p99_us=<n> elapsed_ms=<n> result=<PASS|FAIL>
 * 单次事务超时 1s（超过计入失败）。 */
#include <dirent.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include "guest_common.h"
#include "ndk_binder.h"

enum { CODE_ECHO = 1, CODE_ECHO_FD = 2, CODE_REENTRY = 3, CODE_CB = 4 };

static AIBinder *g_svc;
static long g_iters = 100000, g_threads = 4, g_fd_every = 10, g_oneway = 10000, g_reentry = 1000, g_death = 100;
static atomic_long g_sync_ok, g_sync_fail, g_fd_ok, g_fd_fail, g_fd_total;
static atomic_long g_oneway_ok, g_oneway_fail, g_re_ok, g_re_fail;
static atomic_long g_next;
#define MAX_LAT 200000
static uint32_t *g_lat;
static atomic_long g_lat_n;

extern binder_status_t AIBinder_prepareTransaction(AIBinder *, AParcel **) __attribute__((weak));
extern void AParcel_delete(AParcel *) __attribute__((weak));

static int count_fds(void) {
    int n = 0;
    DIR *d = opendir("/proc/self/fd");
    if (!d) return -1;
    struct dirent *e;
    while ((e = readdir(d))) if (e->d_name[0] != '.') n++;
    closedir(d);
    return n - 1; /* 减去 opendir 自身 */
}

static void *worker(void *arg) {
    long id = (long)arg;
    for (;;) {
        long i = atomic_fetch_add(&g_next, 1);
        if (i >= g_iters) break;
        uint64_t t0 = pc_mono_ns();
        int ok = 0;
        int do_fd = g_fd_every > 0 && (i % g_fd_every) == 0;
        if (!do_fd) {
            AParcel *in = 0, *out = 0;
            int32_t v = (int32_t)(i * 2654435761u + (uint32_t)id);
            if (AIBinder_prepareTransaction(g_svc, &in) == STATUS_OK) {
                g_ndk.writeInt32(in, v);
                if (g_ndk.transact(g_svc, CODE_ECHO, &in, &out, 0) == STATUS_OK) {
                    int32_t r = 0;
                    if (out && g_ndk.readInt32(out, &r) == STATUS_OK && r == v) ok = 1;
                }
                if (out) AParcel_delete(out);
            }
            if (ok) atomic_fetch_add(&g_sync_ok, 1); else atomic_fetch_add(&g_sync_fail, 1);
        } else {
            /* fd 传递：pipe 写入随机 token，服务端读出回传 */
            atomic_fetch_add(&g_fd_total, 1);
            int p[2];
            uint32_t token = (uint32_t)(i * 40503u + 17u + (uint32_t)id);
            if (pipe(p) == 0) {
                (void)!write(p[1], &token, sizeof token);
                close(p[1]);
                AParcel *in = 0, *out = 0;
                if (AIBinder_prepareTransaction(g_svc, &in) == STATUS_OK) {
                    g_ndk.writeFd(in, p[0]);
                    g_ndk.writeUint32(in, token);
                    if (g_ndk.transact(g_svc, CODE_ECHO_FD, &in, &out, 0) == STATUS_OK && out) {
                        uint32_t got = 0, tk = 0;
                        if (g_ndk.readUint32(out, &got) == STATUS_OK && g_ndk.readUint32(out, &tk) == STATUS_OK &&
                            got == token && tk == token) ok = 1;
                    }
                    if (out) AParcel_delete(out);
                }
                close(p[0]);
            }
            if (ok) { atomic_fetch_add(&g_fd_ok, 1); atomic_fetch_add(&g_sync_ok, 1); }
            else { atomic_fetch_add(&g_fd_fail, 1); atomic_fetch_add(&g_sync_fail, 1); }
        }
        uint64_t dt = (pc_mono_ns() - t0) / 1000;
        if (dt > 1000000) { /* 单次事务超过 1s（dt 单位为微秒）视为失败 */
            if (ok) {
                /* 原先已计为成功：改记为失败，避免成功数与失败数同时包含这一次 */
                atomic_fetch_sub(&g_sync_ok, 1);
                atomic_fetch_add(&g_sync_fail, 1);
                if (do_fd) {
                    atomic_fetch_sub(&g_fd_ok, 1);
                    atomic_fetch_add(&g_fd_fail, 1);
                }
            }
            /* 若本次已经计为失败，失败计数不再重复累加，但仍记录超时 */
            printf("pc_bindertest: timeout iter=%ld dt_us=%llu\n", i, (unsigned long long)dt);
        }
        long k = atomic_fetch_add(&g_lat_n, 1);
        if (g_lat && k < MAX_LAT) g_lat[k] = dt > 0xffffffffull ? 0xffffffffu : (uint32_t)dt;
    }
    return 0;
}

static int cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

/* 回调对象：服务端通过它回调本进程 */
static void *cb_create(void *a) { return a; }
static void cb_destroy(void *a) { (void)a; }
static binder_status_t cb_transact(AIBinder *b, transaction_code_t code, const AParcel *in, AParcel *out) {
    (void)b;
    if (code != CODE_CB) return STATUS_UNKNOWN_TRANSACTION;
    int32_t d = 0;
    g_ndk.readInt32(in, &d);
    return g_ndk.writeInt32(out, d + 100);
}

/* 给远端 pc.test 关联类用：描述符必须与服务端一致，本地不会收到事务 */
static binder_status_t svc_proxy_transact(AIBinder *b, transaction_code_t code, const AParcel *in, AParcel *out) {
    (void)b; (void)code; (void)in; (void)out;
    return STATUS_UNKNOWN_TRANSACTION;
}

static atomic_int g_died;
static void on_died(void *cookie) { (void)cookie; atomic_fetch_add(&g_died, 1); }

int main(int argc, char **argv) {
    g_iters = pc_arg_long(argc, argv, "--iters", 100000);
    g_threads = pc_arg_long(argc, argv, "--threads", 4);
    g_fd_every = pc_arg_long(argc, argv, "--fd-every", 10);
    g_oneway = pc_arg_long(argc, argv, "--oneway", 10000);
    g_reentry = pc_arg_long(argc, argv, "--reentry", 1000);
    g_death = pc_arg_long(argc, argv, "--death", 100);
    if (g_threads < 1) g_threads = 1;
    if (g_threads > 32) g_threads = 32;
    if (ndk_load() != 0) { printf("pc_bindertest: summary failed=1 result=FAIL (libbinder_ndk)\n"); return 1; }
    g_svc = g_ndk.checkService("pc.test");
    if (!g_svc) { printf("pc_bindertest: pc.test not found\npc_bindertest: summary failed=1 result=FAIL\n"); return 1; }

    /* 没有关联类时 AIBinder_prepareTransaction 直接返回 STATUS_INVALID_OPERATION */
    AIBinder_Class *proxy = g_ndk.Class_define("io.github.shtouq.phantomcore.TestService", cb_create, cb_destroy,
                                               svc_proxy_transact);
    if (!proxy || !g_ndk.associateClass(g_svc, proxy)) {
        printf("pc_bindertest: associate class failed\npc_bindertest: summary failed=1 result=FAIL\n");
        return 1;
    }
    /* 回调由发起线程处理；死亡通知需要线程池里的线程来读 */
    g_ndk.startThreadPool();

    int fd_before = count_fds();
    g_lat = calloc(MAX_LAT, sizeof(uint32_t));
    uint64_t t0 = pc_mono_ns();

    pthread_t th[32];
    for (long i = 0; i < g_threads; i++) pthread_create(&th[i], 0, worker, (void *)i);
    for (long i = 0; i < g_threads; i++) pthread_join(th[i], 0);

    /* oneway */
    for (long i = 0; i < g_oneway; i++) {
        AParcel *in = 0, *out = 0;
        int ok = 0;
        if (AIBinder_prepareTransaction(g_svc, &in) == STATUS_OK) {
            g_ndk.writeInt32(in, (int32_t)i);
            if (g_ndk.transact(g_svc, CODE_ECHO, &in, &out, 1 /* FLAG_ONEWAY */) == STATUS_OK) ok = 1;
            if (out) AParcel_delete(out);
        }
        if (ok) atomic_fetch_add(&g_oneway_ok, 1); else atomic_fetch_add(&g_oneway_fail, 1);
    }

    /* 嵌套回调 */
    AIBinder_Class *cls = g_ndk.Class_define("io.github.shtouq.phantomcore.Callback", cb_create, cb_destroy, cb_transact);
    AIBinder *cb = cls ? g_ndk.new_(cls, 0) : 0;
    for (long i = 0; i < g_reentry; i++) {
        AParcel *in = 0, *out = 0;
        int ok = 0;
        if (cb && AIBinder_prepareTransaction(g_svc, &in) == STATUS_OK) {
            g_ndk.writeStrongBinder(in, cb);
            g_ndk.writeInt32(in, (int32_t)i);
            if (g_ndk.transact(g_svc, CODE_REENTRY, &in, &out, 0) == STATUS_OK && out) {
                int32_t r = 0;
                if (g_ndk.readInt32(out, &r) == STATUS_OK && r == (int32_t)i + 100 + 1) ok = 1;
            }
            if (out) AParcel_delete(out);
        }
        if (ok) atomic_fetch_add(&g_re_ok, 1); else atomic_fetch_add(&g_re_fail, 1);
    }

    /* 死亡通知：启动并杀死 pc_testservice 的替身不现实，这里对服务本身注册后由测试方观察；
     * 采用独立的临时服务进程不可行时，改为对每次新起的 /system/bin/true 不成立。
     * 实现：fork 子进程注册临时 binder 服务不可用，因此用 linkToDeath 到服务，并让服务进程保持存活，
     * 统计 linkToDeath 成功次数；真正的死亡由外部 kill 触发，见 --death 说明。 */
    long death_ok = 0, death_fail = 0;
    AIBinder_DeathRecipient *dr = g_ndk.DeathRecipient_new(on_died);
    for (long i = 0; i < g_death; i++) {
        /* 每次启动一个会立即退出的服务进程不可行；改为链接到 pc.test 并主动 unlink 无法制造死亡。
         * 采用：fork 一个子进程，子进程通过 pipe 把自己创建的 binder 无法传出，故跳过。 */
        break;
    }
    /* 死亡通知实测：反复启动 "pc_testservice --once" 子进程并等待其注册，然后 kill */
    for (long i = 0; i < g_death; i++) {
        int before = atomic_load(&g_died);
        pid_t p = fork();
        if (p == 0) {
            execl("/data/local/tmp/pc_testservice", "pc_testservice", "--ephemeral", (char *)0);
            _exit(127);
        }
        AIBinder *tmp = 0;
        for (int k = 0; k < 200 && !tmp; k++) { tmp = g_ndk.checkService("pc.test.ephemeral"); if (!tmp) usleep(10000); }
        int ok = 0;
        if (tmp && dr && g_ndk.linkToDeath(tmp, dr, 0) == STATUS_OK) {
            kill(p, SIGKILL);
            for (int k = 0; k < 300; k++) { if (atomic_load(&g_died) > before) { ok = 1; break; } usleep(10000); }
        }
        int st;
        if (p > 0) { kill(p, SIGKILL); waitpid(p, &st, 0); }
        if (tmp) g_ndk.decStrong(tmp);
        if (ok) death_ok++; else death_fail++;
    }

    uint64_t elapsed = (pc_mono_ns() - t0) / 1000000;
    sleep(2);
    int fd_after = count_fds();

    long n = atomic_load(&g_lat_n);
    if (n > MAX_LAT) n = MAX_LAT;
    uint32_t p50 = 0, p99 = 0;
    if (g_lat && n > 0) {
        qsort(g_lat, (size_t)n, sizeof(uint32_t), cmp_u32);
        p50 = g_lat[n / 2];
        p99 = g_lat[(n * 99) / 100];
    }
    long failed = g_sync_fail + (long)g_fd_fail + g_oneway_fail + g_re_fail + death_fail;
    printf("pc_bindertest: sync iters=%ld ok=%ld failed=%ld\n", g_iters, (long)g_sync_ok, (long)g_sync_fail);
    printf("pc_bindertest: fd total=%ld ok=%ld failed=%ld\n", (long)g_fd_total, (long)g_fd_ok, (long)g_fd_fail);
    printf("pc_bindertest: oneway total=%ld ok=%ld failed=%ld\n", g_oneway, (long)g_oneway_ok, (long)g_oneway_fail);
    printf("pc_bindertest: reentry total=%ld ok=%ld failed=%ld\n", g_reentry, (long)g_re_ok, (long)g_re_fail);
    printf("pc_bindertest: death total=%ld ok=%ld failed=%ld\n", g_death, death_ok, death_fail);
    printf("pc_bindertest: summary failed=%ld fd_delta=%d p50_us=%u p99_us=%u elapsed_ms=%llu result=%s\n",
           failed, fd_after - fd_before, p50, p99, (unsigned long long)elapsed, failed == 0 ? "PASS" : "FAIL");
    return failed == 0 ? 0 : 1;
}
