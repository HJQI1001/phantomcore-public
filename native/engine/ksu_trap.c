/* PhantomCore M3-1b: 协议级 KernelSU 拦截引擎（freestanding，零 su 二进制，零宿主提权）。
 *  - 主协议：reboot(0xFEE1DEAD, 0x28121969, cmd, arg) -> 匿名虚拟 [ksu_driver] FD -> ioctl。
 *  - 旧版协议：legacy_prctl_compat 默认关闭；开启后仅授权 UID 响应 prctl(0xDEADBEEF, ...)。
 *  - 未授权 UID 恒定时间查表后返回 -EINVAL；提权仅修改 cred.c 虚拟凭据。 */
#include <asm/unistd.h>
#include <linux/fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include "raw.h"
#include "pc/pc_ctl.h"
#include "pc/pc_ksu.h"

#define PC_KSU_FD_SLOTS     16
#define PC_KSU_POLICY_CAP   32768u
#define PC_KSU_AT_EMPTY     0x1000 /* PC_ALLOW:Linux AT_EMPTY_PATH */

typedef struct pc_ksu_fd_ent {
    int      used;
    int      guest_fd;
    int      cloak_fd;
    uint64_t dev;
    uint64_t ino;
    uint32_t owner_uid;
    uint64_t last_use;
} pc_ksu_fd_ent_t;

static _Atomic int g_ksu_lock;
static char g_ksu_cfg_path[PC_ENGINE_STR + 32];
static int g_ksu_present;
static uint64_t g_ksu_ino;
static int64_t g_ksu_mtime_sec;
static int64_t g_ksu_mtime_nsec;
static int64_t g_ksu_size;
static pc_ksu_policy_t g_ksu_pol;
static pc_ksu_fd_ent_t g_ksu_fds[PC_KSU_FD_SLOTS];
static uint64_t g_ksu_tick;

static void ksu_lock(void) {
    int expect = 0;
    while (!atomic_compare_exchange_weak(&g_ksu_lock, &expect, 1)) {
        expect = 0;
        pc_sys4(__NR_sched_yield, 0, 0, 0, 0);
    }
}

static void ksu_unlock(void) {
    atomic_store(&g_ksu_lock, 0);
}

