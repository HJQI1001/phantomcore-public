/* PhantomCore: 最小 Seccomp-BPF 过滤器生成（架构 3.2 节原文，拦截清单见该节表格） */
#include <errno.h>
#include <linux/audit.h>
#include <linux/fcntl.h>
#include <linux/sched.h>
#include <linux/seccomp.h>
#include <sys/mman.h>
#include "pc/pc_sc.h"

#define ARG_LO(i) (offsetof(struct seccomp_data, args) + 8u * (i)) /* 小端低 32 位 */
#define LD(off)        f[n++] = (struct sock_filter)BPF_STMT(BPF_LD|BPF_W|BPF_ABS, (uint32_t)(off))
#define RET(v)         f[n++] = (struct sock_filter)BPF_STMT(BPF_RET|BPF_K, (v))
#define JMP(op,k,t,e)  f[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP|(op)|BPF_K, (k), (t), (e))
#define TRAP           (SECCOMP_RET_TRAP | PC_SECCOMP_COOKIE)
#define TRAP_NR(x)     do { JMP(BPF_JEQ, (x), 0, 1); RET(TRAP); } while (0)
#define TRAP_RANGE(a,b) do { JMP(BPF_JGE, (a), 0, 2); JMP(BPF_JGT, (b), 1, 0); RET(TRAP); } while (0)
#define ENOSYS_NR(x)   do { JMP(BPF_JEQ, (x), 0, 1); RET(SECCOMP_RET_ERRNO | ENOSYS); } while (0)

