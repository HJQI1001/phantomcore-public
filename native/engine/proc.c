/* PhantomCore M5: clone/fork、wait4/waitid、kill、execve 与 PID 翻译。
 *  - clone 不带 CLONE_THREAD 一律按 fork：剥掉 CLONE_VM|CLONE_VFORK；去掉 CHILD_SETTID，
 *    子进程自己把 vtid 写入 ctid；传了新栈时在子进程改 uc 的 sp。
 *  - 只虚拟化主线程 id（tid==pid），其他线程保留宿主 tid。
 *  - execve：校验目标后，对 nativeLibraryDir/libphantom_ulx.so 做一次真实 execve（PID 不变）。 */
#include <asm/unistd.h>
#include <linux/fcntl.h>
#include <linux/sched.h>
#include <ucontext.h>
#include <signal.h>
#include "raw.h"
#include "pc/pc_ulx.h"

#define PC_SIGBIT(s) (1ull << ((s) - 1))

/* 读取 /proc/<pid>/stat 第 22 字段 starttime */
uint64_t pc_host_starttime(int32_t host_pid) {
    char path[64], buf[1024];
    pc_sb_t sb;
    pc_sb_init(&sb, path, sizeof path);
    pc_sb_str(&sb, "/proc/");
    pc_sb_i64(&sb, host_pid);
    pc_sb_str(&sb, "/stat");
    long fd = pc_sys4(__NR_openat, -100, path, O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0) return 0;
    long n = pc_sys3(__NR_read, fd, buf, sizeof buf - 1);
    pc_sys1(__NR_close, fd);
    if (n <= 0) return 0;
    buf[n] = 0;
    const char *p = buf;
    while (*p && *p != ')') p++; /* 跳过 comm */
    if (*p) p++;
    /* 跳过第 3..21 个字段，停在第 22 个 starttime 上。
     * starttime 在进程整个生命周期（含 execve、僵尸态）内不变；第 23 个 vsize 会变。 */
    int field = 2;
    while (*p && field < 21) {
        while (*p == ' ') p++;
        while (*p && *p != ' ') p++;
        field++;
    }
    while (*p == ' ') p++;
    uint64_t v = 0;
    pc_parse_u64(p, &v, 0);
    return v;
}

static pc_vpid_entry_t *self_entry(void) {
    if (!g_pc.vpid || g_pc.self_slot < 0) return 0;
    return &g_pc.vpid->e[g_pc.self_slot];
}

int32_t pc_self_vpid(void) {
    pc_vpid_entry_t *e = self_entry();
    return e ? e->vpid : (int32_t)pc_sys0(__NR_getpid);
}

/* vpid -> host pid，校验 starttime 防宿主 PID 复用 */
int32_t pc_host_of_vpid(int32_t vpid) {
    if (!g_pc.vpid) return 0;
    int s = pc_vpid_find_vpid(g_pc.vpid, vpid);
    if (s < 0) return 0;
    pc_vpid_entry_t *e = &g_pc.vpid->e[s];
    if (e->host_starttime && pc_host_starttime(e->host_pid) != e->host_starttime) return 0;
    return e->host_pid;
}

