/* PhantomCore M5-0b: SO_PEERCRED 虚拟凭据翻译、NETLINK_ROUTE 规范化与禁绑端口纯 C17 头文件（freestanding 无 libc 依赖） */
#ifndef PC_NET_FILTER_H
#define PC_NET_FILTER_H

#include <stddef.h>
#include <stdint.h>

/* q5-1 = A（严守 X-405）：仅剥离内部虚拟化接口残留，绝不隐藏宿主真实 VPN（tun0/ppp0） */
#define PC_NETLINK_FLAG_STRIP_INTERNAL 1u
#define PC_NETLINK_FLAG_STRICT_LEN     2u
#define PC_NETLINK_DEFAULT_MAX_BYTES   65536u

#define PC_NET_PORT_ADB_SERVER 5037u
#define PC_NET_PORT_ADB_TCP    5555u

#define PC_RTM_NEWLINK 16u
#define PC_RTM_DELLINK 17u
#define PC_IFLA_IFNAME 3u

#define PC_AF_INET     2u
#define PC_AF_INET6    10u
#define PC_AF_NETLINK  16u
#define PC_NL_ROUTE    0u

#define PC_SOL_SOCKET  1
#define PC_SO_PEERCRED 17
#define PC_SO_PROTOCOL 38
#define PC_SO_DOMAIN   39

/* 自然对齐 Netlink 策略结构体（16 字节，禁用 packed） */
typedef struct pc_netlink_policy {
    uint32_t version;        /* 策略版本 = 1 */
    uint32_t flags;          /* PC_NETLINK_FLAG_* */
    uint16_t blocked_port_a; /* Guest 禁绑端口 1（默认 5037） */
    uint16_t blocked_port_b; /* Guest 禁绑端口 2（默认 5555） */
    uint32_t max_msg_bytes;  /* 单次 Netlink 规范化上限（默认 65536） */
} pc_netlink_policy_t;

/* 自然对齐 Netlink 报文头（16 字节，与 Linux struct nlmsghdr 等长） */
typedef struct pc_nlmsghdr {
    uint32_t nlmsg_len;
    uint16_t nlmsg_type;
    uint16_t nlmsg_flags;
    uint32_t nlmsg_seq;
    uint32_t nlmsg_pid;
} pc_nlmsghdr_t;

/* 自然对齐网卡信息头（16 字节，与 Linux struct ifinfomsg 等长） */
typedef struct pc_ifinfomsg {
    uint8_t  ifi_family;
    uint8_t  ifi_pad;
    uint16_t ifi_type;
    int32_t  ifi_index;
    uint32_t ifi_flags;
    uint32_t ifi_change;
} pc_ifinfomsg_t;

/* 自然对齐路由属性头（4 字节，与 Linux struct rtattr 等长） */
typedef struct pc_rtattr {
    uint16_t rta_len;
    uint16_t rta_type;
} pc_rtattr_t;

_Static_assert(sizeof(pc_netlink_policy_t) == 16, "pc_netlink_policy_t abi");
_Static_assert(sizeof(pc_nlmsghdr_t) == 16, "pc_nlmsghdr_t abi");
_Static_assert(sizeof(pc_ifinfomsg_t) == 16, "pc_ifinfomsg_t abi");
_Static_assert(sizeof(pc_rtattr_t) == 4, "pc_rtattr_t abi");

/* ---- 内部极简无依赖辅助函数 ---- */
static inline void pc_nf_copy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (d == s || n == 0u) return;
    if (d < s) {
        for (size_t i = 0u; i < n; i++) d[i] = s[i];
    } else {
        for (size_t i = n; i > 0u; i--) d[i - 1u] = s[i - 1u];
    }
}

static inline char pc_nf_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static inline int pc_nf_starts_ci(const char *s, size_t slen, const char *pfx) {
    size_t i = 0u;
    while (pfx[i] != '\0') {
        if (i >= slen || pc_nf_lower(s[i]) != pc_nf_lower(pfx[i])) return 0;
        i++;
    }
    return 1;
}

static inline pc_netlink_policy_t pc_net_default_policy(void) {
    pc_netlink_policy_t p;
    p.version = 1u;
    p.flags = PC_NETLINK_FLAG_STRIP_INTERNAL | PC_NETLINK_FLAG_STRICT_LEN;
    p.blocked_port_a = (uint16_t)PC_NET_PORT_ADB_SERVER;
    p.blocked_port_b = (uint16_t)PC_NET_PORT_ADB_TCP;
    p.max_msg_bytes = PC_NETLINK_DEFAULT_MAX_BYTES;
    return p;
}

/* 判定 bind() 目标地址是否命中禁止监听端口（5037/5555，同时覆盖 IPv4 与 IPv6） */
static inline int pc_net_is_blocked_bind_addr(const void *sa, size_t addrlen,
                                              const pc_netlink_policy_t *pol) {
    if (!sa || !pol || addrlen < 4u) return 0;
    const uint8_t *b = (const uint8_t *)sa;
    uint16_t fam = 0u;
    pc_nf_copy(&fam, b, sizeof(fam));
    if (fam == PC_AF_INET) {
        if (addrlen < 8u) return 0;
    } else if (fam == PC_AF_INET6) {
        if (addrlen < 24u) return 0;
    } else {
        return 0;
    }
    uint16_t port = (uint16_t)(((uint16_t)b[2] << 8) | (uint16_t)b[3]);
    if (pol->blocked_port_a != 0u && port == pol->blocked_port_a) return 1;
    if (pol->blocked_port_b != 0u && port == pol->blocked_port_b) return 1;
    return 0;
}

