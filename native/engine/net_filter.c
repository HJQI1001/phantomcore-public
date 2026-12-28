/* PhantomCore M5-0b: SO_PEERCRED 虚拟凭据翻译与 AF_NETLINK(NETLINK_ROUTE) 规范化拦截实现 */
#include <sys/socket.h>
#include "raw.h"
#include "pc/pc_net_filter.h"

#define PC_MSG_PEEK     0x2
#define PC_MSG_TRUNC    0x20
#define PC_MSG_DONTWAIT 0x40

#define PC_NL_BITMAP_WORDS 8
#define PC_NL_BITMAP_MAX   (PC_NL_BITMAP_WORDS * 64)
#define PC_NL_OVERFLOW_MAX 32

/* 原子跟踪 AF_NETLINK/NETLINK_ROUTE FD（无需陷入低位 close，配合 SO_DOMAIN/SO_PROTOCOL 复核防 FD 复用误判） */
static _Atomic uint64_t g_nl_fds[PC_NL_BITMAP_WORDS];
static _Atomic int32_t  g_nl_overflow[PC_NL_OVERFLOW_MAX];
static _Atomic int      g_nl_active = 0;

static void nl_mark_fd(int fd) {
    if (fd < 0) return;
    if (fd < PC_NL_BITMAP_MAX) {
        uint64_t bit = 1ull << (fd & 63);
        uint64_t prev = atomic_fetch_or_explicit(&g_nl_fds[fd >> 6], bit, memory_order_release);
        if ((prev & bit) == 0ull) {
            atomic_fetch_add_explicit(&g_nl_active, 1, memory_order_release);
        }
        return;
    }
    for (int i = 0; i < PC_NL_OVERFLOW_MAX; i++) {
        int32_t cur = atomic_load_explicit(&g_nl_overflow[i], memory_order_relaxed);
        if (cur == fd) return;
    }
    for (int i = 0; i < PC_NL_OVERFLOW_MAX; i++) {
        int32_t exp = 0;
        if (atomic_compare_exchange_strong_explicit(&g_nl_overflow[i], &exp, fd,
                                                    memory_order_acq_rel, memory_order_relaxed)) {
            atomic_fetch_add_explicit(&g_nl_active, 1, memory_order_release);
            return;
        }
    }
}

static int nl_is_marked(int fd) {
    if (fd < 0) return 0;
    if (fd < PC_NL_BITMAP_MAX) {
        uint64_t bit = 1ull << (fd & 63);
        return (atomic_load_explicit(&g_nl_fds[fd >> 6], memory_order_acquire) & bit) != 0ull;
    }
    for (int i = 0; i < PC_NL_OVERFLOW_MAX; i++) {
        if (atomic_load_explicit(&g_nl_overflow[i], memory_order_acquire) == fd) return 1;
    }
    return 0;
}

static void nl_clear_fd(int fd) {
    if (fd < 0) return;
    if (fd < PC_NL_BITMAP_MAX) {
        uint64_t bit = 1ull << (fd & 63);
        uint64_t prev = atomic_fetch_and_explicit(&g_nl_fds[fd >> 6], ~bit, memory_order_acq_rel);
        if ((prev & bit) != 0ull) {
            atomic_fetch_sub_explicit(&g_nl_active, 1, memory_order_release);
        }
        return;
    }
    for (int i = 0; i < PC_NL_OVERFLOW_MAX; i++) {
        int32_t exp = fd;
        if (atomic_compare_exchange_strong_explicit(&g_nl_overflow[i], &exp, 0,
                                                    memory_order_acq_rel, memory_order_relaxed)) {
            atomic_fetch_sub_explicit(&g_nl_active, 1, memory_order_release);
            return;
        }
    }
}