/* ---------------- clone / fork ---------------- */
long pc_sys_clone(const uint64_t a[6], void *ucp) {
    ucontext_t *uc = ucp;
    uint64_t flags = a[0];
    /* AArch64 ABI 要求子进程/线程用户栈 16 字节对齐（§4.3，置于 CLONE_THREAD 直通前） */
    if (a[1] && (a[1] & 15u)) return -EINVAL;
    if (flags & CLONE_THREAD) return pc_sys5(__NR_clone, a[0], a[1], a[2], a[3], a[4]);
    if (!g_pc.vpid) return pc_sys5(__NR_clone, a[0], a[1], a[2], a[3], a[4]);

    pc_vpid_entry_t *me = self_entry();
    int slot = pc_vpid_reserve(g_pc.vpid, me ? me->vpid : 0, g_pc.euid, g_pc.egid, 0, 0);
    if (slot < 0) return -EAGAIN;
    int32_t child_vpid = g_pc.vpid->e[slot].vpid;
    if (me) {
        pc_strlcpy(g_pc.vpid->e[slot].guest_exe, me->guest_exe, sizeof me->guest_exe);
        g_pc.vpid->e[slot].vpgid = me->vpgid;
        g_pc.vpid->e[slot].vsid = me->vsid;
    }
    uint64_t nf = flags & ~(uint64_t)(CLONE_VM | CLONE_VFORK | CLONE_CHILD_SETTID);
    int *ptid = (int *)a[2];
    int *ctid = (int *)a[4];
    long r = pc_sys5(__NR_clone, nf, 0, (nf & CLONE_PARENT_SETTID) ? a[2] : 0, a[3], 0);
    if (r == 0) {
        /* 子进程 */
        pc_buf_reset_after_fork();
        int32_t hp = (int32_t)pc_sys0(__NR_getpid);
        pc_vpid_publish(g_pc.vpid, slot, child_vpid, hp, pc_host_starttime(hp));
        g_pc.self_slot = slot;
        pc_binder_after_fork();
        pc_overlay_after_fork();
        pc_ksu_after_fork();
        pc_meta_after_fork();
        if ((flags & CLONE_CHILD_SETTID) && ctid) *ctid = child_vpid;
        if (a[1] && uc) uc->uc_mcontext.sp = a[1];
        (void)ptid;
        return 0;
    }
    if (r < 0) {
        pc_vpid_release(g_pc.vpid, slot, child_vpid);
        return r;
    }
    pc_vpid_publish(g_pc.vpid, slot, child_vpid, (int32_t)r, pc_host_starttime((int32_t)r));
    if ((flags & CLONE_PARENT_SETTID) && ptid) *ptid = child_vpid;
    return child_vpid;
}

/* ---------------- wait ---------------- */
struct pc_siginfo_min { int si_signo, si_errno, si_code, pad; int pid; uint32_t uid; int status; };

static void reap_host(int32_t host_pid) {
    if (!g_pc.vpid) return;
    int s = pc_vpid_find_host(g_pc.vpid, host_pid);
    if (s >= 0) pc_vpid_release(g_pc.vpid, s, g_pc.vpid->e[s].vpid);
}

static int32_t vpid_of_host(int32_t hp) {
    int s = g_pc.vpid ? pc_vpid_find_host(g_pc.vpid, hp) : -1;
    return s >= 0 ? g_pc.vpid->e[s].vpid : hp;
}

/* pid 必须按 32 位有符号数解释：AArch64 上 int 实参只保证低 32 位（-1 常为 0x00000000ffffffff） */
static long translate_wait_pid(int32_t pid, int32_t *host_out) {
    /* 返回 0 继续；<0 错误 */
    if (pid > 0) {
        int32_t h = pc_host_of_vpid(pid);
        if (!h) return -ECHILD;
        *host_out = h;
        return 0;
    }
    *host_out = pid; /* -1 任意；0 / < -1 进程组：内核按宿主 pgid，Guest pgid 与宿主不同，退化为任意子进程 */
    if (pid == 0 || pid < -1) *host_out = -1;
    return 0;
}

/* ---------------- kill ---------------- */
static long do_kill(int32_t vpid, int sig) {
    if (!g_pc.vpid) return -ESRCH;
    if (vpid > 0) {
        int32_t h = pc_host_of_vpid(vpid);
        if (!h) return -ESRCH;
        return pc_sys2(__NR_kill, h, sig);
    }
    /* 0：本进程组；-1：所有进程；< -1：指定进程组。都只作用于表内进程 */
    pc_vpid_entry_t *me = self_entry();
    long last = -ESRCH, sent = 0;
    for (uint32_t i = 0; i < PC_VPID_SLOTS; i++) {
        pc_vpid_entry_t *e = &g_pc.vpid->e[i];
        uint32_t st = atomic_load(&e->state);
        if (st != PC_VP_LIVE && st != PC_VP_RESERVED) continue;
        int match = 0;
        if (vpid == -1) match = e->vpid != 1 || me == e;
        else if (vpid == 0) match = me && e->vpgid == me->vpgid;
        else match = e->vpgid == -vpid;
        if (!match || !e->host_pid) continue;
        if (e->host_starttime && pc_host_starttime(e->host_pid) != e->host_starttime) continue;
        if (sig == 0) { sent = 1; continue; }
        long r = pc_sys2(__NR_kill, e->host_pid, sig);
        if (r == 0) sent = 1; else last = r;
    }
    return sent ? 0 : last;
}

