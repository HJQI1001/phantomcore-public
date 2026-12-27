/* PhantomCore: 控制帧收发与 SCM_RIGHTS 传递（SOCK_SEQPACKET） */
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "pc/pc_ctl.h"
#include "pc/pc_base.h"

#define PC_CTL_MAX_FDS 8

/* 发送一帧：头 + payload，可附带 fd。返回 0 或 -errno */
int pc_ctl_send(int fd, uint16_t cmd, int32_t status, const void *payload, uint32_t len,
                const int *fds, uint32_t nfds) {
    pc_ctl_hdr_t h;
    memset(&h, 0, sizeof h);
    h.magic = PC_CTL_MAGIC;
    h.version = PC_PROTO_VERSION;
    h.cmd = cmd;
    h.len = len;
    h.status = status;
    struct iovec iov[2] = { { &h, sizeof h }, { (void *)payload, len } };
    struct msghdr m;
    char cbuf[CMSG_SPACE(PC_CTL_MAX_FDS * sizeof(int))];
    memset(&m, 0, sizeof m);
    m.msg_iov = iov;
    m.msg_iovlen = len ? 2 : 1;
    if (nfds) {
        if (nfds > PC_CTL_MAX_FDS) return -22;
        m.msg_control = cbuf;
        m.msg_controllen = CMSG_SPACE(nfds * sizeof(int));
        struct cmsghdr *c = CMSG_FIRSTHDR(&m);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(nfds * sizeof(int));
        memcpy(CMSG_DATA(c), fds, nfds * sizeof(int));
    }
    ssize_t r = sendmsg(fd, &m, MSG_NOSIGNAL);
    return r < 0 ? -1 : 0;
}

/* 接收一帧。payload 写入 buf（容量 cap）。返回 payload 长度，对端关闭返回 -1 */
int pc_ctl_recv(int fd, pc_ctl_hdr_t *h, void *buf, uint32_t cap, int *fds, uint32_t *nfds) {
    struct iovec iov[2] = { { h, sizeof *h }, { buf, cap } };
    struct msghdr m;
    char cbuf[CMSG_SPACE(PC_CTL_MAX_FDS * sizeof(int))];
    memset(&m, 0, sizeof m);
    m.msg_iov = iov;
    m.msg_iovlen = cap ? 2 : 1;
    m.msg_control = cbuf;
    m.msg_controllen = sizeof cbuf;
    ssize_t r = recvmsg(fd, &m, MSG_CMSG_CLOEXEC);
    if (nfds) *nfds = 0;
    if (r <= 0) return -1;
    if (fds && nfds) {
        for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
                uint32_t n = (uint32_t)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
                if (n > PC_CTL_MAX_FDS) n = PC_CTL_MAX_FDS;
                memcpy(fds, CMSG_DATA(c), n * sizeof(int));
                *nfds = n;
            }
    }
    if ((size_t)r < sizeof *h || h->magic != PC_CTL_MAGIC) return -1;
    return (int)((size_t)r - sizeof *h);
}

/* 连接到 Unix 路径 socket */
int pc_unix_connect(const char *path, int type);
