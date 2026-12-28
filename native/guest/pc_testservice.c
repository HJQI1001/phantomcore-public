/* PhantomCore AC-04: pc_testservice —— 注册服务 "pc.test"。
 * 事务码：
 *   1 ECHO     : int32 -> int32（原样返回）
 *   2 ECHO_FD  : fd + token -> 从 fd 读取并回写 token（校验 fd 传递）
 *   3 REENTRY  : strong binder + depth -> 回调该 binder 的 code 4，再返回
 *   5 GETPID   : 返回服务进程 pid
 * dumpsys pc.test 通过 dump 回调输出带 nonce 的内容。
 * --ephemeral：注册 "pc.test.ephemeral"，供 pc_bindertest 死亡通知测试。 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "guest_common.h"
#include "ndk_binder.h"
#include "pc/pc_poly.h"

enum { CODE_ECHO = 1, CODE_ECHO_FD = 2, CODE_REENTRY = 3, CODE_CB = 4, CODE_GETPID = 5 };

static char g_nonce[64];

static void *on_create(void *args) { return args; }
static void on_destroy(void *ud) { (void)ud; }

/* 只用来给客户端回调对象关联类，本进程不会收到发给它的事务 */
static binder_status_t on_cb(AIBinder *b, transaction_code_t code, const AParcel *in, AParcel *out) {
    (void)b; (void)code; (void)in; (void)out;
    return STATUS_UNKNOWN_TRANSACTION;
}

static binder_status_t on_transact(AIBinder *b, transaction_code_t code, const AParcel *in, AParcel *out) {
    (void)b;
    switch (code) {
    case CODE_ECHO: {
        int32_t v = 0;
        if (g_ndk.readInt32(in, &v) != STATUS_OK) return STATUS_BAD_VALUE;
        return g_ndk.writeInt32(out, v);
    }
    case CODE_ECHO_FD: {
        int fd = -1;
        uint32_t token = 0;
        if (g_ndk.readFd(in, &fd) != STATUS_OK || g_ndk.readUint32(in, &token) != STATUS_OK) return STATUS_BAD_VALUE;
        uint32_t got = 0;
        ssize_t n = read(fd, &got, sizeof got); /* 客户端传来的是管道读端，不能用 pread */
        close(fd);
        if (n != (ssize_t)sizeof got) return STATUS_BAD_VALUE;
        g_ndk.writeUint32(out, got);
        g_ndk.writeUint32(out, token);
        return STATUS_OK;
    }
    case CODE_REENTRY: {
        AIBinder *cb = 0;
        int32_t depth = 0;
        if (g_ndk.readStrongBinder(in, &cb) != STATUS_OK || g_ndk.readInt32(in, &depth) != STATUS_OK) return STATUS_BAD_VALUE;
        int32_t result = depth;
        if (cb) {
            AParcel *cin = 0, *cout = 0;
            /* 回调客户端：prepare 需要 transaction 输入 parcel */
            extern binder_status_t AIBinder_prepareTransaction(AIBinder *, AParcel **) __attribute__((weak));
            (void)cin;
            /* cb 是远端对象，先关联与客户端一致的类描述符 */
            static AIBinder_Class *cb_cls;
            if (!cb_cls) cb_cls = g_ndk.Class_define("io.github.shtouq.phantomcore.Callback", on_create, on_destroy, on_cb);
            if (cb_cls) g_ndk.associateClass(cb, cb_cls);
            binder_status_t st = AIBinder_prepareTransaction(cb, &cin);
            if (st == STATUS_OK) {
                g_ndk.writeInt32(cin, depth);
                st = g_ndk.transact(cb, CODE_CB, &cin, &cout, 0);
                if (st == STATUS_OK && cout) g_ndk.readInt32(cout, &result);
                if (cout) AParcel_delete(cout);
            }
            g_ndk.decStrong(cb);
            if (st != STATUS_OK) return st;
        }
        return g_ndk.writeInt32(out, result + 1);
    }
    case CODE_GETPID:
        return g_ndk.writeInt32(out, getpid());
    default:
        return STATUS_UNKNOWN_TRANSACTION;
    }
}

static binder_status_t on_dump(AIBinder *b, int fd, const char **args, uint32_t nargs) {
    (void)b; (void)args; (void)nargs;
    char buf[256];
    int n = snprintf(buf, sizeof buf, "pc.test dump nonce=%s pid=%d uid=%d\n", g_nonce, getpid(), getuid());
    (void)!write(fd, buf, (size_t)n);
    return STATUS_OK;
}

int main(int argc, char **argv) {
    const char *n = getenv(PC_POLY_ENV_NONCE);
    snprintf(g_nonce, sizeof g_nonce, "%s", n ? n : "none");
    if (ndk_load() != 0) return 1;
    AIBinder_Class *cls = g_ndk.Class_define("io.github.shtouq.phantomcore.TestService", on_create, on_destroy, on_transact);
    if (!cls) { fprintf(stderr, "pc_testservice: class define failed\n"); return 1; }
    g_ndk.Class_setOnDump(cls, on_dump);
    AIBinder *svc = g_ndk.new_(cls, 0);
    g_ndk.setMaxThreads(8);
    /* --ephemeral：死亡通知测试用的临时实例，注册为 "pc.test.ephemeral"，被 kill 后由客户端收到 binderDied */
    int ephemeral = 0;
    for (int i = 1; i < argc; i++) if (strcmp(argv[i], "--ephemeral") == 0) ephemeral = 1;
    const char *name = ephemeral ? "pc.test.ephemeral" : "pc.test";
    binder_status_t st = g_ndk.addService(svc, name);
    printf("pc_testservice: addService %s status=%d\n", name, st);
    fflush(stdout);
    if (st != STATUS_OK) return 1;
    g_ndk.joinThreadPool();
    return 0;
}