long pc_proc_syscall(long nr, const uint64_t a[6], void *uc) {
    (void)uc;
    pc_vpid_entry_t *me = self_entry();
    switch (nr) {
    case PC_NR_getpid:
        return pc_self_vpid();
    case PC_NR_gettid: {
        long tid = pc_sys0(__NR_gettid);
        long pid = pc_sys0(__NR_getpid);
        return tid == pid ? pc_self_vpid() : tid;
    }
    case __NR_getppid: {
        if (!me || me->vppid <= 0) return me ? 0 : pc_sys0(__NR_getppid);
        /* 父进程已退出时按 init 处理 */
        if (g_pc.vpid && pc_vpid_find_vpid(g_pc.vpid, me->vppid) < 0) return 1;
        return me->vppid;
    }
    case __NR_getpgid: case __NR_getsid: {
        int32_t v = (int32_t)a[0];
        pc_vpid_entry_t *e = me;
        if (v != 0) {
            int s = g_pc.vpid ? pc_vpid_find_vpid(g_pc.vpid, v) : -1;
            if (s < 0) return -ESRCH;
            e = &g_pc.vpid->e[s];
        }
        if (!e) return -ESRCH;
        return nr == __NR_getpgid ? e->vpgid : e->vsid;
    }
    case __NR_setpgid: {
        int32_t v = (int32_t)a[0], pg = (int32_t)a[1];
        pc_vpid_entry_t *e = me;
        if (v != 0) {
            int s = g_pc.vpid ? pc_vpid_find_vpid(g_pc.vpid, v) : -1;
            if (s < 0) return -ESRCH;
            e = &g_pc.vpid->e[s];
        }
        if (!e) return -ESRCH;
        if (pg < 0) return -EINVAL;
        e->vpgid = pg == 0 ? e->vpid : pg;
        return 0;
    }
    case __NR_setsid: {
        if (!me) return -ESRCH;
        if (me->vpgid == me->vpid) return -EPERM;
        me->vsid = me->vpgid = me->vpid;
        return me->vpid;
    }
    case PC_NR_kill:
        return do_kill((int32_t)a[0], (int)a[1]);
    case PC_NR_tkill: {
        /* tkill(tid)：主线程 tid==vpid 时翻译，否则视为宿主 tid */
        int32_t h = pc_host_of_vpid((int32_t)a[0]);
        return pc_sys2(__NR_tkill, h ? h : (long)a[0], a[1]);
    }
    case PC_NR_tgkill: {
        int32_t h = pc_host_of_vpid((int32_t)a[0]);
        long tid = (long)a[1];
        int32_t th = pc_host_of_vpid((int32_t)tid);
        if (!h) h = (int32_t)a[0];
        if ((int32_t)tid == (int32_t)a[0] && th) tid = th;
        return pc_sys3(__NR_tgkill, h, tid, a[2]);
    }
    case PC_NR_rt_sigqueueinfo: {
        int32_t h = pc_host_of_vpid((int32_t)a[0]);
        if (!h) return -ESRCH;
        return pc_sys3(nr, h, a[1], a[2]);
    }
    case PC_NR_rt_tgsigqueueinfo: {
        int32_t h = pc_host_of_vpid((int32_t)a[0]);
        if (!h) return -ESRCH;
        return pc_sys4(nr, h, a[1], a[2], a[3]);
    }
    case PC_NR_wait4: {
        int32_t hp;
        long r = translate_wait_pid((int32_t)a[0], &hp);
        if (r) return r;
        r = pc_sys4(__NR_wait4, (long)hp, a[1], a[2], a[3]);
        if (r > 0) {
            int32_t v = vpid_of_host((int32_t)r);
            int *st = (int *)a[1];
            int stopped = st && ((*st & 0xff) == 0x7f);
            if (!stopped && !((long)a[2] & 2 /* WUNTRACED */ && 0)) reap_host((int32_t)r);
            return v;
        }
        return r;
    }
    case PC_NR_waitid: {
        /* idtype/id/options 都是 32 位参数，高 32 位不可信 */
        long idtype = (int32_t)a[0], id = (int32_t)a[1];
        long hid = id;
        if (idtype == 1 /* P_PID */) {
            int32_t h = pc_host_of_vpid((int32_t)id);
            if (!h) return -ECHILD;
            hid = h;
        } else if (idtype == 2 /* P_PGID */) {
            hid = 0;
            idtype = 0;
        }
        struct pc_siginfo_min *si = (void *)a[2];
        long r = pc_sys5(__NR_waitid, idtype, hid, si, a[3], a[4]);
        if (r == 0 && si && si->pid) {
            int32_t hp = si->pid;
            si->pid = vpid_of_host(hp);
            if (si->si_code == 1 || si->si_code == 2 || si->si_code == 3) {
                if (!((long)a[3] & 0x01000000 /* WNOWAIT */)) reap_host(hp);
            }
        }
        return r;
    }
    default:
        return -ENOSYS;
    }
}

