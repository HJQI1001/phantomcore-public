/* PhantomCore Phase 4 (M4-2b): Guest 侧通知代理与受控 Intent 桥接端到端夹具（AC-406）
 * 用法：
 *   pc_bridge_test --mode=proto
 *   pc_bridge_test --mode=post_one --session 1 --notify-id 77
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include "pc/pc_hw.h"

#define PC_HW_SOCK_PATH "/dev/socket/" PC_POLY_SOCK_HW

static int g_pass, g_fail;
static uint32_t g_seq = 1u;

static void check(const char *name, int cond) {
    if (cond) {
        g_pass++;
        printf("pc_bridge_test: PASS %s\n", name);
    } else {
        g_fail++;
        printf("pc_bridge_test: FAIL %s (errno=%d)\n", name, errno);
    }
    fflush(stdout);
}

static const char *arg_val(int argc, char **argv, const char *key, const char *def) {
    size_t kl = strlen(key);
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], key, kl) == 0) {
            if (argv[i][kl] == '=') return argv[i] + kl + 1;
            if (argv[i][kl] == '\0' && i + 1 < argc) return argv[i + 1];
        }
    }
    return def;
}

static int bridge_connect(void) {
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, PC_HW_SOCK_PATH, sizeof sa.sun_path - 1);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        close(fd);
        return -1;
    }
    pc_hw_hdr_t h;
    memset(&h, 0, sizeof h);
    h.magic = PC_HW_MAGIC;
    h.version = PC_HW_VERSION;
    h.type = PC_HW_OPEN;
    h.channel = PC_CH_BRIDGE;
    h.seq = g_seq++;
    struct iovec iov = { &h, sizeof h };
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    if (sendmsg(fd, &msg, MSG_NOSIGNAL) != (ssize_t)sizeof h) {
        close(fd);
        return -1;
    }
    pc_hw_hdr_t rh;
    uint8_t buf[64];
    struct iovec riov[2] = { { &rh, sizeof rh }, { buf, sizeof buf } };
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = riov;
    msg.msg_iovlen = 2;
    if (recvmsg(fd, &msg, 0) < (ssize_t)sizeof rh ||
        pc_hw_validate_hdr(&rh) != PC_HW_OK ||
        rh.type != PC_HW_OPENED) {
        close(fd);
        return -1;
    }
    return fd;
}

static int bridge_stats(int fd, pc_hw_stats_t *out) {
    pc_hw_hdr_t h;
    memset(&h, 0, sizeof h);
    h.magic = PC_HW_MAGIC;
    h.version = PC_HW_VERSION;
    h.type = PC_HW_STATS;
    h.channel = PC_CH_BRIDGE;
    h.seq = g_seq++;
    struct iovec iov = { &h, sizeof h };
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    if (sendmsg(fd, &msg, MSG_NOSIGNAL) != (ssize_t)sizeof h) return -1;
    pc_hw_hdr_t rh;
    struct iovec riov[2] = { { &rh, sizeof rh }, { out, sizeof *out } };
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = riov;
    msg.msg_iovlen = 2;
    return recvmsg(fd, &msg, 0) >= (ssize_t)(sizeof rh + sizeof *out) && rh.type == PC_HW_STATS ? 0 : -1;
}

static int bridge_tx(int fd, uint16_t type, const void *hdr_body, uint32_t hdr_len,
                     const void *p1, uint32_t l1, const void *p2, uint32_t l2,
                     pc_bridge_reply_t *out_rep) {
    pc_hw_hdr_t h;
    memset(&h, 0, sizeof h);
    h.magic = PC_HW_MAGIC;
    h.version = PC_HW_VERSION;
    h.type = type;
    h.channel = PC_CH_BRIDGE;
    h.seq = g_seq++;
    h.len = hdr_len + l1 + l2;
    struct iovec iov[4];
    size_t n = 0u;
    iov[n++] = (struct iovec){ &h, sizeof h };
    iov[n++] = (struct iovec){ (void *)hdr_body, hdr_len };
    if (p1 && l1 > 0u) iov[n++] = (struct iovec){ (void *)p1, l1 };
    if (p2 && l2 > 0u) iov[n++] = (struct iovec){ (void *)p2, l2 };
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = iov;
    msg.msg_iovlen = n;
    if (sendmsg(fd, &msg, MSG_NOSIGNAL) != (ssize_t)(sizeof h + h.len)) return -1;
    pc_hw_hdr_t rh;
    memset(out_rep, 0, sizeof *out_rep);
    struct iovec riov[2] = { { &rh, sizeof rh }, { out_rep, sizeof *out_rep } };
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = riov;
    msg.msg_iovlen = 2;
    if (recvmsg(fd, &msg, 0) < (ssize_t)sizeof rh || rh.type != PC_BRIDGE_REPLY) return -1;
    return 0;
}

static int post_notif(int fd, uint32_t sid, uint32_t nid, const char *t, const char *b, pc_bridge_reply_t *rep) {
    uint16_t tl = (uint16_t)strlen(t);
    uint16_t bl = (uint16_t)strlen(b);
    pc_bridge_notify_t req = { sid, nid, tl, bl, 0u };
    return bridge_tx(fd, PC_BRIDGE_NOTIFY_POST, &req, sizeof req, t, tl, b, bl, rep);
}

static int cancel_notif(int fd, uint32_t sid, uint32_t nid, pc_bridge_reply_t *rep) {
    pc_bridge_notify_t req = { sid, nid, 0u, 0u, 0u };
    return bridge_tx(fd, PC_BRIDGE_NOTIFY_CANCEL, &req, sizeof req, NULL, 0u, NULL, 0u, rep);
}

static int open_uri(int fd, uint32_t sid, const char *uri, uint32_t flags, pc_bridge_reply_t *rep) {
    uint16_t ul = (uint16_t)strlen(uri);
    pc_bridge_intent_t req = { sid, PC_BRIDGE_KIND_OPEN_URI, ul, 0u, flags };
    return bridge_tx(fd, PC_BRIDGE_INTENT_OPEN, &req, sizeof req, uri, ul, NULL, 0u, rep);
}

static int share_file(int fd, uint32_t sid, const char *path, const char *mime, uint32_t flags, pc_bridge_reply_t *rep) {
    uint16_t pl = (uint16_t)strlen(path);
    uint32_t ml = (uint32_t)strlen(mime);
    pc_bridge_intent_t req = { sid, PC_BRIDGE_KIND_SHARE_FILE, pl, ml, flags };
    return bridge_tx(fd, PC_BRIDGE_INTENT_SHARE, &req, sizeof req, path, pl, mime, ml, rep);
}

static int run_proto(void) {
    int warm = bridge_connect();
    check("warmup_bridge", warm >= 0);
    if (warm < 0) return 1;
    close(warm);
    usleep(50000);

    int fd = bridge_connect();
    check("connect_bridge", fd >= 0);
    if (fd < 0) return 1;

    pc_hw_stats_t st_before, st_after;
    memset(&st_before, 0, sizeof st_before);
    memset(&st_after, 0, sizeof st_after);
    check("stats_before_ok", bridge_stats(fd, &st_before) == 0);

    pc_bridge_reply_t rep;

    /* 1. 合法通知投递 + 同秒 5 条限流（第 6 条必拒） */
    int burst_ok = 1;
    for (uint32_t i = 1u; i <= 5u; i++) {
        if (post_notif(fd, 2u, i, "融合通知测试", "验证限流窗口", &rep) != 0 || rep.accepted != 1u) {
            burst_ok = 0;
        }
    }
    check("notify_burst_5_ok", burst_ok);
    check("notify_rate_limit_6th",
          post_notif(fd, 2u, 6u, "融合通知测试", "超出每秒上限", &rep) == 0 &&
          rep.accepted == 0u && rep.err_code == PC_HW_E_LIMIT);

    /* 2. 跨窗口补满 16 条活跃上限（第 17 条必拒，取消 1 条后可继续） */
    usleep(1100000);
    int cap_ok = 1;
    for (uint32_t i = 6u; i <= 16u; i++) {
        if (i == 11u || i == 16u) usleep(1100000);
        if (post_notif(fd, 2u, i, "活跃上限", "填充槽位", &rep) != 0 || rep.accepted != 1u) {
            cap_ok = 0;
        }
    }
    check("notify_active_16_ok", cap_ok);
    usleep(1100000);
    check("notify_active_17th_limit",
          post_notif(fd, 2u, 17u, "活跃上限", "超出活跃上限", &rep) == 0 &&
          rep.accepted == 0u && rep.err_code == PC_HW_E_LIMIT);
    check("notify_cancel_frees_slot",
          cancel_notif(fd, 2u, 1u, &rep) == 0 && rep.accepted == 1u);
    check("notify_17th_after_cancel_ok",
          post_notif(fd, 2u, 17u, "活跃上限", "释放后投递成功", &rep) == 0 && rep.accepted == 1u);

    /* 清理测试通知 */
    for (uint32_t i = 2u; i <= 17u; i++) (void)cancel_notif(fd, 2u, i, &rep);

    /* 3. OPEN_URI 白名单正例 */
    check("open_uri_https", open_uri(fd, 2u, "https://example.com/docs", 0u, &rep) == 0 && rep.accepted == 1u);
    check("open_uri_mailto", open_uri(fd, 2u, "mailto:dev@example.com", 0u, &rep) == 0 && rep.accepted == 1u);
    check("open_uri_geo", open_uri(fd, 2u, "geo:31.2304,121.4737", 0u, &rep) == 0 && rep.accepted == 1u);

    /* 4. SHARE_FILE 正例（写入 /data/local/tmp/pc_share_demo.txt） */
    int dfd = open("/data/local/tmp/pc_share_demo.txt", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    const char *demo_body = "phantomcore-bridge-share-ok\n";
    if (dfd >= 0) {
        (void)!write(dfd, demo_body, strlen(demo_body));
        close(dfd);
    }
    check("share_file_valid",
          share_file(fd, 2u, "/data/local/tmp/pc_share_demo.txt", "text/plain", 0u, &rep) == 0 &&
          rep.accepted == 1u);

    /* 5. 全部安全负例必拒 */
    check("reject_file_scheme", open_uri(fd, 2u, "file:///etc/hosts", 0u, &rep) == 0 && rep.accepted == 0u);
    check("reject_http_scheme", open_uri(fd, 2u, "http://example.com", 0u, &rep) == 0 && rep.accepted == 0u);
    check("reject_intent_scheme", open_uri(fd, 2u, "intent://scan/#Intent;end", 0u, &rep) == 0 && rep.accepted == 0u);
    check("reject_content_scheme", open_uri(fd, 2u, "content://com.android.contacts/data", 0u, &rep) == 0 && rep.accepted == 0u);
    check("reject_component_inject",
          open_uri(fd, 2u, "https://example.com/#Intent;component=a/b;end", 0u, &rep) == 0 && rep.accepted == 0u);
    check("reject_bad_flags", open_uri(fd, 2u, "https://example.com/a", 1u, &rep) == 0 && rep.accepted == 0u);
    check("reject_share_traversal",
          share_file(fd, 2u, "/data/local/tmp/../../etc/hosts", "text/plain", 0u, &rep) == 0 && rep.accepted == 0u);
    check("reject_share_bad_mime",
          share_file(fd, 2u, "/data/local/tmp/pc_share_demo.txt", "text plain", 0u, &rep) == 0 && rep.accepted == 0u);

    /* 符号链接逃逸负例 */
    unlink("/data/local/tmp/pc_evil_link");
    if (symlink("/system/build.prop", "/data/local/tmp/pc_evil_link") == 0) {
        check("reject_share_symlink_escape",
              share_file(fd, 2u, "/data/local/tmp/pc_evil_link", "text/plain", 0u, &rep) == 0 &&
              rep.accepted == 0u);
        unlink("/data/local/tmp/pc_evil_link");
    } else {
        check("reject_share_symlink_escape", 0);
    }

    int extra = bridge_connect();
    if (extra >= 0) close(extra);
    usleep(80000);
    check("stats_after_ok", bridge_stats(fd, &st_after) == 0);
    printf("pc_bridge_test: hw_open_fds before=%llu after=%llu delta=%lld\n",
           (unsigned long long)st_before.open_fds,
           (unsigned long long)st_after.open_fds,
           (long long)(st_after.open_fds - st_before.open_fds));
    check("hw_fd_delta_zero", st_after.open_fds == st_before.open_fds);

    close(fd);
    printf("pc_bridge_test: summary mode=proto pass=%d fail=%d result=%s\n",
           g_pass, g_fail, g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}

static int run_post_one(uint32_t sid, uint32_t nid) {
    int fd = bridge_connect();
    if (fd < 0) return 1;
    pc_bridge_reply_t rep;
    int rc = post_notif(fd, sid, nid, "PhantomCore 融合提醒", "点击唤醒后台会话", &rep);
    close(fd);
    int ok = (rc == 0 && rep.accepted == 1u);
    printf("pc_bridge_test: post_one sid=%u nid=%u accepted=%u err=%d result=%s\n",
           sid, nid, rep.accepted, rep.err_code, ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

int main(int argc, char **argv) {
    const char *mode = arg_val(argc, argv, "--mode", "proto");
    if (strcmp(mode, "proto") == 0) return run_proto();
    if (strcmp(mode, "post_one") == 0) {
        uint32_t sid = (uint32_t)strtoul(arg_val(argc, argv, "--session", "1"), NULL, 10);
        uint32_t nid = (uint32_t)strtoul(arg_val(argc, argv, "--notify-id", "77"), NULL, 10);
        return run_post_one(sid, nid);
    }
    fprintf(stderr, "usage: pc_bridge_test --mode=proto | --mode=post_one [--session N] [--notify-id ID]\n");
    return 2;
}