/* 实时复核 socket 仍为 AF_NETLINK + NETLINK_ROUTE，消除 close 后 FD 号复用误判 */
static int nl_verify_live(int fd) {
    int dom = -1, proto = -1;
    socklen_t dl = (socklen_t)sizeof(dom), pl = (socklen_t)sizeof(proto);
    if (pc_sys5(__NR_getsockopt, fd, PC_SOL_SOCKET, PC_SO_DOMAIN, &dom, &dl) != 0) return 0;
    if (dom != (int)PC_AF_NETLINK) return 0;
    if (pc_sys5(__NR_getsockopt, fd, PC_SOL_SOCKET, PC_SO_PROTOCOL, &proto, &pl) != 0) return 0;
    return proto == (int)PC_NL_ROUTE;
}

long pc_net_socket(const uint64_t a[6]) {
    long fd = pc_sys3(__NR_socket, a[0], a[1], a[2]);
    if (fd >= 0 && (int)a[0] == (int)PC_AF_NETLINK && (int)a[2] == (int)PC_NL_ROUTE) {
        nl_mark_fd((int)fd);
    }
    return fd;
}

long pc_net_getsockopt(const uint64_t a[6]) {
    long r = pc_sys5(__NR_getsockopt, a[0], a[1], a[2], a[3], a[4]);
    if (r != 0 || (int)a[1] != PC_SOL_SOCKET || (int)a[2] != PC_SO_PEERCRED) return r;
    struct ucred *uc = (struct ucred *)a[3];
    socklen_t *optlen = (socklen_t *)a[4];
    if (!uc || !optlen || *optlen < (socklen_t)sizeof(struct ucred)) return r;

    int found = 0;
    int32_t vpid = 0;
    uint32_t vuid = 0u, vgid = 0u;
    if (g_pc.vpid && uc->pid > 0) {
        int slot = pc_vpid_find_host(g_pc.vpid, (int32_t)uc->pid);
        if (slot >= 0) {
            pc_vpid_entry_t *e = &g_pc.vpid->e[slot];
            uint64_t st = pc_host_starttime((int32_t)uc->pid);
            if (e->state == PC_VP_LIVE && e->host_starttime == st) {
                found = 1;
                vpid = e->vpid;
                vuid = e->vuid;
                vgid = e->vgid;
            }
        }
    }
    int32_t out_pid = 0;
    uint32_t out_uid = 0u, out_gid = 0u;
    pc_net_translate_ucred(found, vpid, vuid, vgid, &out_pid, &out_uid, &out_gid);
    uc->pid = out_pid;
    uc->uid = out_uid;
    uc->gid = out_gid;
    return 0;
}

long pc_net_recvfrom(const uint64_t a[6]) {
    int fd = (int)a[0];
    if (atomic_load_explicit(&g_nl_active, memory_order_acquire) == 0 || !nl_is_marked(fd)) {
        return pc_sys6(__NR_recvfrom, a[0], a[1], a[2], a[3], a[4], a[5]);
    }
    if (!nl_verify_live(fd)) {
        nl_clear_fd(fd);
        return pc_sys6(__NR_recvfrom, a[0], a[1], a[2], a[3], a[4], a[5]);
    }
    long flags = (long)a[3];
    size_t cap = (size_t)a[2];
    uint8_t *buf = (uint8_t *)a[1];
    pc_netlink_policy_t pol = pc_net_default_policy();
    int32_t host_pid = (int32_t)pc_sys0(__NR_getpid);
    int32_t self_vpid = pc_self_vpid();

    for (int tries = 0; tries < 8; tries++) {
        long r = pc_sys6(__NR_recvfrom, a[0], a[1], a[2], a[3], a[4], a[5]);
        if (r <= 0 || !buf) return r;
        size_t got = ((flags & PC_MSG_TRUNC) && (size_t)r > cap) ? cap : (size_t)r;
        size_t out_len = 0u;
        uint32_t dropped = 0u;
        if (pc_netlink_filter_route_buf(buf, got, &pol, host_pid, self_vpid, &out_len, &dropped) != 0) {
            return -EPROTO;
        }
        if (out_len == 0u && dropped > 0u) {
            if (flags & (PC_MSG_PEEK | PC_MSG_DONTWAIT)) return -EAGAIN;
            continue;
        }
        return (long)out_len;
    }
    return -EAGAIN;
}

