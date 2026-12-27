/* PhantomCore M3: 最小虚拟 selinuxfs（宽容模式 permissive），供 servicemanager / libselinux 使用。
 * 实现的节点：
 *   enforce               读 "0"；写忽略
 *   status                struct selinux_status_t {version=1, sequence=0, enforcing=0, policyload=0}（一页）
 *   access                写 "scon tcon tclass req"，读回 "allowed decided auditallow auditdeny seqno flags"
 *   context               写上下文，只写不读（libselinux security_check_context）
 *   create / member / relabel / user : 写入后读回上下文
 *   policyvers            "33"
 *   mls                   "1"
 *   deny_unknown          "0"
 *   reject_unknown        "0"
 *   checkreqprot          "0"
 *   load / commit_pending_bools : 可写
 *   class/<cls>/index, class/<cls>/perms/<perm>
 *   policy                空
 *   /proc/<vpid>/attr/current  读写上下文（servicemanager 经 getcon 读取）
 * 除 status 与事务节点外的虚拟文件都用 memfd 承载。
 *
 * 事务节点 access/create/member/relabel/user 的语义是「写查询 -> 不 lseek 直接读应答」。
 * 已核对 GSI libselinux.so：selinux_check_access 在 0x1493c open %s/access、0x149d0 write、
 * 0x149fc read、0x14a84 close，中间无 lseek，sscanf "%x %x %x %x %u %x" 至少 5 个字段；
 * security_compute_create 调用的内部函数在 0x14b74 open %s/create、0x14d50 write、0x14d7c read，
 * 同样写后直接读，再 strdup 读到的内容。这两条路径都不调用 fstat。
 * memfd 写入后偏移停在末尾，随后的 read 读到 EOF，所以不能用 memfd。read/write 不在过滤器里，
 * 引擎无法在读写时介入。做法：每次 open 建一对 AF_UNIX SOCK_STREAM socketpair，
 *   - sv[0] 交给 Guest（普通低位 fd，不放进 cloaked 区间，Guest 自己 close 才不会 EBADF）；
 *   - sv[1] 由引擎持有（cloaked，Guest 看不到也关不掉），并预先写入允许应答。
 * Guest 写入的查询进入 sv[1] 的接收缓冲；Guest 随后 read sv[0] 读到预置应答。
 * sv[1] 必须保持打开，否则 Guest 写入会得到 EPIPE。
 * Guest 关闭 sv[0] 不被拦截，因此在后续 open 时用 ppoll 检查 sv[1] 是否 POLLHUP 来回收。
 * 对端 fd 列表登记在 cloak_base+1 的 memfd 里（cloaked、非 CLOEXEC），execve 后仍能回收。 */
#include <asm/unistd.h>
#include <linux/fcntl.h>
#include <sys/stat.h>
#include "raw.h"

#define PC_STATUS_SIZE 4 * sizeof(uint32_t)

/* selinuxfs 事务节点：写入后读出 */
enum sx_kind { SX_STATIC, SX_ACCESS, SX_CONTEXT, SX_ECHO, SX_WO };

/* 虚拟文件的 fd 由 Guest 持有并自己 close()，所以留在普通低位（不 cloaked）；
 * MFD_CLOEXEC 跟随 Guest 的 open flags，与 openat 语义一致。 */
static long memfd_rw(const void *data, size_t n, long flags) {
    /* 可读写 memfd：Guest 可能先写再读 */
    long fd = pc_shm_engine("pc-selinux", flags);
    if (fd < 0) return fd;
    if (n) pc_sys4(__NR_pwrite64, fd, data, n, 0);
    return fd;
}

/* context 节点用的空 memfd，语义与 memfd_rw 相同 */
static long memfd_guest(const void *data, size_t n, long flags) {
    return memfd_rw(data, n, flags);
}

static const struct { const char *name; const char *val; } k_static[] = {
    { "enforce", "0" }, { "policyvers", "33" }, { "mls", "1" }, { "deny_unknown", "0" },
    { "reject_unknown", "0" }, { "checkreqprot", "0" }, { "policy", "" },
    { "policy_capabilities", "" }, { "null", "" },
};

static int starts(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }

/* ---------------- 事务节点：socketpair + 预置应答 ---------------- */
#define SX_AF_UNIX 1
#define SX_SOCK_STREAM 1
#define SX_SOCK_CLOEXEC 02000000
#define SX_POLLHUP 0x0010
#define SX_POLLERR 0x0008
#define SX_POLLNVAL 0x0020
#define SX_F_SETFD 2
#define SX_F_GETFD 1
#define SX_F_DUPFD 0
#define SX_FD_CLOEXEC 1
#define SX_REG_SLOT 1          /* 登记表放在 cloak_base+1（+0 = vpid 表，动态槽从 +8 起） */
#define SX_REG_MAGIC 0x53585247u /* "SXRG" */
#define SX_REG_MAX 48          /* 最多同时挂起的事务 fd 对端数；cloaked 区间共 64 槽 */