/* ---------------- execve ---------------- */
static long read_at(long fd, void *buf, size_t n, long off) {
    size_t got = 0;
    while (got < n) {
        long r = pc_sys4(__NR_pread64, fd, (char *)buf + got, n - got, off + (long)got);
        if (r <= 0) return got ? (long)got : r;
        got += (size_t)r;
    }
    return (long)got;
}

/* 追加一个参数到扁平缓冲，返回新偏移，溢出返回 -1 */
static long arg_put(char *buf, long off, long cap, const char *s) {
    size_t l = strlen(s) + 1;
    if (off + (long)l > cap) return -1;
    memcpy(buf + off, s, l);
    return off + (long)l;
}

/* execve 一次调用所需的大缓冲 */
typedef struct exec_scratch {
    char flat_argv[16384], flat_env[32768], tmp_argv[16384];
    char b_root[PC_ENGINE_STR + 8], b_run[PC_ENGINE_STR + 8], b_ulx[PC_ENGINE_STR + 8];
} exec_scratch_t;

long pc_sys_execve(const char *path, char *const argv[], char *const envp[], void *ucp) {
    ucontext_t *uc = ucp;
    if (!path) return -EFAULT;
    pc_pathbuf_t *pb = pc_buf_get();
    int kind;
    long r = pc_path_resolve(-100, path, 1, pb, &kind);
    if (r) { pc_buf_put(pb); return r; }
    if (kind != PC_PK_ROOT) { pc_buf_put(pb); return -EACCES; }

    exec_scratch_t *sc = pc_scratch_alloc(sizeof *sc);
    if (!sc) { pc_buf_put(pb); return -ENOMEM; }
    /* 读取开头，处理 #! */
    long ao = 0, eo = 0;
    int argc = 0, envc = 0;
    char guest_execfn[PC_PATH_MAX];
    pc_strlcpy(guest_execfn, path, sizeof guest_execfn);
    char cur_guest[PC_PATH_MAX];
    pc_strlcpy(cur_guest, pb->a, sizeof cur_guest);

    char shead[256];
    int depth = 0;
    char sb_interp[PC_PATH_MAX], sb_arg[256];
    int sb_has_arg = 0;
    for (;;) {
        long fd = pc_sys4(__NR_openat, -100, pb->b, O_RDONLY | O_CLOEXEC, 0);
        if (fd < 0) { r = fd; goto out; }
        long n = read_at(fd, shead, sizeof shead - 1, 0);
        pc_sys1(__NR_close, fd);
        if (n < 0) { r = n; goto out; }
        shead[n] = 0;
        if (!(n >= 2 && shead[0] == '#' && shead[1] == '!')) break;
        if (++depth > 4) { r = -ELOOP; goto out; }
        /* 解析 "#! interp [arg]" */
        char *p = shead + 2;
        while (*p == ' ' || *p == '\t') p++;
        char *s = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\n') p++;
        char save = *p;
        *p = 0;
        pc_strlcpy(sb_interp, s, sizeof sb_interp);
        sb_has_arg = 0;
        if (save && save != '\n') {
            p++;
            while (*p == ' ' || *p == '\t') p++;
            char *q = p;
            while (*p && *p != '\n') p++;
            while (p > q && (p[-1] == ' ' || p[-1] == '\t')) p--;
            *p = 0;
            if (*q) { pc_strlcpy(sb_arg, q, sizeof sb_arg); sb_has_arg = 1; }
        }
        if (!sb_interp[0]) { r = -ENOEXEC; goto out; }
        /* 新 argv = interp [arg] 脚本路径 原 argv[1..]；第一层时原 argv 来自调用者 */
        long nao = 0;
        nao = arg_put(sc->tmp_argv, nao, sizeof sc->tmp_argv, sb_interp);
        if (sb_has_arg && nao >= 0) nao = arg_put(sc->tmp_argv, nao, sizeof sc->tmp_argv, sb_arg);
        if (nao >= 0) nao = arg_put(sc->tmp_argv, nao, sizeof sc->tmp_argv, cur_guest);
        if (depth == 1 && argv) {
            for (int i = 1; argv[i] && nao >= 0; i++) nao = arg_put(sc->tmp_argv, nao, sizeof sc->tmp_argv, argv[i]);
        } else if (depth > 1) {
            /* 已扁平化：跳过第一个 */
            long k = 0;
            int idx = 0;
            while (k < ao) {
                if (idx >= 1 && nao >= 0) nao = arg_put(sc->tmp_argv, nao, sizeof sc->tmp_argv, sc->flat_argv + k);
                k += (long)strlen(sc->flat_argv + k) + 1;
                idx++;
            }
        }
        if (nao < 0) { r = -E2BIG; goto out; }
        memcpy(sc->flat_argv, sc->tmp_argv, (size_t)nao);
        ao = nao;
        argc = -1;
        r = pc_path_resolve(-100, sb_interp, 1, pb, &kind);
        if (r) goto out;
        pc_strlcpy(cur_guest, pb->a, sizeof cur_guest);
    }

    /* 校验 ELF64 / AArch64 */
    {
        unsigned char eh[64];
        long fd = pc_sys4(__NR_openat, -100, pb->b, O_RDONLY | O_CLOEXEC, 0);
        if (fd < 0) { r = fd; goto out; }
        long n = read_at(fd, eh, sizeof eh, 0);
        pc_sys1(__NR_close, fd);
        if (n < 64 || eh[0] != 0x7f || eh[1] != 'E' || eh[2] != 'L' || eh[3] != 'F') { r = -ENOEXEC; goto out; }
        if (eh[4] != 2 || eh[5] != 1) { r = -ENOEXEC; goto out; }
        uint16_t mach = (uint16_t)(eh[18] | (eh[19] << 8));
        if (mach != 183) { r = -ENOEXEC; goto out; }
    }

    /* 扁平化 argv（非脚本时） */
    if (argc == 0) {
        ao = 0;
        if (argv) for (int i = 0; argv[i]; i++) {
            ao = arg_put(sc->flat_argv, ao, sizeof sc->flat_argv, argv[i]);
            if (ao < 0) { r = -E2BIG; goto out; }
            argc++;
        }
        if (argc == 0) { ao = arg_put(sc->flat_argv, 0, sizeof sc->flat_argv, ""); argc = 1; }
    } else {
        argc = 0;
        for (long k = 0; k < ao; argc++) k += (long)strlen(sc->flat_argv + k) + 1;
    }
    eo = 0;
    if (envp) for (int i = 0; envp[i]; i++) {
        eo = arg_put(sc->flat_env, eo, sizeof sc->flat_env, envp[i]);
        if (eo < 0) { r = -E2BIG; goto out; }
        envc++;
    }

    /* 记录 guest_exe：路径 + argv */
    if (self_entry()) {
        char *dst = self_entry()->guest_exe;
        size_t cap = sizeof self_entry()->guest_exe;
        pc_sb_t sb;
        pc_sb_init(&sb, dst, cap);
        pc_sb_str(&sb, cur_guest);
        pc_sb_mem(&sb, "", 1);
        for (long k = 0, i = 0; i < argc; i++) {
            size_t l = strlen(sc->flat_argv + k);
            if (sb.len + l + 2 >= cap) break;
            pc_sb_mem(&sb, sc->flat_argv + k, l);
            pc_sb_mem(&sb, "", 1);
            k += (long)l + 1;
        }
        pc_strlcpy(g_pc.exe, cur_guest, sizeof g_pc.exe);
    }

    /* 写入参数文件：files/run/x/<pid>，新 stub 读取后删除 */
    {
        char xf[PC_ENGINE_STR + 48];
        pc_sb_t sb;
        int32_t pid = (int32_t)pc_sys0(__NR_getpid);
        pc_sb_init(&sb, xf, sizeof xf);
        pc_sb_str(&sb, g_pc.run_dir);
        pc_sb_str(&sb, "/x/");
        pc_sb_i64(&sb, pid);
        long xfd = pc_sys4(__NR_openat, -100, xf, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (xfd < 0) { r = xfd; goto out; }
        /* 头部：magic, argc, envc, depth, guest 目标路径, execfn */
        uint32_t hdr[4] = { 0x31584c55u, (uint32_t)argc, (uint32_t)envc, (uint32_t)depth };
        pc_sys3(__NR_write, xfd, hdr, sizeof hdr);
        char nb[PC_PATH_MAX];
        memset(nb, 0, sizeof nb);
        pc_strlcpy(nb, cur_guest, sizeof nb);
        pc_sys3(__NR_write, xfd, nb, sizeof nb);
        memset(nb, 0, sizeof nb);
        pc_strlcpy(nb, guest_execfn, sizeof nb);
        pc_sys3(__NR_write, xfd, nb, sizeof nb);
        pc_sys3(__NR_write, xfd, sc->flat_argv, ao);
        pc_sys3(__NR_write, xfd, sc->flat_env, eo);
        pc_sys1(__NR_close, xfd);
    }

    /* 信号掩码 = uc_sigmask 去掉 SIGSYS 以外... 架构：设为 uc_sigmask 去掉 SIGSYS */
    {
        uint64_t m = uc ? *(uint64_t *)&uc->uc_sigmask : 0;
        m &= ~PC_SIGBIT(SIGSYS);
        pc_sys4(__NR_rt_sigprocmask, SIG_SETMASK, &m, 0, 8);
    }

    /* 真实 execve 加载器 */
    {
        char *nargv[16];
        char b_vfd[48], b_cloak[48];
        pc_sb_t sb;
        pc_sb_init(&sb, b_vfd, sizeof b_vfd);
        pc_sb_str(&sb, "--vpid-fd=");
        pc_sb_i64(&sb, g_pc.vpid_fd);
        pc_sb_init(&sb, b_cloak, sizeof b_cloak);
        pc_sb_str(&sb, "--cloak-base=");
        pc_sb_i64(&sb, g_pc.cloak_base);
        pc_sb_init(&sb, sc->b_root, sizeof sc->b_root); pc_sb_str(&sb, "--root="); pc_sb_str(&sb, g_pc.root);
        pc_sb_init(&sb, sc->b_run, sizeof sc->b_run); pc_sb_str(&sb, "--run="); pc_sb_str(&sb, g_pc.run_dir);
        pc_sb_init(&sb, sc->b_ulx, sizeof sc->b_ulx); pc_sb_str(&sb, "--ulx="); pc_sb_str(&sb, g_pc.ulx);
        int k = 0;
        nargv[k++] = g_pc.ulx;
        nargv[k++] = "--exec";
        nargv[k++] = g_pc.filter_on ? "--inherited" : "--nofilter";
        nargv[k++] = sc->b_root;
        nargv[k++] = sc->b_run;
        nargv[k++] = sc->b_ulx;
        nargv[k++] = b_vfd;
        nargv[k++] = b_cloak;
        if (g_pc.debuggable) nargv[k++] = "--debuggable";
        nargv[k++] = 0;
        char *nenv[1] = { 0 };
        r = pc_sys3(__NR_execve, g_pc.ulx, nargv, nenv);
    }
    /* execve 成功不会返回 */
out:
    pc_scratch_free(sc, sizeof *sc);
    pc_buf_put(pb);
    return r;
}
