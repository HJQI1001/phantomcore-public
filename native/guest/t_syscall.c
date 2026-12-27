/* PhantomCore AC-03: t_syscall —— 拦截一致性测试。
 * 用法：t_syscall --all --sigsys-abuse --threads 8
 * 对清单内可测调用分别经 libc 与内联 svc 发起，比较结果；
 * 输出逐调用对照表与汇总：
 *   t_syscall: <name> libc=<..> svc=<..> match=<yes|no>
 *   t_syscall: sigsys-abuse <case> <PASS|FAIL>
 *   t_syscall: threads=<n> errors=<n>
 *   t_syscall: summary checks=<n> mismatch=<n> bypass=<n> failed=<n> result=<PASS|FAIL> 一致|不一致
 */
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>
#include "guest_common.h"

#ifndef AT_MINSIGSTKSZ
#define AT_MINSIGSTKSZ 51
#endif

static int g_checks, g_mismatch, g_bypass, g_fail;

static void row(const char *name, long libc_ret, long svc_ret, int match) {
    printf("t_syscall: %-22s libc=%ld svc=%ld match=%s\n", name, libc_ret, svc_ret, match ? "yes" : "no");
    g_checks++;
    if (!match) { g_mismatch++; g_fail++; }
}

static void abuse(const char *name, int ok) {
    printf("t_syscall: sigsys-abuse %-28s %s\n", name, ok ? "PASS" : "FAIL");
    if (!ok) g_fail++;
}

/* 读取 /proc/self/status 字段 */
static int status_field(const char *key, char *out, size_t cap) {
    int fd = open("/proc/self/status", O_RDONLY);
    if (fd < 0) return -1;
    char buf[8192];
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = 0;
    char *p = strstr(buf, key);
    if (!p) return -1;
    p += strlen(key);
    while (*p == '\t' || *p == ' ') p++;
    size_t i = 0;
    while (*p && *p != '\n' && i + 1 < cap) out[i++] = *p++;
    out[i] = 0;
    return 0;
}

static atomic_long g_thr_err;
static atomic_int g_stop;

static void *thr_fn(void *arg) {
    (void)arg;
    long cnt = 0;
    while (!atomic_load(&g_stop) && cnt < 100000) {
        long a = pc_raw_svc(172, 0, 0, 0, 0, 0, 0);
        long b = getpid();
        if (a != b) atomic_fetch_add(&g_thr_err, 1);
        cnt++;
    }
    return 0;
}

static volatile sig_atomic_t g_guest_sigsys_called;
static void guest_sigsys(int s, siginfo_t *si, void *uc) {
    (void)s; (void)si; (void)uc;
    g_guest_sigsys_called = 1;
}

static volatile sig_atomic_t g_alt_open_ok;
static void altstack_usr1(int s) {
    (void)s;
    int ok = 0;
    for (int i = 0; i < 1000; i++) {
        long fd = pc_raw_svc(56, -100, (long)"/system/build.prop", O_RDONLY | O_CLOEXEC, 0, 0, 0);
        if (fd >= 0) { close((int)fd); ok++; }
    }
    g_alt_open_ok = ok;
}