/* 严格按 q5-1 = A：仅匹配内部虚拟化残留网卡名，保留 tun0/ppp0/wlan0/lo/rmnet_data 等真实网卡 */
static inline int pc_net_ifname_is_internal(const char *name, size_t len) {
    if (!name || len == 0u) return 0;
    return pc_nf_starts_ci(name, len, "pc_virt") ||
           pc_nf_starts_ci(name, len, "phantom") ||
           pc_nf_starts_ci(name, len, "gvisor") ||
           pc_nf_starts_ci(name, len, "ranchu") ||
           pc_nf_starts_ci(name, len, "goldfish") ||
           pc_nf_starts_ci(name, len, "radio0_emu");
}

/* 翻译 SO_PEERCRED 结果：表内映射为虚拟凭据，表外不泄露宿主 PID */
static inline void pc_net_translate_ucred(int found, int32_t vpid, uint32_t vuid, uint32_t vgid,
                                          int32_t *out_pid, uint32_t *out_uid, uint32_t *out_gid) {
    if (found) {
        if (out_pid) *out_pid = vpid;
        if (out_uid) *out_uid = vuid;
        if (out_gid) *out_gid = vgid;
    } else {
        if (out_pid) *out_pid = 0;
        if (out_uid) *out_uid = 65534u;
        if (out_gid) *out_gid = 65534u;
    }
}

/* 就地校验并规范化 NETLINK_ROUTE 报文流：严格防越界/截断/回绕，返回 0 成功、-1 畸形拒收 */
static inline int pc_netlink_filter_route_buf(uint8_t *buf, size_t len,
                                              const pc_netlink_policy_t *pol,
                                              int32_t host_pid, int32_t vpid,
                                              size_t *out_len, uint32_t *out_dropped) {
    if (!pol || !out_len || !out_dropped) return -1;
    *out_len = 0u;
    *out_dropped = 0u;
    if (len == 0u) return 0;
    if (!buf || len > (size_t)pol->max_msg_bytes) return -1;

    size_t off = 0u;
    size_t woff = 0u;
    uint32_t dropped = 0u;

    while (off < len) {
        size_t rem = len - off;
        if (rem < sizeof(pc_nlmsghdr_t)) return -1;

        pc_nlmsghdr_t nh;
        pc_nf_copy(&nh, buf + off, sizeof(nh));
        if (nh.nlmsg_len < sizeof(pc_nlmsghdr_t) || (size_t)nh.nlmsg_len > rem) return -1;
        if (nh.nlmsg_len > UINT32_MAX - 3u) return -1;

        size_t aligned = ((size_t)nh.nlmsg_len + 3u) & ~(size_t)3u;
        size_t step = (aligned <= rem) ? aligned : (size_t)nh.nlmsg_len;
        int drop = 0;

        if (nh.nlmsg_type == PC_RTM_NEWLINK || nh.nlmsg_type == PC_RTM_DELLINK) {
            if ((size_t)nh.nlmsg_len < sizeof(pc_nlmsghdr_t) + sizeof(pc_ifinfomsg_t)) {
                return -1;
            }
            size_t a_off = sizeof(pc_nlmsghdr_t) + sizeof(pc_ifinfomsg_t);
            while (a_off < (size_t)nh.nlmsg_len) {
                size_t a_rem = (size_t)nh.nlmsg_len - a_off;
                if (a_rem < sizeof(pc_rtattr_t)) return -1;
                pc_rtattr_t ra;
                pc_nf_copy(&ra, buf + off + a_off, sizeof(ra));
                if (ra.rta_len < sizeof(pc_rtattr_t) || (size_t)ra.rta_len > a_rem) return -1;
                if (ra.rta_type == PC_IFLA_IFNAME && (pol->flags & PC_NETLINK_FLAG_STRIP_INTERNAL)) {
                    const char *ifn = (const char *)(buf + off + a_off + sizeof(pc_rtattr_t));
                    size_t ifn_len = (size_t)ra.rta_len - sizeof(pc_rtattr_t);
                    while (ifn_len > 0u && ifn[ifn_len - 1u] == '\0') ifn_len--;
                    if (pc_net_ifname_is_internal(ifn, ifn_len)) drop = 1;
                }
                size_t a_aligned = ((size_t)ra.rta_len + 3u) & ~(size_t)3u;
                size_t a_step = (a_aligned <= a_rem) ? a_aligned : (size_t)ra.rta_len;
                a_off += a_step;
            }
        }

        if (drop) {
            dropped++;
        } else {
            if (host_pid > 0 && vpid > 0 && nh.nlmsg_pid == (uint32_t)host_pid) {
                nh.nlmsg_pid = (uint32_t)vpid;
                pc_nf_copy(buf + off, &nh, sizeof(nh));
            }
            if (woff != off) {
                pc_nf_copy(buf + woff, buf + off, step);
            }
            for (size_t p = (size_t)nh.nlmsg_len; p < step; p++) {
                buf[woff + p] = 0u;
            }
            woff += step;
        }
        off += step;
    }

    *out_len = woff;
    *out_dropped = dropped;
    return 0;
}

#endif
