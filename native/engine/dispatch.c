/* PhantomCore M3: nr -> 子系统分发；路径缓冲池 */
#include <ucontext.h>
#include "raw.h"

pc_engine_t g_pc;

/* ---- 路径缓冲池：静态槽位，CAS 申请，handler 可重入 ---- */
#define PC_BUF_SLOTS 8
static pc_pathbuf_t g_bufs[PC_BUF_SLOTS];
static _Atomic int g_buf_used[PC_BUF_SLOTS];

pc_pathbuf_t *pc_buf_get(void) {
    for (;;) {
        for (int i = 0; i < PC_BUF_SLOTS; i++) {
            int expect = 0;
            if (atomic_compare_exchange_strong(&g_buf_used[i], &expect, 1)) return &g_bufs[i];
        }
        /* 槽位全被占用只可能是同线程重入层数过多；让出 CPU 再试 */
        pc_sys4(__NR_sched_yield, 0, 0, 0, 0);
    }
}
void pc_buf_put(pc_pathbuf_t *b) {
    int i = (int)(b - g_bufs);
    if (i >= 0 && i < PC_BUF_SLOTS) atomic_store(&g_buf_used[i], 0);
}
/* fork 后子进程里其他线程不存在，槽位全部归还 */
void pc_buf_reset_after_fork(void) {
    for (int i = 0; i < PC_BUF_SLOTS; i++) atomic_store(&g_buf_used[i], 0);
}

/* 宿主 zygote 自带过滤器发出的 SIGSYS（cookie 不同）：默认 -ENOSYS，set*id 虚拟成功 */
long pc_host_filtered(long nr, const uint64_t a[6]) {
    switch (nr) {
    case __NR_setuid: case __NR_setgid: case __NR_setreuid: case __NR_setregid:
    case __NR_setresuid: case __NR_setresgid: case __NR_setgroups:
        return 0;
    case __NR_setfsuid: case __NR_setfsgid:
        return pc_cred_syscall(nr == __NR_setfsuid ? __NR_getuid : __NR_getgid, a);
    default:
        return -ENOSYS;
    }
}

long pc_dispatch(long nr, const uint64_t a[6], ucontext_t *uc) {
    switch (nr) {
    /* 路径虚拟化 */
    case PC_NR_openat: case PC_NR_newfstatat: case PC_NR_fstat: case PC_NR_statx:
    case PC_NR_faccessat: case PC_NR_faccessat2: case PC_NR_readlinkat:
    case PC_NR_getdents64: case PC_NR_getcwd: case PC_NR_chdir:
    case PC_NR_inotify_add_watch: case PC_NR_mknodat: case PC_NR_mkdirat:
    case PC_NR_unlinkat: case PC_NR_symlinkat: case PC_NR_linkat:
    case PC_NR_renameat: case PC_NR_renameat2: case PC_NR_statfs:
    case PC_NR_truncate: case PC_NR_fchmodat: case PC_NR_fchownat:
    case PC_NR_utimensat:
        return pc_path_syscall(nr, a);
    case PC_NR_bind: case PC_NR_connect:
        return pc_sys_socketaddr(nr, a);
    case PC_NR_socket:
        return pc_net_socket(a);
    case PC_NR_getsockopt:
        return pc_net_getsockopt(a);
    case PC_NR_recvfrom:
        return pc_net_recvfrom(a);
    case PC_NR_recvmsg:
        return pc_net_recvmsg(a);
    /* binder / KSU 虚拟驱动 / libbinder 事务区 */
    case PC_NR_ioctl:
        if (pc_ksu_is_fd((long)a[0])) {
            return pc_ksu_ioctl((long)a[0], (unsigned long)a[1], (void *)a[2]);
        }
        return pc_binder_ioctl((long)a[0], (unsigned long)a[1], (void *)a[2]);
    case PC_NR_reboot:
        return pc_ksu_reboot(a);
    case PC_NR_prctl:
        return pc_ksu_prctl(a);
    case PC_NR_uname:
        return pc_sys_uname((void *)a[0]);
    case PC_NR_mmap:
        return pc_binder_mmap(a);
    /* 进程与 vpid */
    case PC_NR_clone:
        return pc_sys_clone(a, uc);
    case PC_NR_execve:
        return pc_sys_execve((const char *)a[0], (char *const *)a[1], (char *const *)a[2], uc);
    case PC_NR_getpid: case PC_NR_gettid: case __NR_getppid:
    case PC_NR_wait4: case PC_NR_waitid: case PC_NR_kill: case PC_NR_tkill:
    case PC_NR_tgkill: case PC_NR_rt_sigqueueinfo: case PC_NR_rt_tgsigqueueinfo:
    case __NR_getpgid: case __NR_getsid: case __NR_setpgid: case __NR_setsid:
        return pc_proc_syscall(nr, a, uc);
    /* cloaked fd 保护 */
    case PC_NR_close: case PC_NR_dup: case PC_NR_dup3: case PC_NR_fcntl:
        return pc_cloak_guard(nr, a);
    /* xattr 族：路径类改写后直通，fd 类直接直通 */
    default:
        if (nr >= PC_NR_setxattr_first && nr <= PC_NR_xattr_last) return pc_path_syscall(nr, a);
        if ((nr >= PC_NR_setregid && nr <= PC_NR_setfsgid) ||
            nr == __NR_getgroups || nr == __NR_setgroups ||
            (nr >= PC_NR_getpid && nr <= PC_NR_gettid))
            return pc_cred_syscall(nr, a);
        return -ENOSYS;
    }
}