struct sx_reg { uint32_t magic; uint32_t n; int32_t peer[SX_REG_MAX]; };
struct sx_pollfd { int fd; short events; short revents; };
struct sx_timespec { int64_t tv_sec; int64_t tv_nsec; };

/* access 应答：allowed=ffffffff decided=ffffffff auditallow=0 auditdeny=ffffffff seqno=0 flags=0 */
static const char SX_ACCESS_REPLY[] = "ffffffff ffffffff 0 ffffffff 0 0";
/* create 等：真实内核返回计算出的新上下文；这里无法看到 Guest 写入的源上下文（不拦截 write），
 * 退回固定的宽容上下文。 */
static const char SX_CREATE_REPLY[] = "u:r:shell:s0";

static atomic_flag sx_lock = ATOMIC_FLAG_INIT;
static void sx_lock_acquire(void) { while (atomic_flag_test_and_set_explicit(&sx_lock, memory_order_acquire)) {} }
static void sx_lock_release(void) { atomic_flag_clear_explicit(&sx_lock, memory_order_release); }

/* 取得登记表 fd；不存在则创建并固定到 cloak_base+1。失败返回 -1（此时退化为不登记，不回收） */
static long sx_reg_fd(void) {
    if (g_pc.cloak_base <= SX_REG_SLOT) return -1;
    long slot = g_pc.cloak_base + SX_REG_SLOT;
    struct sx_reg r;
    long n = pc_sys4(__NR_pread64, slot, &r, sizeof r, 0);
    if (n == (long)sizeof r && r.magic == SX_REG_MAGIC) return slot;
    if (pc_sys3(__NR_fcntl, slot, SX_F_GETFD, 0) >= 0) return -1; /* 槽位被别的 fd 占用，不动它 */
    long fd = pc_shm_engine("pc-selinux-reg", 0);
    if (fd < 0) return -1;
    memset(&r, 0, sizeof r);
    r.magic = SX_REG_MAGIC;
    pc_sys4(__NR_pwrite64, fd, &r, sizeof r, 0);
    if (fd != slot) {
        long d = pc_sys3(__NR_fcntl, fd, SX_F_DUPFD, slot); /* 非 CLOEXEC，execve 后保留 */
        pc_sys1(__NR_close, fd);
        if (d < 0) return -1;
        if (d != slot) { pc_sys1(__NR_close, d); return -1; }
    }
    return slot;
}

static void sx_reg_load(long rf, struct sx_reg *r) {
    memset(r, 0, sizeof *r);
    r->magic = SX_REG_MAGIC;
    if (rf >= 0) pc_sys4(__NR_pread64, rf, r, sizeof *r, 0);
    if (r->n > SX_REG_MAX) r->n = SX_REG_MAX;
}
static void sx_reg_save(long rf, const struct sx_reg *r) {
    if (rf >= 0) pc_sys4(__NR_pwrite64, rf, r, sizeof *r, 0);
}

/* 回收 Guest 已关闭那一端的对端：对端出现 POLLHUP 说明 Guest 端全部关闭 */
static void sx_reclaim(struct sx_reg *r) {
    uint32_t k = 0;
    for (uint32_t i = 0; i < r->n; i++) {
        struct sx_pollfd p = { r->peer[i], 0, 0 };
        struct sx_timespec z = { 0, 0 };
        long pr = pc_sys5(__NR_ppoll, &p, 1, &z, 0, 0);
        int dead = pr > 0 && (p.revents & (SX_POLLHUP | SX_POLLERR | SX_POLLNVAL));
        if (pr < 0 || pc_sys3(__NR_fcntl, r->peer[i], SX_F_GETFD, 0) < 0) dead = 1;
        if (dead) pc_sys1(__NR_close, r->peer[i]);
        else r->peer[k++] = r->peer[i];
    }
    r->n = k;
}

/* 把 fd 搬到 cloaked 区间（非 CLOEXEC），关闭原 fd */
static long sx_cloak_keep(long fd) {
    if (g_pc.cloak_base <= 0) return fd;
    long n = pc_sys3(__NR_fcntl, fd, SX_F_DUPFD, g_pc.cloak_base + 8);
    if (n < 0) return fd; /* 搬不动就留在原处，仍保持打开 */
    pc_sys1(__NR_close, fd);
    return n;
}

/* 若 fd 落在 cloaked 区间，搬到低位，否则 Guest close 会得到 EBADF */
static long sx_lower(long fd) {
    if (g_pc.cloak_base <= 0 || fd < g_pc.cloak_base) return fd;
    long n = pc_sys3(__NR_fcntl, fd, SX_F_DUPFD, 0);
    pc_sys1(__NR_close, fd);
    return n;
}