int main(int argc, char **argv) {
    int all = pc_arg_flag(argc, argv, "--all");
    int do_abuse = pc_arg_flag(argc, argv, "--sigsys-abuse");
    long threads = pc_arg_long(argc, argv, "--threads", 0);
    (void)all;

    /* getpid */
    row("getpid", getpid(), pc_raw_svc(172, 0, 0, 0, 0, 0, 0), getpid() == pc_raw_svc(172, 0, 0, 0, 0, 0, 0));
    row("getppid", getppid(), pc_raw_svc(173, 0, 0, 0, 0, 0, 0), getppid() == pc_raw_svc(173, 0, 0, 0, 0, 0, 0));
    row("getuid", getuid(), pc_raw_svc(174, 0, 0, 0, 0, 0, 0), getuid() == pc_raw_svc(174, 0, 0, 0, 0, 0, 0));
    row("geteuid", geteuid(), pc_raw_svc(175, 0, 0, 0, 0, 0, 0), geteuid() == pc_raw_svc(175, 0, 0, 0, 0, 0, 0));
    row("getgid", getgid(), pc_raw_svc(176, 0, 0, 0, 0, 0, 0), getgid() == pc_raw_svc(176, 0, 0, 0, 0, 0, 0));
    row("getegid", getegid(), pc_raw_svc(177, 0, 0, 0, 0, 0, 0), getegid() == pc_raw_svc(177, 0, 0, 0, 0, 0, 0));
    row("gettid", (long)syscall(__NR_gettid), pc_raw_svc(178, 0, 0, 0, 0, 0, 0),
        (long)syscall(__NR_gettid) == pc_raw_svc(178, 0, 0, 0, 0, 0, 0));

    /* openat / newfstatat / faccessat：路径虚拟化应一致 */
    {
        struct stat s1, s2;
        int r1 = stat("/system/build.prop", &s1);
        long e1 = r1 ? errno : 0;
        long r2 = pc_raw_svc(79, -100, (long)"/system/build.prop", (long)&s2, 0, 0, 0);
        row("newfstatat build.prop", r1 ? -e1 : (long)s1.st_size, r2 < 0 ? r2 : (long)s2.st_size,
            (r1 == 0) == (r2 == 0) && (r1 || s1.st_size == s2.st_size));
        int f1 = open("/system/build.prop", O_RDONLY);
        long f2 = pc_raw_svc(56, -100, (long)"/system/build.prop", O_RDONLY, 0, 0, 0);
        row("openat build.prop", f1, f2, (f1 >= 0) == (f2 >= 0));
        if (f1 >= 0) close(f1);
        if (f2 >= 0) close((int)f2);
        long a1 = access("/system/bin/sh", X_OK);
        long a2 = pc_raw_svc(48, -100, (long)"/system/bin/sh", X_OK, 0, 0, 0);
        row("faccessat sh", a1 ? -errno : 0, a2, (a1 == 0) == (a2 == 0));
        char b1[256], b2[256];
        ssize_t l1 = readlink("/proc/self/exe", b1, sizeof b1 - 1);
        long l2 = pc_raw_svc(78, -100, (long)"/proc/self/exe", (long)b2, sizeof b2 - 1, 0, 0);
        if (l1 > 0) b1[l1] = 0;
        if (l2 > 0) b2[l2] = 0;
        row("readlinkat /proc/self/exe", l1, l2, l1 > 0 && l1 == l2 && memcmp(b1, b2, (size_t)l1) == 0);
        printf("t_syscall: exe libc='%s'\n", l1 > 0 ? b1 : "");
        char c1[512], c2[512];
        char *g1 = getcwd(c1, sizeof c1);
        long g2 = pc_raw_svc(17, (long)c2, sizeof c2, 0, 0, 0, 0);
        row("getcwd", g1 ? (long)strlen(c1) : -1, g2, g1 && g2 > 0 && strcmp(c1, c2) == 0);
    }

    /* pid 必须是虚拟 pid：guest_init 为 1，本进程 pid 应远小于宿主 pid（不能直接判定，仅记录） */
    printf("t_syscall: pid=%d ppid=%d uid=%d\n", getpid(), getppid(), getuid());

    /* Seccomp / TracerPid */
    {
        char sec[32] = "", tr[32] = "";
        status_field("Seccomp:", sec, sizeof sec);
        status_field("TracerPid:", tr, sizeof tr);
        printf("t_syscall: Seccomp: %s TracerPid: %s\n", sec, tr);
        int ok = strcmp(sec, "2") == 0 && strcmp(tr, "0") == 0;
        printf("t_syscall: status check %s\n", ok ? "PASS" : "FAIL");
        if (!ok) g_fail++;
    }

    if (do_abuse) {
        /* 1. Guest 安装自己的 SIGSYS 处理器：引擎应记账但不替换自身 handler，内联 svc 仍被接管 */
        struct sigaction sa, old;
        memset(&sa, 0, sizeof sa);
        sa.sa_sigaction = guest_sigsys;
        sa.sa_flags = SA_SIGINFO;
        sigaction(SIGSYS, &sa, &old);
        long p1 = pc_raw_svc(172, 0, 0, 0, 0, 0, 0);
        abuse("replace SIGSYS handler, svc trapped", p1 == getpid() && !g_guest_sigsys_called);
        sigaction(SIGSYS, &old, 0);

        /* 2. Guest 阻塞 SIGSYS：引擎安装时应已解除阻塞；再次阻塞后执行被拦截调用 */
        sigset_t set;
        sigemptyset(&set);
        sigaddset(&set, SIGSYS);
        sigprocmask(SIG_BLOCK, &set, 0);
        long p2 = pc_raw_svc(172, 0, 0, 0, 0, 0, 0);
        abuse("block SIGSYS, svc trapped", p2 == getpid());
        sigprocmask(SIG_UNBLOCK, &set, 0);

        /* 3. 忽略 SIGSYS */
        signal(SIGSYS, SIG_IGN);
        long p3 = pc_raw_svc(172, 0, 0, 0, 0, 0, 0);
        abuse("ignore SIGSYS, svc trapped", p3 == getpid());
        signal(SIGSYS, SIG_DFL);

        /* 4. 备用信号栈（带保护页）内连续 1000 次 openat（§4.3 #6） */
        unsigned long ps = (unsigned long)sysconf(_SC_PAGESIZE);
        unsigned long ms = getauxval(AT_MINSIGSTKSZ);
        unsigned long want = ms + 32768u;
        if (want < 65536u) want = 65536u;
        size_t ssz = (size_t)((want + ps - 1u) & ~(ps - 1u));
        void *mem = mmap(0, ssz + ps, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        int alt_ok = 0;
        if (mem != MAP_FAILED) {
            (void)mprotect(mem, ps, PROT_NONE);
            stack_t ss = { .ss_sp = (char *)mem + ps, .ss_size = ssz, .ss_flags = 0 }, oss;
            if (sigaltstack(&ss, &oss) == 0) {
                struct sigaction asa, oasa;
                memset(&asa, 0, sizeof asa);
                asa.sa_handler = altstack_usr1;
                asa.sa_flags = SA_ONSTACK;
                g_alt_open_ok = 0;
                if (sigaction(SIGUSR1, &asa, &oasa) == 0) {
                    raise(SIGUSR1);
                    sigaction(SIGUSR1, &oasa, 0);
                }
                sigaltstack(&oss, 0);
                alt_ok = (int)g_alt_open_ok;
            }
            munmap(mem, ssz + ps);
        }
        printf("t_syscall: sigaltstack openat %d/1000 %s (ss_size=%zu AT_MINSIGSTKSZ=%lu)\n",
               alt_ok, alt_ok == 1000 ? "PASS" : "FAIL", ssz, ms);
        if (alt_ok != 1000) g_fail++;
    }

    if (threads > 0) {
        if (threads > 64) threads = 64;
        pthread_t th[64];
        atomic_store(&g_stop, 0);
        for (long i = 0; i < threads; i++) pthread_create(&th[i], 0, thr_fn, 0);
        for (long i = 0; i < threads; i++) pthread_join(th[i], 0);
        long errs = atomic_load(&g_thr_err);
        printf("t_syscall: threads=%ld iterations_per_thread=100000 errors=%ld %s\n", threads, errs, errs ? "FAIL" : "PASS");
        if (errs) g_fail++;
    }

    /* 绕过计数：svc 与 libc 不一致即视为绕过 */
    g_bypass = g_mismatch;
    printf("t_syscall: summary checks=%d mismatch=%d bypass=%d failed=%d result=%s %s\n",
           g_checks, g_mismatch, g_bypass, g_fail, g_fail == 0 ? "PASS" : "FAIL",
           g_mismatch == 0 ? "一致" : "不一致");
    return g_fail == 0 ? 0 : 1;
}
