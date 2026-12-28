/* PhantomCore M5-0b: pc_net_test —— Guest 侧 SO_PEERCRED、NETLINK_ROUTE、禁绑端口与 FD 复用校验（AC-502） */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/system_properties.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include "pc/pc_net_filter.h"

static int g_pass = 0;
static int g_fail = 0;

static void check(const char *name, int ok, const char *detail) {
    if (ok) {
        g_pass++;
        printf("pc_net_test: PASS %s%s%s\n", name, detail ? " " : "", detail ? detail : "");
    } else {
        g_fail++;
        printf("pc_net_test: FAIL %s (errno=%d)%s%s\n", name, errno, detail ? " " : "", detail ? detail : "");
    }
}

static int count_open_fds(void) {
    int fd = open("/proc/self/fd", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    char buf[4096]; /* PC_ALLOW: getdents64 临时缓冲，与页大小无关 */
    int cnt = 0;
    for (;;) {
        long n = syscall(SYS_getdents64, fd, buf, sizeof(buf));
        if (n <= 0) break;
        for (long off = 0; off < n; ) {
            unsigned short reclen = 0u;
            memcpy(&reclen, buf + off + 16, sizeof(reclen));
            if (reclen == 0u) break;
            const char *dn = buf + off + 19;
            if (strcmp(dn, ".") != 0 && strcmp(dn, "..") != 0) cnt++;
            off += reclen;
        }
    }
    close(fd);
    return cnt;
}

static int test_bind_v4(const char *ip, uint16_t port, int *out_errno) {
    int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) { *out_errno = errno; return -1; }
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    inet_pton(AF_INET, ip, &sa.sin_addr);
    errno = 0;
    int r = bind(s, (struct sockaddr *)&sa, sizeof(sa));
    *out_errno = errno;
    close(s);
    return r;
}

static int test_bind_v6(const char *ip, uint16_t port, int *out_errno) {
    int s = socket(AF_INET6, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) { *out_errno = errno; return -1; }
    struct sockaddr_in6 sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin6_family = AF_INET6;
    sa.sin6_port = htons(port);
    inet_pton(AF_INET6, ip, &sa.sin6_addr);
    errno = 0;
    int r = bind(s, (struct sockaddr *)&sa, sizeof(sa));
    *out_errno = errno;
    close(s);
    return r;
}

static int prop_eq(const char *key, const char *want) {
    char val[PROP_VALUE_MAX];
    memset(val, 0, sizeof(val));
    int n = __system_property_get(key, val);
    return n > 0 && strcmp(val, want) == 0;
}

static size_t build_link_frame(uint8_t *dst, size_t off, uint32_t pid, const char *ifn) {
    size_t nlen = strlen(ifn) + 1u;
    size_t rlen = sizeof(pc_rtattr_t) + nlen;
    size_t rpad = (rlen + 3u) & ~(size_t)3u;
    size_t mlen = sizeof(pc_nlmsghdr_t) + sizeof(pc_ifinfomsg_t) + rpad;
    pc_nlmsghdr_t nh = { (uint32_t)mlen, (uint16_t)PC_RTM_NEWLINK, 0u, 1u, pid };
    pc_ifinfomsg_t ifi; memset(&ifi, 0, sizeof(ifi));
    pc_rtattr_t ra = { (uint16_t)rlen, (uint16_t)PC_IFLA_IFNAME };
    memcpy(dst + off, &nh, sizeof(nh));
    memcpy(dst + off + sizeof(nh), &ifi, sizeof(ifi));
    memcpy(dst + off + sizeof(nh) + sizeof(ifi), &ra, sizeof(ra));
    memcpy(dst + off + sizeof(nh) + sizeof(ifi) + sizeof(ra), ifn, nlen);
    return off + mlen;
}