static void ksu_policy_reload_locked(void) {
    if (!g_ksu_cfg_path[0]) {
        memset(&g_ksu_pol, 0, sizeof(g_ksu_pol));
        g_ksu_present = 0;
        return;
    }
    struct stat st;
    int present = (pc_sys4(__NR_newfstatat, -100, g_ksu_cfg_path, &st, AT_SYMLINK_NOFOLLOW) == 0);
    if (present == g_ksu_present) {
        if (!present) return;
        if ((uint64_t)st.st_ino == g_ksu_ino &&
            (int64_t)st.st_mtim.tv_sec == g_ksu_mtime_sec &&
            (int64_t)st.st_mtim.tv_nsec == g_ksu_mtime_nsec &&
            (int64_t)st.st_size == g_ksu_size) {
            return;
        }
    }
    g_ksu_present = present;
    if (!present) {
        g_ksu_ino = 0u;
        g_ksu_mtime_sec = 0;
        g_ksu_mtime_nsec = 0;
        g_ksu_size = 0;
        memset(&g_ksu_pol, 0, sizeof(g_ksu_pol));
        return;
    }
    g_ksu_ino = (uint64_t)st.st_ino;
    g_ksu_mtime_sec = (int64_t)st.st_mtim.tv_sec;
    g_ksu_mtime_nsec = (int64_t)st.st_mtim.tv_nsec;
    g_ksu_size = (int64_t)st.st_size;

    long fd = pc_sys4(__NR_openat, -100, g_ksu_cfg_path, O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0) {
        memset(&g_ksu_pol, 0, sizeof(g_ksu_pol));
        return;
    }
    char *buf = pc_scratch_alloc(PC_KSU_POLICY_CAP);
    pc_ksu_policy_t *tmp = pc_scratch_alloc(sizeof(*tmp));
    if (!buf || !tmp) {
        if (buf) pc_scratch_free(buf, PC_KSU_POLICY_CAP);
        if (tmp) pc_scratch_free(tmp, sizeof(*tmp));
        pc_sys1(__NR_close, fd);
        return;
    }
    size_t got = 0u;
    while (got + 1u < PC_KSU_POLICY_CAP) {
        long r = pc_sys3(__NR_read, fd, buf + got, PC_KSU_POLICY_CAP - 1u - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    pc_sys1(__NR_close, fd);
    buf[got] = '\0';
    (void)pc_ksu_parse_policy_text(buf, got, tmp, 0);
    memcpy(&g_ksu_pol, tmp, sizeof(g_ksu_pol));
    pc_scratch_free(tmp, sizeof(*tmp));
    pc_scratch_free(buf, PC_KSU_POLICY_CAP);
}

void pc_ksu_init(void) {
    atomic_store(&g_ksu_lock, 0);
    g_ksu_cfg_path[0] = '\0';
    g_ksu_present = 0;
    g_ksu_ino = 0u;
    g_ksu_mtime_sec = 0;
    g_ksu_mtime_nsec = 0;
    g_ksu_size = 0;
    g_ksu_tick = 0u;
    memset(&g_ksu_pol, 0, sizeof(g_ksu_pol));
    memset(g_ksu_fds, 0, sizeof(g_ksu_fds));
    for (int i = 0; i < PC_KSU_FD_SLOTS; i++) g_ksu_fds[i].cloak_fd = -1;
    if (!g_pc.run_dir[0]) return;
    pc_sb_t sb;
    pc_sb_init(&sb, g_ksu_cfg_path, sizeof(g_ksu_cfg_path));
    pc_sb_str(&sb, g_pc.run_dir);
    pc_sb_str(&sb, "/ksu_policy.cfg");
    if (sb.overflow) {
        g_ksu_cfg_path[0] = '\0';
        return;
    }
    ksu_lock();
    ksu_policy_reload_locked();
    ksu_unlock();
}

/* fork 后子进程不继承旧 [ksu_driver] 槽位，避免跨进程复用失效授权 */
void pc_ksu_after_fork(void) {
    atomic_store(&g_ksu_lock, 0);
    for (int i = 0; i < PC_KSU_FD_SLOTS; i++) {
        if (g_ksu_fds[i].used && g_ksu_fds[i].cloak_fd >= 0) {
            pc_uncloak_close(g_ksu_fds[i].cloak_fd);
        }
        g_ksu_fds[i].used = 0;
        g_ksu_fds[i].cloak_fd = -1;
    }
}

static void ksu_reclaim_stale_locked(void) {
    for (int i = 0; i < PC_KSU_FD_SLOTS; i++) {
        pc_ksu_fd_ent_t *e = &g_ksu_fds[i];
        if (!e->used) continue;
        struct stat st;
        if (pc_sys4(__NR_newfstatat, e->guest_fd, "", &st, PC_KSU_AT_EMPTY) != 0 ||
            (uint64_t)st.st_dev != e->dev || (uint64_t)st.st_ino != e->ino) {
            if (e->cloak_fd >= 0) pc_uncloak_close(e->cloak_fd);
            e->used = 0;
            e->cloak_fd = -1;
        }
    }
}

static int ksu_find_slot_locked(int fd) {
    struct stat st;
    if (fd < 0 || pc_sys4(__NR_newfstatat, fd, "", &st, PC_KSU_AT_EMPTY) != 0) return -1;
    uint64_t dev = (uint64_t)st.st_dev;
    uint64_t ino = (uint64_t)st.st_ino;
    for (int i = 0; i < PC_KSU_FD_SLOTS; i++) {
        pc_ksu_fd_ent_t *e = &g_ksu_fds[i];
        if (e->used && e->guest_fd == fd && e->dev == dev && e->ino == ino) {
            e->last_use = ++g_ksu_tick;
            return i;
        }
    }
    return -1;
}

int pc_ksu_is_fd(long fd) {
    int ifd = (int32_t)fd;
    if (ifd < 0) return 0;
    ksu_lock();
    int hit = (ksu_find_slot_locked(ifd) >= 0);
    ksu_unlock();
    return hit;
}

static long ksu_alloc_driver_fd(uint32_t owner_uid) {
    long gfd = pc_shm_engine("ksu_driver", O_CLOEXEC);
    if (gfd < 0) return gfd;
    struct stat st;
    if (pc_sys4(__NR_newfstatat, gfd, "", &st, PC_KSU_AT_EMPTY) != 0) {
        pc_sys1(__NR_close, gfd);
        return -EIO;
    }
    long dup_raw = pc_sys3(__NR_fcntl, gfd, F_DUPFD_CLOEXEC, 0);
    if (dup_raw < 0) {
        pc_sys1(__NR_close, gfd);
        return dup_raw;
    }
    long cfd = pc_cloak_fd(dup_raw);
    if (cfd < 0) {
        pc_sys1(__NR_close, dup_raw);
        pc_sys1(__NR_close, gfd);
        return cfd;
    }
    (void)pc_sys3(__NR_fcntl, cfd, F_SETFD, FD_CLOEXEC);

    ksu_lock();
    ksu_reclaim_stale_locked();
    int victim = 0;
    uint64_t oldest = 0xFFFFFFFFFFFFFFFFull;
    for (int i = 0; i < PC_KSU_FD_SLOTS; i++) {
        if (!g_ksu_fds[i].used) { victim = i; break; }
        if (g_ksu_fds[i].last_use < oldest) { oldest = g_ksu_fds[i].last_use; victim = i; }
    }
    if (g_ksu_fds[victim].used && g_ksu_fds[victim].cloak_fd >= 0) {
        pc_uncloak_close(g_ksu_fds[victim].cloak_fd);
    }
    pc_ksu_fd_ent_t *e = &g_ksu_fds[victim];
    e->used = 1;
    e->guest_fd = (int)gfd;
    e->cloak_fd = (int)cfd;
    e->dev = (uint64_t)st.st_dev;
    e->ino = (uint64_t)st.st_ino;
    e->owner_uid = owner_uid;
    e->last_use = ++g_ksu_tick;
    ksu_unlock();
    return gfd;
}

/* M3-1c: 仅放行 PC_CTL_RESETPROP 与 PC_CTL_VMOUNT，严禁转发 KSU 策略写命令 */
static long ksu_ctl_call(uint16_t cmd, const char *payload, size_t plen,
                         char *resp_out, size_t resp_cap, size_t *resp_len) {
    if (cmd != PC_CTL_RESETPROP && cmd != PC_CTL_VMOUNT) return -EPERM;
    char path[PC_ENGINE_STR + 32];
    pc_sb_t sb;
    pc_sb_init(&sb, path, sizeof(path));
    pc_sb_str(&sb, g_pc.run_dir);
    pc_sb_str(&sb, "/" PC_POLY_SOCK_CTL);
    if (sb.overflow) return -ENAMETOOLONG;

    long raw_s = pc_sys3(__NR_socket, AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (raw_s < 0) return raw_s;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    pc_strlcpy(sa.sun_path, path, sizeof(sa.sun_path));
    long r = pc_sys3(__NR_connect, raw_s, &sa, sizeof(sa));
    if (r < 0) {
        pc_sys1(__NR_close, raw_s);
        return r;
    }
    long s = pc_cloak_fd(raw_s);
    if (s < 0) {
        pc_sys1(__NR_close, raw_s);
        return s;
    }
    (void)pc_sys3(__NR_fcntl, s, F_SETFD, FD_CLOEXEC);

    pc_ctl_hdr_t h;
    memset(&h, 0, sizeof(h));
    h.magic = PC_CTL_MAGIC;
    h.version = PC_PROTO_VERSION;
    h.cmd = cmd;
    h.len = (uint32_t)plen;
    struct iovec siov[2] = { { &h, sizeof(h) }, { (void *)payload, plen } };
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = siov;
    msg.msg_iovlen = plen ? 2 : 1;
    r = pc_sys3(__NR_sendmsg, s, &msg, MSG_NOSIGNAL);
    if (r < 0) {
        pc_uncloak_close(s);
        return r;
    }

    char discard_buf[64];
    char *rbuf = (resp_out && resp_cap > 0u) ? resp_out : discard_buf;
    size_t rcap = (resp_out && resp_cap > 0u) ? (resp_cap - 1u) : sizeof(discard_buf);
    struct iovec riov[2] = { { &h, sizeof(h) }, { rbuf, rcap } };
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = riov;
    msg.msg_iovlen = 2;
    r = pc_sys3(__NR_recvmsg, s, &msg, MSG_CMSG_CLOEXEC);
    pc_uncloak_close(s);
    if (r < (long)sizeof(h) || h.magic != PC_CTL_MAGIC) return -EIO;
    if (resp_out && resp_cap > 0u && ((msg.msg_flags & MSG_TRUNC) != 0 || h.len > rcap)) {
        resp_out[0] = '\0';
        if (resp_len) *resp_len = h.len;
        return -ENOSPC;
    }
    size_t got = (size_t)r - sizeof(h);
    if (resp_out && resp_cap > 0u) resp_out[got] = '\0';
    if (resp_len) *resp_len = got;
    return h.status;
}

static size_t ksu_bounded_len(const char *s, size_t max_len) {
    for (size_t i = 0u; i < max_len; i++) {
        if (s[i] == '\0') return i;
    }
    return max_len;
}

long pc_ksu_reboot(const uint64_t a[6]) {
    uint32_t m1 = (uint32_t)a[0];
    uint32_t m2 = (uint32_t)a[1];
    uint32_t cmd = (uint32_t)a[2];
    void *arg = (void *)a[3];
    if (m1 != PC_KSU_SUPER_MAGIC1 || m2 != PC_KSU_SUPER_MAGIC2) return -EPERM;

    ksu_lock();
    ksu_policy_reload_locked();
    uint32_t flags = 0u;
    int found = pc_ksu_policy_lookup_ct(&g_ksu_pol, g_pc.euid, &flags, 0);
    ksu_unlock();

    if (!(found && (flags & PC_KSU_FLAG_ALLOW_SU))) return -EINVAL;
    if (cmd != PC_KSU_REBOOT_GET_FD) return -EINVAL;
    long fd = ksu_alloc_driver_fd(g_pc.euid);
    if (fd < 0) return fd;
    if (arg) {
        *(int *)arg = (int)fd;
        return 0;
    }
    return fd;
}

long pc_ksu_ioctl(long fd, unsigned long cmd, void *arg) {
    int ifd = (int32_t)fd;
    uint32_t icmd = (uint32_t)cmd;

    ksu_lock();
    int slot = ksu_find_slot_locked(ifd);
    if (slot < 0) {
        ksu_unlock();
        return pc_sys3(__NR_ioctl, ifd, icmd, arg);
    }
    uint32_t owner_uid = g_ksu_fds[slot].owner_uid;
    ksu_policy_reload_locked();
    uint32_t owner_flags = 0u;
    pc_ksu_profile_t owner_prof;
    int owner_found = pc_ksu_policy_lookup_ct(&g_ksu_pol, owner_uid, &owner_flags, &owner_prof);
    if (!(owner_found && (owner_flags & PC_KSU_FLAG_ALLOW_SU))) {
        ksu_unlock();
        return -EINVAL;
    }

    switch (icmd) {
    case PC_KSU_IOCTL_GET_INFO: {
        pc_ksu_info_t *info = (pc_ksu_info_t *)arg;
        if (!info) { ksu_unlock(); return -EFAULT; }
        info->api_version = PC_KSU_API_VERSION;
        info->flags = (g_ksu_pol.legacy_prctl ? PC_KSU_INFO_FLAG_LEGACY_PRCTL : 0u) |
                      (g_ksu_present ? PC_KSU_INFO_FLAG_POLICY_LOADED : 0u);
        info->manager_uid = 0u;
        info->profile_count = g_ksu_pol.count;
        ksu_unlock();
        return 0;
    }
    case PC_KSU_IOCTL_GRANT_ROOT: {
        uint32_t tuid = owner_prof.target_uid;
        uint32_t tgid = owner_prof.target_gid;
        ksu_unlock();
        pc_cred_grant_ksu(tuid, tgid);
        return 0;
    }
    case PC_KSU_IOCTL_GET_APP_PROFILE: {
        pc_ksu_profile_t *req = (pc_ksu_profile_t *)arg;
        if (!req) { ksu_unlock(); return -EFAULT; }
        uint32_t q_uid = (req->uid == PC_KSU_UID_SELF) ? owner_uid : req->uid;
        pc_ksu_profile_t found_p;
        int ok = pc_ksu_policy_lookup_ct(&g_ksu_pol, q_uid, 0, &found_p);
        ksu_unlock();
        if (!ok) return -ENOENT;
        *req = found_p;
        return 0;
    }
    case PC_KSU_IOCTL_SET_APP_PROFILE:
        /* 安全边界（PHASE3_PRD M3-1b）：策略写入仅限宿主机控制台经 ctl.sock（PC_CTL_KSU_SYNC），
         * 禁止 Guest 侧通过 ioctl 越权给任意 UID 授权或撤销策略。 */
        ksu_unlock();
        return -EPERM;
    case PC_KSU_IOCTL_UID_GRANTED:
    case PC_KSU_IOCTL_UID_SHOULD_UMNT: {
        pc_ksu_uid_query_t *q = (pc_ksu_uid_query_t *)arg;
        if (!q) { ksu_unlock(); return -EFAULT; }
        uint32_t q_uid = (q->uid == PC_KSU_UID_SELF) ? owner_uid : q->uid;
        uint32_t q_flags = 0u;
        int ok = pc_ksu_policy_lookup_ct(&g_ksu_pol, q_uid, &q_flags, 0);
        ksu_unlock();
        uint32_t want = (icmd == PC_KSU_IOCTL_UID_GRANTED)
            ? PC_KSU_FLAG_ALLOW_SU : PC_KSU_FLAG_UMOUNT_MODULES;
        q->result = (ok && (q_flags & want) != 0u) ? 1u : 0u;
        return 0;
    }
    case PC_KSU_IOCTL_RESETPROP: {
        pc_ksu_prop_req_t *req = (pc_ksu_prop_req_t *)arg;
        ksu_unlock();
        if (!req) return -EFAULT;
        size_t nlen = ksu_bounded_len(req->name, sizeof(req->name));
        if (nlen == 0u || nlen >= sizeof(req->name)) { req->result = -EINVAL; return -EINVAL; }
        char *payload = pc_scratch_alloc(512u);
        if (!payload) { req->result = -ENOMEM; return -ENOMEM; }
        pc_sb_t sb;
        pc_sb_init(&sb, payload, 512u);
        if (req->op == PC_KSU_PROP_OP_GET) {
            pc_sb_str(&sb, "get ");
            pc_sb_mem(&sb, req->name, nlen);
        } else if (req->op == PC_KSU_PROP_OP_SET) {
            size_t vlen = ksu_bounded_len(req->value, sizeof(req->value));
            if (vlen >= sizeof(req->value)) {
                pc_scratch_free(payload, 512u);
                req->result = -EINVAL;
                return -EINVAL;
            }
            pc_sb_str(&sb, "set ");
            pc_sb_mem(&sb, req->name, nlen);
            pc_sb_str(&sb, "=");
            pc_sb_mem(&sb, req->value, vlen);
        } else {
            pc_scratch_free(payload, 512u);
            req->result = -EINVAL;
            return -EINVAL;
        }
        if (sb.overflow) {
            pc_scratch_free(payload, 512u);
            req->result = -ENAMETOOLONG;
            return -ENAMETOOLONG;
        }
        char resp[128];
        size_t rlen = 0u;
        long rc = ksu_ctl_call(PC_CTL_RESETPROP, payload, sb.len, resp, sizeof(resp), &rlen);
        pc_scratch_free(payload, 512u);
        req->result = (int32_t)rc;
        if (rc == 0 && req->op == PC_KSU_PROP_OP_GET) {
            pc_strlcpy(req->value, resp, sizeof(req->value));
        }
        return rc;
    }
    case PC_KSU_IOCTL_VMOUNT: {
        pc_ksu_vmount_req_t *req = (pc_ksu_vmount_req_t *)arg;
        ksu_unlock();
        if (!req) return -EFAULT;
        char *payload = pc_scratch_alloc(1280u);
        if (!payload) { req->result = -ENOMEM; return -ENOMEM; }
        pc_sb_t sb;
        pc_sb_init(&sb, payload, 1280u);
        if (req->op == PC_KSU_VMOUNT_OP_LIST) {
            pc_sb_str(&sb, "list");
        } else if (req->op == PC_KSU_VMOUNT_OP_BIND) {
            size_t slen = ksu_bounded_len(req->src, sizeof(req->src));
            size_t dlen = ksu_bounded_len(req->dst, sizeof(req->dst));
            if (slen == 0u || slen >= sizeof(req->src) || dlen == 0u || dlen >= sizeof(req->dst)) {
                pc_scratch_free(payload, 1280u);
                req->result = -EINVAL;
                return -EINVAL;
            }
            pc_sb_str(&sb, "bind ");
            pc_sb_mem(&sb, req->dst, dlen);
            pc_sb_str(&sb, "=");
            pc_sb_mem(&sb, req->src, slen);
        } else if (req->op == PC_KSU_VMOUNT_OP_UNBIND) {
            size_t dlen = ksu_bounded_len(req->dst, sizeof(req->dst));
            if (dlen == 0u || dlen >= sizeof(req->dst)) {
                pc_scratch_free(payload, 1280u);
                req->result = -EINVAL;
                return -EINVAL;
            }
            pc_sb_str(&sb, "unbind ");
            pc_sb_mem(&sb, req->dst, dlen);
        } else {
            pc_scratch_free(payload, 1280u);
            req->result = -EINVAL;
            return -EINVAL;
        }
        if (sb.overflow) {
            pc_scratch_free(payload, 1280u);
            req->result = -ENAMETOOLONG;
            return -ENAMETOOLONG;
        }
        size_t rlen = 0u;
        long rc = ksu_ctl_call(PC_CTL_VMOUNT, payload, sb.len,
                               req->op == PC_KSU_VMOUNT_OP_LIST ? req->src : 0,
                               req->op == PC_KSU_VMOUNT_OP_LIST ? sizeof(req->src) : 0u,
                               &rlen);
        pc_scratch_free(payload, 1280u);
        req->result = (int32_t)rc;
        if (rc == 0 && (req->op == PC_KSU_VMOUNT_OP_BIND || req->op == PC_KSU_VMOUNT_OP_UNBIND)) {
            pc_overlay_reload();
        }
        return rc;
    }
    default:
        ksu_unlock();
        return -EINVAL;
    }
}

long pc_ksu_prctl(const uint64_t a[6]) {
    if ((uint32_t)a[0] != PC_KSU_PRCTL_OPT) {
        return pc_sys5(__NR_prctl, a[0], a[1], a[2], a[3], a[4]);
    }
    uint32_t cmd = (uint32_t)a[1];
    void *p2 = (void *)a[2];
    uint32_t *reply = (uint32_t *)a[4];
    uint32_t caller_uid = g_pc.euid;

    ksu_lock();
    ksu_policy_reload_locked();
    uint32_t flags = 0u;
    pc_ksu_profile_t prof;
    int found = pc_ksu_policy_lookup_ct(&g_ksu_pol, caller_uid, &flags, &prof);
    uint32_t ok = (uint32_t)(g_ksu_pol.legacy_prctl == 1u) &
                  (uint32_t)(found != 0) &
                  (uint32_t)((flags & PC_KSU_FLAG_ALLOW_SU) != 0u);
    if (!ok) {
        ksu_unlock();
        return -EINVAL;
    }

    switch (cmd) {
    case PC_KSU_PRCTL_GET_VERSION:
        ksu_unlock();
        if (!p2) return -EFAULT;
        *(uint32_t *)p2 = PC_KSU_API_VERSION;
        break;
    case PC_KSU_PRCTL_GRANT_ROOT: {
        uint32_t tuid = prof.target_uid;
        uint32_t tgid = prof.target_gid;
        ksu_unlock();
        pc_cred_grant_ksu(tuid, tgid);
        break;
    }
    case PC_KSU_PRCTL_UID_GRANTED:
    case PC_KSU_PRCTL_UID_SHOULD_UMNT: {
        pc_ksu_uid_query_t *q = (pc_ksu_uid_query_t *)p2;
        if (!q) { ksu_unlock(); return -EFAULT; }
        uint32_t q_uid = (q->uid == PC_KSU_UID_SELF) ? caller_uid : q->uid;
        uint32_t q_flags = 0u;
        int q_ok = pc_ksu_policy_lookup_ct(&g_ksu_pol, q_uid, &q_flags, 0);
        ksu_unlock();
        uint32_t want = (cmd == PC_KSU_PRCTL_UID_GRANTED)
            ? PC_KSU_FLAG_ALLOW_SU : PC_KSU_FLAG_UMOUNT_MODULES;
        q->result = (q_ok && (q_flags & want) != 0u) ? 1u : 0u;
        break;
    }
    case PC_KSU_PRCTL_GET_APP_PROFILE: {
        pc_ksu_profile_t *req = (pc_ksu_profile_t *)p2;
        if (!req) { ksu_unlock(); return -EFAULT; }
        uint32_t q_uid = (req->uid == PC_KSU_UID_SELF) ? caller_uid : req->uid;
        pc_ksu_profile_t out_p;
        int q_ok = pc_ksu_policy_lookup_ct(&g_ksu_pol, q_uid, 0, &out_p);
        ksu_unlock();
        if (!q_ok) return -ENOENT;
        *req = out_p;
        break;
    }
    default:
        ksu_unlock();
        return -EINVAL;
    }
    if (reply) *reply = PC_KSU_PRCTL_OPT;
    return 0;
}
