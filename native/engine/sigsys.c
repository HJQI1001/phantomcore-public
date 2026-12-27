/* PhantomCore M3: SIGSYS 处理器（架构 3.3 节核心，补充：用户态 kill 产生的 SIGSYS 转发给 Guest 自己的处理器） */
#include <stdint.h>
#include <signal.h>
#include <ucontext.h>
#include <linux/sched.h>
#include <linux/seccomp.h>
#include "raw.h"

/* trampoline 段起止符号，由链接器生成 */
extern char __start_pc_tramp[], __stop_pc_tramp[];

/* 唯一允许发 svc 的地方；过滤器按 [__start_pc_tramp, __stop_pc_tramp) 放行 */
__asm__(".section pc_tramp,\"ax\",@progbits\n.balign 4\n"
        ".global pc_raw_syscall6\n.hidden pc_raw_syscall6\n.type pc_raw_syscall6,%function\n"
        "pc_raw_syscall6:\n hint #34\n mov x8,x0\n mov x0,x1\n mov x1,x2\n mov x2,x3\n mov x3,x4\n"
        " mov x4,x5\n mov x5,x6\n svc #0\n ret\n.previous\n");

struct pc_ksigaction { void *handler; unsigned long flags; void *restorer; uint64_t mask; };
#define PC_SIGBIT(s) (1ull << ((s) - 1))
static struct pc_ksigaction g_guest_sigsys;  /* Guest 眼中的 SIGSYS 处理器 */

long pc_dispatch(long nr, const uint64_t a[6], ucontext_t *uc);      /* 本引擎拦下的，返回值或 -errno */
long pc_host_filtered(long nr, const uint64_t a[6]);                  /* 宿主 zygote 过滤器拦下的 */

static long pc_virt_sigaction(const uint64_t a[6]) {
    int sig = (int)a[0];
    const struct pc_ksigaction *in = (const void *)a[1];
    struct pc_ksigaction *old = (void *)a[2], tmp;
    if (a[3] != sizeof(uint64_t)) return -22;
    if (sig == SIGSYS) {                     /* 不下发内核，只记账 */
        struct pc_ksigaction prev = g_guest_sigsys;
        if (in) g_guest_sigsys = *in;
        if (old) *old = prev;
        return 0;
    }
    if (in) { tmp = *in; tmp.mask &= ~PC_SIGBIT(SIGSYS); }
    return pc_raw_syscall6(PC_NR_rt_sigaction, sig, in ? (long)&tmp : 0, (long)old, 8, 0, 0);
}

/* 必须改 uc_sigmask：在 handler 里直接调 sigprocmask 会被 sigreturn 覆盖 */
static long pc_virt_sigprocmask(const uint64_t a[6], ucontext_t *uc) {
    uint64_t *cur = (uint64_t *)&uc->uc_sigmask, set;
    if (a[3] != sizeof(uint64_t)) return -22;
    uint64_t before = *cur;
    if (a[1]) {
        set = *(const uint64_t *)a[1] & ~PC_SIGBIT(SIGSYS);
        switch ((int)a[0]) {
        case SIG_BLOCK:   *cur |= set; break;
        case SIG_UNBLOCK: *cur &= ~set; break;
        case SIG_SETMASK: *cur = set; break;
        default: return -22;
        }
    }
    if (a[2]) *(uint64_t *)a[2] = before;
    return 0;
}

/* 把非 seccomp 来源的 SIGSYS 交给 Guest 登记的处理器；没有则按默认动作终止 */
static void pc_forward_guest_sigsys(siginfo_t *si, ucontext_t *uc) {
    void *h = g_guest_sigsys.handler;
    if (h == (void *)SIG_IGN) return;
    if (h == (void *)SIG_DFL || h == 0) {
        struct pc_ksigaction dfl = {0};
        pc_raw_syscall6(PC_NR_rt_sigaction, SIGSYS, (long)&dfl, 0, 8, 0, 0);
        pc_raw_syscall6(__NR_tgkill, pc_sys0(__NR_getpid), pc_sys0(__NR_gettid), SIGSYS, 0, 0, 0);
        return;
    }
    if (g_guest_sigsys.flags & SA_SIGINFO) {
        ((void (*)(int, siginfo_t *, void *))h)(SIGSYS, si, uc);
    } else {
        ((void (*)(int))h)(SIGSYS);
    }
}

static void pc_sigsys_handler(int sig, siginfo_t *si, void *ctx) {
    ucontext_t *uc = ctx;
    (void)sig;
    if (si->si_code != 1 /* SYS_SECCOMP */) { pc_forward_guest_sigsys(si, uc); return; }
    long nr = (long)uc->uc_mcontext.regs[8];
    uint64_t a[6];
    for (int i = 0; i < 6; i++) a[i] = uc->uc_mcontext.regs[i];
    long r;
    if (si->si_errno != (int)PC_SECCOMP_COOKIE) r = pc_host_filtered(nr, a);
    else if (nr == PC_NR_rt_sigaction) r = pc_virt_sigaction(a);
    else if (nr == PC_NR_rt_sigprocmask) r = pc_virt_sigprocmask(a, uc);
    else r = pc_dispatch(nr, a, uc);
    uc->uc_mcontext.regs[0] = (uint64_t)r;           /* 只改 x0；不碰 x18/sp */
}

int pc_sigsys_install(void) {
    struct pc_ksigaction sa = {0};
    sa.handler = (void *)pc_sigsys_handler;
    /* SA_NODEFER：handler 内若被 Guest 异步信号打断且其又触发 TRAP，可重入而不是被内核强杀 */
    /* 不用 SA_ONSTACK：SIGSYS 是同步的系统调用陷入，须在线程当前栈上处理；
     * bionic 的 sigaltstack 只有 16KB（带保护页），路径改写放不下。 */
    sa.flags = SA_SIGINFO | SA_NODEFER;
    long r = pc_raw_syscall6(PC_NR_rt_sigaction, SIGSYS, (long)&sa, 0, 8, 0, 0);
    if (r) return (int)r;
    uint64_t unb = PC_SIGBIT(SIGSYS);
    return (int)pc_raw_syscall6(PC_NR_rt_sigprocmask, SIG_UNBLOCK, (long)&unb, 0, 8, 0, 0);
}

/* 安装 seccomp 过滤器（trampoline 区间 + cloak_base） */
int pc_filter_install(void) {
    static struct sock_filter f[PC_BPF_MAX];
    size_t n = pc_build_filter(f, (uintptr_t)__start_pc_tramp, (uintptr_t)__stop_pc_tramp,
                               (uint32_t)g_pc.cloak_base);
    struct { unsigned short len; struct sock_filter *filter; } prog = { (unsigned short)n, f };
    if (pc_sys5(__NR_prctl, 38 /* PR_SET_NO_NEW_PRIVS */, 1, 0, 0, 0) != 0) return -1;
    return (int)pc_sys3(__NR_seccomp, 1 /* SECCOMP_SET_MODE_FILTER */, 0, &prog);
}