size_t pc_build_filter(struct sock_filter *f, uintptr_t lo, uintptr_t hi, uint32_t cloak_base) {
    size_t n = 0;
    LD(offsetof(struct seccomp_data, arch));
    JMP(BPF_JEQ, AUDIT_ARCH_AARCH64, 1, 0);
    RET(SECCOMP_RET_KILL_PROCESS);
    /* 1. trampoline 放行（防递归） */
    LD(offsetof(struct seccomp_data, instruction_pointer) + 4);
    JMP(BPF_JEQ, (uint32_t)((uint64_t)lo >> 32), 0, 4);
    LD(offsetof(struct seccomp_data, instruction_pointer));
    JMP(BPF_JGE, (uint32_t)lo, 0, 2);
    JMP(BPF_JGE, (uint32_t)hi, 1, 0);
    RET(SECCOMP_RET_ALLOW);
    LD(offsetof(struct seccomp_data, nr));
    /* 2. 带参数条件的规则；每段结束时重新装载 nr */
    JMP(BPF_JEQ, PC_NR_ioctl, 0, 6);            /* binder ioctl ('b') 与 KSU 驱动 ioctl ('K') */
    LD(ARG_LO(1));
    f[n++] = (struct sock_filter)BPF_STMT(BPF_ALU|BPF_AND|BPF_K, 0xff00u);
    JMP(BPF_JEQ, (uint32_t)'b' << 8, 1, 0);
    JMP(BPF_JEQ, (uint32_t)'K' << 8, 0, 1);
    RET(TRAP);
    RET(SECCOMP_RET_ALLOW);
    JMP(BPF_JEQ, PC_NR_prctl, 0, 4);            /* 仅拦截旧版 KSU 魔数 0xDEADBEEF，普通 prctl 零开销直通 */
    LD(ARG_LO(0));
    JMP(BPF_JEQ, 0xDEADBEEFu, 0, 1);
    RET(TRAP);
    RET(SECCOMP_RET_ALLOW);
    JMP(BPF_JEQ, PC_NR_socket, 0, 6);           /* 仅拦截 AF_NETLINK + NETLINK_ROUTE，TCP/UDP/UNIX 直通 */
    LD(ARG_LO(0));
    JMP(BPF_JEQ, 16u, 0, 3);
    LD(ARG_LO(2));
    JMP(BPF_JEQ, 0u, 0, 1);
    RET(TRAP);
    RET(SECCOMP_RET_ALLOW);
    JMP(BPF_JEQ, PC_NR_getsockopt, 0, 6);       /* 仅拦截 SOL_SOCKET + SO_PEERCRED */
    LD(ARG_LO(1));
    JMP(BPF_JEQ, 1u, 0, 3);
    LD(ARG_LO(2));
    JMP(BPF_JEQ, 17u, 0, 1);
    RET(TRAP);
    RET(SECCOMP_RET_ALLOW);
    JMP(BPF_JEQ, PC_NR_mmap, 0, 4);             /* libbinder 事务区映射 */
    LD(ARG_LO(3));
    JMP(BPF_JEQ, MAP_PRIVATE | MAP_NORESERVE, 0, 1);
    RET(TRAP);
    RET(SECCOMP_RET_ALLOW);
    JMP(BPF_JEQ, PC_NR_clone, 0, 4);            /* 线程放行，进程创建接管 */
    LD(ARG_LO(0));
    JMP(BPF_JSET, CLONE_THREAD, 1, 0);
    RET(TRAP);
    RET(SECCOMP_RET_ALLOW);
    JMP(BPF_JEQ, PC_NR_close, 0, 4);            /* 保护 cloaked fd */
    LD(ARG_LO(0));
    JMP(BPF_JGE, cloak_base, 0, 1);
    RET(TRAP);
    RET(SECCOMP_RET_ALLOW);
    JMP(BPF_JEQ, PC_NR_dup3, 0, 6);             /* 源与目标都不得落在 cloaked 区间 */
    LD(ARG_LO(0));
    JMP(BPF_JGE, cloak_base, 2, 0);
    LD(ARG_LO(1));
    JMP(BPF_JGE, cloak_base, 0, 1);
    RET(TRAP);
    RET(SECCOMP_RET_ALLOW);
    JMP(BPF_JEQ, PC_NR_dup, 0, 4);
    LD(ARG_LO(0));
    JMP(BPF_JGE, cloak_base, 0, 1);
    RET(TRAP);
    RET(SECCOMP_RET_ALLOW);
    JMP(BPF_JEQ, PC_NR_fcntl, 0, 10);           /* fd>=base 陷入；低 fd 的 F_DUPFD/F_DUPFD_CLOEXEC 目标>=base 也陷入 */
    LD(ARG_LO(0));
    JMP(BPF_JGE, cloak_base, 6, 0);
    LD(ARG_LO(1));
    JMP(BPF_JEQ, F_DUPFD, 2, 0);
    JMP(BPF_JEQ, F_DUPFD_CLOEXEC, 1, 0);
    RET(SECCOMP_RET_ALLOW);
    LD(ARG_LO(2));
    JMP(BPF_JGE, cloak_base, 0, 1);
    RET(TRAP);
    RET(SECCOMP_RET_ALLOW);
    /* 3. 无条件规则 */
    ENOSYS_NR(PC_NR_clone3); ENOSYS_NR(PC_NR_openat2);
    ENOSYS_NR(PC_NR_close_range); ENOSYS_NR(PC_NR_execveat);
    TRAP_NR(PC_NR_openat); TRAP_NR(PC_NR_newfstatat); TRAP_NR(PC_NR_fstat); TRAP_NR(PC_NR_statx);
    TRAP_NR(PC_NR_faccessat); TRAP_NR(PC_NR_faccessat2); TRAP_NR(PC_NR_readlinkat);
    TRAP_NR(PC_NR_getdents64); TRAP_NR(PC_NR_getcwd); TRAP_NR(PC_NR_chdir);
    TRAP_RANGE(PC_NR_setxattr_first, PC_NR_xattr_last);
    TRAP_NR(PC_NR_inotify_add_watch); TRAP_NR(PC_NR_mknodat); TRAP_NR(PC_NR_mkdirat);
    TRAP_NR(PC_NR_unlinkat); TRAP_NR(PC_NR_symlinkat); TRAP_NR(PC_NR_linkat);
    TRAP_NR(PC_NR_renameat); TRAP_NR(PC_NR_renameat2); TRAP_NR(PC_NR_statfs);
    TRAP_NR(PC_NR_truncate); TRAP_NR(PC_NR_fchmodat); TRAP_NR(PC_NR_fchownat);
    TRAP_NR(PC_NR_utimensat); TRAP_NR(PC_NR_connect); TRAP_NR(PC_NR_bind);
    TRAP_NR(PC_NR_recvfrom); TRAP_NR(PC_NR_recvmsg);
    TRAP_NR(PC_NR_execve); TRAP_NR(PC_NR_reboot);
    TRAP_NR(PC_NR_wait4); TRAP_NR(PC_NR_waitid); TRAP_NR(PC_NR_kill); TRAP_NR(PC_NR_tkill);
    TRAP_NR(PC_NR_tgkill); TRAP_NR(PC_NR_rt_sigqueueinfo); TRAP_NR(PC_NR_rt_tgsigqueueinfo);
    TRAP_NR(PC_NR_rt_sigaction); TRAP_NR(PC_NR_rt_sigprocmask);
    TRAP_RANGE(PC_NR_setregid, PC_NR_setfsgid);
    TRAP_RANGE(PC_NR_setpgid, PC_NR_setgroups);
    TRAP_NR(PC_NR_uname);
    TRAP_RANGE(PC_NR_getpid, PC_NR_gettid);
    RET(SECCOMP_RET_ALLOW);
    return n;
}