/* is_access=1 预置 access 允许应答，否则预置固定上下文 */
static long sx_txn_open(int is_access, long flags) {
    sx_lock_acquire();
    long rf = sx_reg_fd();
    struct sx_reg r;
    sx_reg_load(rf, &r);
    sx_reclaim(&r);

    int sv[2] = { -1, -1 };
    long rc = pc_sys4(__NR_socketpair, SX_AF_UNIX, SX_SOCK_STREAM | SX_SOCK_CLOEXEC, 0, sv);
    if (rc < 0) { sx_reg_save(rf, &r); sx_lock_release(); return rc; }
    long g = sv[0], p = sv[1];
    const char *rep = is_access ? SX_ACCESS_REPLY : SX_CREATE_REPLY;
    size_t rl = strlen(rep);
    long w = pc_sys3(__NR_write, p, rep, rl);
    if (w != (long)rl) {
        pc_sys1(__NR_close, g); pc_sys1(__NR_close, p);
        sx_reg_save(rf, &r); sx_lock_release();
        return w < 0 ? w : -EIO;
    }
    p = sx_cloak_keep(p);
    g = sx_lower(g);
    if (g < 0) { pc_sys1(__NR_close, p); sx_reg_save(rf, &r); sx_lock_release(); return g; }
    /* socketpair 用了 SOCK_CLOEXEC；Guest 未要求 O_CLOEXEC 时清掉，保持与 open 语义一致 */
    if (!(flags & O_CLOEXEC)) pc_sys3(__NR_fcntl, g, SX_F_SETFD, 0);

    if (r.n < SX_REG_MAX) r.peer[r.n++] = (int32_t)p;
    /* 登记表满：对端仍保持打开（不泄漏到 Guest，只是本次不登记，进程退出时释放） */
    sx_reg_save(rf, &r);
    sx_lock_release();
    return g;
}

/* 虚拟目录：列出固定子项 */
struct pc_dirent64_local { uint64_t d_ino; int64_t d_off; unsigned short d_reclen; unsigned char d_type; char d_name[]; };

long pc_selinux_open(const char *guest, const char *host, long flags, long mode) {
    const char *sub = guest + strlen("/sys/fs/selinux");
    if (*sub == '/') sub++;
    (void)host; (void)mode;

    if (*sub == 0) {
        /* 目录本身：若 rootfs 内存在则用真实目录，否则返回 memfd 目录内容不可行，退回空目录 memfd */
        long fd = pc_sys4(__NR_openat, -100, host, flags, mode);
        if (fd >= 0) return fd;
        return memfd_rw("", 0, flags);
    }
    if (strcmp(sub, "status") == 0) {
        long fd = pc_shm_engine("pc-selinux-status", flags);
        if (fd < 0) return fd;
        pc_sys3(__NR_ftruncate, fd, g_pc_host_page_size, 0);
        uint32_t st[4] = { 1, 0, 0, 0 };
        pc_sys4(__NR_pwrite64, fd, st, sizeof st, 0);
        return fd;
    }
    if (strcmp(sub, "access") == 0) return sx_txn_open(1, flags);
    for (size_t i = 0; i < sizeof k_static / sizeof k_static[0]; i++) {
        if (strcmp(sub, k_static[i].name) == 0) {
            const char *v = k_static[i].val;
            return memfd_rw(v, strlen(v), flags);
        }
    }
    if (strcmp(sub, "context") == 0) return memfd_guest("", 0, flags); /* 只写：写入成功即可，Guest 随后 close */
    if (strcmp(sub, "create") == 0 || strcmp(sub, "member") == 0 ||
        strcmp(sub, "relabel") == 0 || strcmp(sub, "user") == 0)
        return sx_txn_open(0, flags);
    if (starts(sub, "class/") || starts(sub, "booleans") || starts(sub, "initial_contexts")) {
        /* class/<cls>/index -> 递增编号；perms/<perm> -> 位序号。简化：返回固定数字 */
        const char *v = strstr(sub, "/perms/") ? "1" : "1";
        return memfd_rw(v, strlen(v), flags);
    }
    if (strcmp(sub, "load") == 0 || strcmp(sub, "commit_pending_bools") == 0) return memfd_rw("", 0, flags);
    /* 未知节点：若 rootfs 里有同名文件就直通 */
    long fd = pc_sys4(__NR_openat, -100, host, flags, mode);
    if (fd >= 0) return fd;
    return -ENOENT;
}

/* /proc/<pid>/attr/current：返回固定上下文。由 procfs 调用方转发。 */
long pc_selinux_attr_current(int32_t vpid, long flags) {
    const char *ctx = vpid == 1 ? "u:r:init:s0" : "u:r:shell:s0";
    return memfd_rw(ctx, strlen(ctx) + 1, flags);
}