static int gather_iov(const struct iovec *iov, size_t iovcnt, uint8_t *dst, size_t total) {
    size_t pos = 0u;
    for (size_t i = 0u; i < iovcnt && pos < total; i++) {
        size_t chunk = iov[i].iov_len;
        if (chunk > total - pos) chunk = total - pos;
        if (chunk > 0u && iov[i].iov_base) {
            memcpy(dst + pos, iov[i].iov_base, chunk);
        }
        pos += chunk;
    }
    return 0;
}

static void scatter_iov(const uint8_t *src, size_t len, const struct iovec *iov, size_t iovcnt) {
    size_t pos = 0u;
    for (size_t i = 0u; i < iovcnt && pos < len; i++) {
        size_t chunk = iov[i].iov_len;
        if (chunk > len - pos) chunk = len - pos;
        if (chunk > 0u && iov[i].iov_base) {
            memcpy(iov[i].iov_base, src + pos, chunk);
        }
        pos += chunk;
    }
}

long pc_net_recvmsg(const uint64_t a[6]) {
    int fd = (int)a[0];
    if (atomic_load_explicit(&g_nl_active, memory_order_acquire) == 0 || !nl_is_marked(fd)) {
        return pc_sys3(__NR_recvmsg, a[0], a[1], a[2]);
    }
    if (!nl_verify_live(fd)) {
        nl_clear_fd(fd);
        return pc_sys3(__NR_recvmsg, a[0], a[1], a[2]);
    }
    struct msghdr *msg = (struct msghdr *)a[1];
    long flags = (long)a[2];
    pc_netlink_policy_t pol = pc_net_default_policy();
    int32_t host_pid = (int32_t)pc_sys0(__NR_getpid);
    int32_t self_vpid = pc_self_vpid();

    for (int tries = 0; tries < 8; tries++) {
        long r = pc_sys3(__NR_recvmsg, a[0], a[1], a[2]);
        if (r <= 0 || !msg || !msg->msg_iov || msg->msg_iovlen == 0u) return r;
        size_t cap = 0u;
        for (size_t i = 0u; i < (size_t)msg->msg_iovlen; i++) {
            if (msg->msg_iov[i].iov_len > (size_t)pol.max_msg_bytes - cap) {
                cap = (size_t)pol.max_msg_bytes;
                break;
            }
            cap += msg->msg_iov[i].iov_len;
        }
        size_t got = ((flags & PC_MSG_TRUNC) && (size_t)r > cap) ? cap : (size_t)r;
        if ((size_t)r > cap && !(flags & PC_MSG_TRUNC)) return -EPROTO;

        size_t out_len = 0u;
        uint32_t dropped = 0u;
        int rc = 0;
        if (msg->msg_iovlen == 1u && msg->msg_iov[0].iov_base) {
            rc = pc_netlink_filter_route_buf((uint8_t *)msg->msg_iov[0].iov_base, got,
                                             &pol, host_pid, self_vpid, &out_len, &dropped);
        } else {
            uint8_t *tmp = (uint8_t *)pc_scratch_alloc(got);
            if (!tmp) return -ENOMEM;
            gather_iov(msg->msg_iov, (size_t)msg->msg_iovlen, tmp, got);
            rc = pc_netlink_filter_route_buf(tmp, got, &pol, host_pid, self_vpid, &out_len, &dropped);
            if (rc == 0 && out_len > 0u) {
                scatter_iov(tmp, out_len, msg->msg_iov, (size_t)msg->msg_iovlen);
            }
            pc_scratch_free(tmp, got);
        }
        if (rc != 0) return -EPROTO;
        if (out_len == 0u && dropped > 0u) {
            if (flags & (PC_MSG_PEEK | PC_MSG_DONTWAIT)) return -EAGAIN;
            continue;
        }
        return (long)out_len;
    }
    return -EAGAIN;
}
