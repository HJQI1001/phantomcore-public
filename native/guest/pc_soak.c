/* PhantomCore AC-08: pc_soak —— 周期负载驱动（部署到 /data/local/tmp/pc_soak）。
 * 用法：pc_soak --duration <秒>
 * 负载模型（架构 6.2）：
 *   每 1s   100 次 binder 事务，其中 5 次携带 fd
 *   持续    pc_gfxdemo 绘制
 *   每 10s  spawn/exit 10 个子进程
 *   每 60s  service list; dumpsys pc.test
 * 输出：每 60s 一行进度，结束时输出 summary。 */
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include "guest_common.h"
#include "ndk_binder.h"

enum { CODE_ECHO = 1, CODE_ECHO_FD = 2 };
extern binder_status_t AIBinder_prepareTransaction(AIBinder *, AParcel **) __attribute__((weak));
extern void AParcel_delete(AParcel *) __attribute__((weak));

static long g_txn_ok, g_txn_fail, g_fd_ok, g_fd_fail, g_spawn_ok, g_spawn_fail;

/* 给远端 pc.test 关联类用：描述符必须与服务端一致，本地不会收到事务 */
static void *on_create(void *args) { return args; }
static void on_destroy(void *ud) { (void)ud; }
static binder_status_t svc_proxy_transact(AIBinder *b, transaction_code_t code, const AParcel *in, AParcel *out) {
    (void)b; (void)code; (void)in; (void)out;
    return STATUS_UNKNOWN_TRANSACTION;
}

static void do_txn(AIBinder *svc, long i, int with_fd) {
    AParcel *in = 0, *out = 0;
    int ok = 0;
    if (!svc) { g_txn_fail++; return; }
    if (!with_fd) {
        if (AIBinder_prepareTransaction(svc, &in) == STATUS_OK) {
            g_ndk.writeInt32(in, (int32_t)i);
            if (g_ndk.transact(svc, CODE_ECHO, &in, &out, 0) == STATUS_OK && out) {
                int32_t r = 0;
                ok = g_ndk.readInt32(out, &r) == STATUS_OK && r == (int32_t)i;
            }
            if (out) AParcel_delete(out);
        }
        if (ok) g_txn_ok++; else g_txn_fail++;
    } else {
        int p[2];
        uint32_t token = (uint32_t)i + 99u;
        if (pipe(p) == 0) {
            (void)!write(p[1], &token, sizeof token);
            close(p[1]);
            if (AIBinder_prepareTransaction(svc, &in) == STATUS_OK) {
                g_ndk.writeFd(in, p[0]);
                g_ndk.writeUint32(in, token);
                if (g_ndk.transact(svc, CODE_ECHO_FD, &in, &out, 0) == STATUS_OK && out) {
                    uint32_t a = 0, b = 0;
                    ok = g_ndk.readUint32(out, &a) == STATUS_OK && g_ndk.readUint32(out, &b) == STATUS_OK && a == token;
                }
                if (out) AParcel_delete(out);
            }
            close(p[0]);
        }
        if (ok) { g_fd_ok++; g_txn_ok++; } else { g_fd_fail++; g_txn_fail++; }
    }
}

static void run_cmd(const char *cmd) {
    pid_t p = fork();
    if (p == 0) {
        execl("/system/bin/sh", "sh", "-c", cmd, (char *)0);
        _exit(127);
    }
    if (p > 0) { int st; waitpid(p, &st, 0); }
}

int main(int argc, char **argv) {
    long duration = pc_arg_long(argc, argv, "--duration", 1800);
    if (duration <= 0) duration = 1800;
    int binder_ok = ndk_load() == 0;
    AIBinder *svc = binder_ok ? g_ndk.checkService("pc.test") : 0;
    /* 没有关联类时 AIBinder_prepareTransaction 直接返回 STATUS_INVALID_OPERATION */
    if (svc) {
        AIBinder_Class *proxy = g_ndk.Class_define("io.github.shtouq.phantomcore.TestService", on_create, on_destroy,
                                                   svc_proxy_transact);
        if (!proxy || !g_ndk.associateClass(svc, proxy)) printf("pc_soak: associate class failed\n");
    }
    printf("pc_soak: start duration=%ld pc.test=%s\n", duration, svc ? "found" : "missing");
    fflush(stdout);

    /* 持续绘制 */
    pid_t gfx = fork();
    if (gfx == 0) {
        execl("/data/local/tmp/pc_gfxdemo", "pc_gfxdemo", (char *)0);
        _exit(127);
    }

    uint64_t start = pc_mono_ns();
    long sec = 0;
    while ((pc_mono_ns() - start) / 1000000000ull < (uint64_t)duration) {
        uint64_t tick = pc_mono_ns();
        /* 每秒 100 次事务，其中 5 次带 fd（均匀分布：每 20 次一次） */
        for (long i = 0; i < 100; i++) do_txn(svc, sec * 100 + i, (i % 20) == 0);
        if (sec % 10 == 0 && sec > 0) {
            for (int k = 0; k < 10; k++) {
                pid_t p = fork();
                if (p == 0) _exit(0);
                if (p > 0) { int st; waitpid(p, &st, 0); if (WIFEXITED(st) && WEXITSTATUS(st) == 0) g_spawn_ok++; else g_spawn_fail++; }
                else g_spawn_fail++;
            }
        }
        if (sec % 60 == 0 && sec > 0) {
            run_cmd("service list; dumpsys pc.test");
            printf("pc_soak: t=%lds txn_ok=%ld txn_fail=%ld fd_ok=%ld spawn_ok=%ld\n", sec, g_txn_ok, g_txn_fail, g_fd_ok, g_spawn_ok);
            fflush(stdout);
        }
        sec++;
        uint64_t used = pc_mono_ns() - tick;
        if (used < 1000000000ull) usleep((useconds_t)((1000000000ull - used) / 1000));
    }
    if (gfx > 0) { kill(gfx, SIGTERM); int st; waitpid(gfx, &st, 0); }
    long failed = g_txn_fail + g_spawn_fail;
    printf("pc_soak: summary duration=%ld txn_ok=%ld txn_failed=%ld fd_ok=%ld fd_failed=%ld spawn_ok=%ld spawn_failed=%ld failed=%ld result=%s\n",
           duration, g_txn_ok, g_txn_fail, g_fd_ok, g_fd_fail, g_spawn_ok, g_spawn_fail, failed, failed == 0 ? "PASS" : "FAIL");
    return failed == 0 ? 0 : 1;
}