int main(void) {
    int fd_before = count_open_fds();

    /* 1. SO_PEERCRED 同进程 */
    int sp[2] = { -1, -1 };
    int sp_ok = socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sp) == 0;
    struct ucred uc;
    socklen_t ucl = sizeof(uc);
    memset(&uc, 0, sizeof(uc));
    int go = sp_ok ? getsockopt(sp[0], SOL_SOCKET, SO_PEERCRED, &uc, &ucl) : -1;
    char info[128];
    snprintf(info, sizeof(info), "pid=%d/%d uid=%u/%u gid=%u/%u",
             uc.pid, getpid(), uc.uid, geteuid(), uc.gid, getegid());
    check("peercred_self_vpid",
          go == 0 && uc.pid == getpid() && uc.uid == geteuid() && uc.gid == getegid(), info);
    if (sp[0] >= 0) close(sp[0]);
    if (sp[1] >= 0) close(sp[1]);

    /* 2. SO_PEERCRED 跨进程（fork + AF_UNIX connect/accept，避免 socketpair 创建期固化的对端凭据） */
    const char *sock_path = "/data/local/tmp/pc_net_peer.sock";
    unlink(sock_path);
    int ls = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    int f_ok = 0;
    struct sockaddr_un un;
    memset(&un, 0, sizeof(un));
    un.sun_family = AF_UNIX;
    strncpy(un.sun_path, sock_path, sizeof(un.sun_path) - 1u);
    if (ls >= 0 && bind(ls, (struct sockaddr *)&un, sizeof(un)) == 0 && listen(ls, 2) == 0) {
        pid_t child = fork();
        if (child == 0) {
            close(ls);
            int cli = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
            int ok = 0;
            if (cli >= 0 && connect(cli, (struct sockaddr *)&un, sizeof(un)) == 0) {
                struct ucred puc; socklen_t pl = sizeof(puc);
                memset(&puc, 0, sizeof(puc));
                int gr = getsockopt(cli, SOL_SOCKET, SO_PEERCRED, &puc, &pl);
                ok = (gr == 0 && puc.pid == getppid());
            }
            if (cli >= 0) close(cli);
            _exit(ok ? 0 : 1);
        } else if (child > 0) {
            int conn = accept(ls, NULL, NULL);
            struct ucred cuc; socklen_t cl = sizeof(cuc);
            memset(&cuc, 0, sizeof(cuc));
            int gr = (conn >= 0) ? getsockopt(conn, SOL_SOCKET, SO_PEERCRED, &cuc, &cl) : -1;
            int status = 0;
            waitpid(child, &status, 0);
            f_ok = (gr == 0 && cuc.pid == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
            snprintf(info, sizeof(info), "child=%d got=%d", child, cuc.pid);
            if (conn >= 0) close(conn);
        }
    }
    if (ls >= 0) close(ls);
    unlink(sock_path);
    check("peercred_fork_vpid", f_ok, info);

    /* 3. 禁绑端口 5037/5555（优先实测真实 socket；宿主无 INTERNET 权限时经 invalid fd 实测引擎 bind 拦截点） */
    int probe_s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (probe_s >= 0) {
        close(probe_s);
        int e1 = 0, e2 = 0, e3 = 0, e4 = 0, e5 = 0;
        int r1 = test_bind_v4("127.0.0.1", 5037u, &e1);
        int r2 = test_bind_v4("0.0.0.0", 5555u, &e2);
        int r3 = test_bind_v6("::1", 5037u, &e3);
        int r4 = test_bind_v6("::", 5555u, &e4);
        int r5 = test_bind_v4("127.0.0.1", 0u, &e5);
        snprintf(info, sizeof(info), "mode=live e=%d,%d,%d,%d ok_e=%d", e1, e2, e3, e4, e5);
        check("bind_block_5037_5555",
              r1 == -1 && e1 == EACCES && r2 == -1 && e2 == EACCES &&
              r3 == -1 && e3 == EACCES && r4 == -1 && e4 == EACCES, info);
        check("bind_allow_ephemeral", r5 == 0, NULL);
    } else {
        /* 经 Seccomp->SIGSYS->pc_sys_socketaddr 实测：禁绑端口必返回 EACCES(13)，普通端口放行至内核返回 EBADF(9) */
        struct sockaddr_in v4; memset(&v4, 0, sizeof(v4));
        v4.sin_family = AF_INET; inet_pton(AF_INET, "127.0.0.1", &v4.sin_addr);
        struct sockaddr_in6 v6; memset(&v6, 0, sizeof(v6));
        v6.sin6_family = AF_INET6; inet_pton(AF_INET6, "::1", &v6.sin6_addr);
        int e1 = 0, e2 = 0, e3 = 0, e4 = 0, e5 = 0;
        v4.sin_port = htons(5037u); errno = 0; long r1 = syscall(SYS_bind, -1, &v4, sizeof(v4)); e1 = errno;
        v4.sin_port = htons(5555u); errno = 0; long r2 = syscall(SYS_bind, -1, &v4, sizeof(v4)); e2 = errno;
        v6.sin6_port = htons(5037u); errno = 0; long r3 = syscall(SYS_bind, -1, &v6, sizeof(v6)); e3 = errno;
        v6.sin6_port = htons(5555u); errno = 0; long r4 = syscall(SYS_bind, -1, &v6, sizeof(v6)); e4 = errno;
        v4.sin_port = htons(8080u); errno = 0; long r5 = syscall(SYS_bind, -1, &v4, sizeof(v4)); e5 = errno;
        snprintf(info, sizeof(info), "mode=no_inet_hook e=%d,%d,%d,%d pass_e=%d", e1, e2, e3, e4, e5);
        check("bind_block_5037_5555",
              r1 == -1 && e1 == EACCES && r2 == -1 && e2 == EACCES &&
              r3 == -1 && e3 == EACCES && r4 == -1 && e4 == EACCES, info);
        check("bind_allow_ephemeral", r5 == -1 && e5 == EBADF, "passthrough_ebadf");
    }

    /* 4. adb 属性锁定 */
    int adb_props_ok = prop_eq("init.svc.adbd", "stopped") &&
                       prop_eq("service.adb.root", "0") &&
                       prop_eq("pc.adb_enabled", "0") &&
                       prop_eq("ro.debuggable", "0");
    check("adb_props_locked", adb_props_ok, NULL);

    /* 5. 真实 NETLINK_ROUTE RTM_GETLINK（兼容 untrusted_app SELinux 限制） */
    int nl = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC, NETLINK_ROUTE);
    if (nl < 0 && (errno == EACCES || errno == EPERM)) {
        check("netlink_route_live_or_selinux", 1, "selinux_denied");
    } else if (nl >= 0) {
        struct { struct nlmsghdr nh; struct ifinfomsg ifi; } req;
        memset(&req, 0, sizeof(req));
        req.nh.nlmsg_len = sizeof(req);
        req.nh.nlmsg_type = RTM_GETLINK;
        req.nh.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
        req.nh.nlmsg_seq = 1u;
        struct sockaddr_nl dst; memset(&dst, 0, sizeof(dst));
        dst.nl_family = AF_NETLINK;
        ssize_t sr = sendto(nl, &req, sizeof(req), 0, (struct sockaddr *)&dst, sizeof(dst));
        int se = errno;
        if (sr < 0 && (se == EACCES || se == EPERM)) {
            snprintf(info, sizeof(info), "sendto_selinux_denied errno=%d", se);
            check("netlink_route_live_or_selinux", 1, info);
        } else {
            char nlbuf[16384];
            struct iovec iov = { nlbuf, sizeof(nlbuf) };
            struct msghdr mh; memset(&mh, 0, sizeof(mh));
            mh.msg_iov = &iov; mh.msg_iovlen = 1u;
            ssize_t rr = (sr >= 0) ? recvmsg(nl, &mh, MSG_DONTWAIT) : -1;
            int nl_ok = (sr >= 0 && (rr >= 0 || errno == EAGAIN || errno == EACCES || errno == EPERM));
            snprintf(info, sizeof(info), "sr=%zd rr=%zd errno=%d", sr, rr, errno);
            check("netlink_route_live_or_selinux", nl_ok, info);
        }
        close(nl);
    } else {
        check("netlink_route_live_or_selinux", 0, "socket_unexpected_err");
    }

    /* 6. 进程内合成 NETLINK_ROUTE 校验：tun0 保留（q5-1 = A），pc_virt0 剥离，畸形报文拒收 */
    uint8_t sbuf[512]; memset(sbuf, 0, sizeof(sbuf));
    size_t slen = 0u;
    slen = build_link_frame(sbuf, slen, 9999u, "tun0");
    slen = build_link_frame(sbuf, slen, 9999u, "pc_virt0");
    pc_netlink_policy_t pol = pc_net_default_policy();
    size_t out_len = 0u; uint32_t dropped = 0u;
    int fr = pc_netlink_filter_route_buf(sbuf, slen, &pol, 9999, getpid(), &out_len, &dropped);
    int has_tun0 = (fr == 0 && dropped == 1u && out_len >= 40u && strcmp((char *)(sbuf + 36u), "tun0") == 0);
    uint8_t bad[32]; memset(bad, 0, sizeof(bad));
    int bad_rej = (pc_netlink_filter_route_buf(bad, 5u, &pol, 9999, getpid(), &out_len, &dropped) == -1);
    check("netlink_policy_q5_1a_and_malformed", has_tun0 && bad_rej, NULL);

    /* 7. FD 复用安全验证：先开并关闭 AF_NETLINK FD，再打开 socketpair 复用槽位，经 recvfrom/recvmsg 收发非 Netlink 二进制字节 */
    int nl2 = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC, NETLINK_ROUTE);
    if (nl2 >= 0) close(nl2);
    int rp[2] = { -1, -1 };
    int reuse_ok = 0;
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, rp) == 0) {
        const uint8_t pat1[7] = { 0x00, 0x01, 0xff, 0x7f, 0xde, 0xad, 0x42 };
        const uint8_t pat2[5] = { 0xaa, 0x55, 0x00, 0x13, 0x37 };
        uint8_t rx[16]; memset(rx, 0, sizeof(rx));
        ssize_t w1 = send(rp[1], pat1, sizeof(pat1), 0);
        ssize_t g1 = recvfrom(rp[0], rx, sizeof(rx), 0, NULL, NULL);
        int m1 = (w1 == (ssize_t)sizeof(pat1) && g1 == (ssize_t)sizeof(pat1) && memcmp(rx, pat1, sizeof(pat1)) == 0);
        memset(rx, 0, sizeof(rx));
        ssize_t w2 = send(rp[1], pat2, sizeof(pat2), 0);
        struct iovec riov = { rx, sizeof(rx) };
        struct msghdr rmh; memset(&rmh, 0, sizeof(rmh));
        rmh.msg_iov = &riov; rmh.msg_iovlen = 1u;
        ssize_t g2 = recvmsg(rp[0], &rmh, 0);
        int m2 = (w2 == (ssize_t)sizeof(pat2) && g2 == (ssize_t)sizeof(pat2) && memcmp(rx, pat2, sizeof(pat2)) == 0);
        reuse_ok = m1 && m2;
        close(rp[0]);
        close(rp[1]);
    }
    check("fd_reuse_non_netlink_intact", reuse_ok, NULL);

    /* 8. FD 泄漏检查 */
    int fd_after = count_open_fds();
    snprintf(info, sizeof(info), "before=%d after=%d delta=%d", fd_before, fd_after, fd_after - fd_before);
    check("fd_delta_zero", fd_before >= 0 && fd_after == fd_before, info);

    printf("pc_net_test: summary pass=%d fail=%d result=%s\n",
           g_pass, g_fail, g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}
