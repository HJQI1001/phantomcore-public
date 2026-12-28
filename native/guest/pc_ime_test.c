/* PhantomCore Phase 4 (M4-2a): Guest 侧中文输入法桥接端到端验证夹具（AC-405）
 * 用法：
 *   pc_ime_test --mode=proto
 *   pc_ime_test --mode=listen --expect 5 --timeout-ms 15000
 * 隐私红线：不向日志回显任意用户文本内容，仅输出布尔匹配与字节长度。
 */
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include "pc/pc_hw.h"

#define PC_HW_SOCK_PATH "/dev/socket/" PC_POLY_SOCK_HW

static int g_pass, g_fail;

static void check(const char *name, int cond) {
    if (cond) {
        g_pass++;
        printf("pc_ime_test: PASS %s\n", name);
    } else {
        g_fail++;
        printf("pc_ime_test: FAIL %s (errno=%d)\n", name, errno);
    }
    fflush(stdout);
}

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull;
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

static int hw_connect_role(uint32_t role) {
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
    h.channel = PC_CH_IME;
    h.seq = 1u;
    h.len = sizeof(pc_ime_open_t);
    pc_ime_open_t req = { role, 0u };
    struct iovec iov[2] = { { &h, sizeof h }, { &req, sizeof req } };
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = iov;
    msg.msg_iovlen = 2;
    if (sendmsg(fd, &msg, MSG_NOSIGNAL) != (ssize_t)(sizeof h + sizeof req)) {
        close(fd);
        return -1;
    }
    pc_hw_hdr_t rh;
    uint8_t rbuf[64];
    struct iovec riov[2] = { { &rh, sizeof rh }, { rbuf, sizeof rbuf } };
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

static int hw_query_stats(int fd, uint32_t seq, pc_hw_stats_t *out) {
    pc_hw_hdr_t h;
    memset(&h, 0, sizeof h);
    h.magic = PC_HW_MAGIC;
    h.version = PC_HW_VERSION;
    h.type = PC_HW_STATS;
    h.channel = PC_CH_IME;
    h.seq = seq;
    h.len = 0u;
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
    ssize_t n = recvmsg(fd, &msg, 0);
    if (n < (ssize_t)(sizeof rh + sizeof *out) || rh.type != PC_HW_STATS) return -1;
    return 0;
}

static int send_ime_raw(int fd, uint32_t seq, const pc_ime_event_t *ev, const uint8_t *text,
                        uint32_t text_len, pc_hw_hdr_t *out_rh, pc_ime_ack_t *out_ack) {
    pc_hw_hdr_t h;
    memset(&h, 0, sizeof h);
    h.magic = PC_HW_MAGIC;
    h.version = PC_HW_VERSION;
    h.type = PC_IME_EVENT;
    h.channel = PC_CH_IME;
    h.seq = seq;
    h.len = (uint32_t)sizeof(*ev) + text_len;
    struct iovec iov[3];
    iov[0].iov_base = &h;
    iov[0].iov_len = sizeof h;
    iov[1].iov_base = (void *)ev;
    iov[1].iov_len = sizeof *ev;
    size_t niov = 2u;
    if (text && text_len > 0u) {
        iov[2].iov_base = (void *)text;
        iov[2].iov_len = text_len;
        niov = 3u;
    }
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = iov;
    msg.msg_iovlen = niov;
    if (sendmsg(fd, &msg, MSG_NOSIGNAL) != (ssize_t)(sizeof h + h.len)) return -1;

    struct iovec riov[2] = { { out_rh, sizeof *out_rh }, { out_ack, sizeof *out_ack } };
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = riov;
    msg.msg_iovlen = 2;
    ssize_t rn = recvmsg(fd, &msg, 0);
    if (rn < (ssize_t)sizeof *out_rh) return -1;
    return 0;
}

static int recv_ime_event(int fd, int timeout_ms, pc_ime_event_t *out_ev, uint8_t *out_text, uint32_t cap) {
    struct pollfd pfd = { .fd = fd, .events = POLLIN, .revents = 0 };
    int pr = poll(&pfd, 1, timeout_ms);
    if (pr <= 0) return -1;
    pc_hw_hdr_t h;
    uint8_t buf[PC_HW_MAX_MSG];
    struct iovec iov[2] = { { &h, sizeof h }, { buf, sizeof buf } };
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = iov;
    msg.msg_iovlen = 2;
    ssize_t n = recvmsg(fd, &msg, 0);
    if (n < (ssize_t)(sizeof h + sizeof *out_ev) || pc_hw_validate_hdr(&h) != PC_HW_OK || h.type != PC_IME_EVENT) {
        return -1;
    }
    memcpy(out_ev, buf, sizeof *out_ev);
    uint32_t tlen = out_ev->text_len;
    if (h.len != sizeof(*out_ev) + tlen || tlen > cap) return -1;
    if (tlen > 0u) memcpy(out_text, buf + sizeof *out_ev, tlen);
    return 0;
}

static int run_proto(void) {
    int sub = hw_connect_role(PC_IME_ROLE_SUBSCRIBER);
    check("connect_subscriber", sub >= 0);
    if (sub < 0) return 1;

    /* 预热一次 source 连接并关闭，避免首次懒初始化干扰稳态 FD 基线 */
    int warm = hw_connect_role(PC_IME_ROLE_SOURCE);
    check("warmup_source", warm >= 0);
    if (warm >= 0) close(warm);
    usleep(50000);

    pc_hw_stats_t st_before, st_after;
    memset(&st_before, 0, sizeof st_before);
    memset(&st_after, 0, sizeof st_after);
    check("stats_before_ok", hw_query_stats(sub, 10u, &st_before) == 0);

    int src = hw_connect_role(PC_IME_ROLE_SOURCE);
    check("connect_source", src >= 0);
    if (src < 0) {
        close(sub);
        return 1;
    }

    pc_hw_hdr_t rh;
    pc_ime_ack_t ack;
    pc_ime_event_t ev, rx;
    uint8_t rx_text[PC_IME_MAX_TEXT_BYTES + 1u];

    /* 正例 1：拼音组合态 */
    const uint8_t *comp = (const uint8_t *)"nihao";
    memset(&ev, 0, sizeof ev);
    ev.session_id = 1u;
    ev.op = PC_IME_OP_COMPOSING;
    ev.sel_start = 1;
    ev.sel_end = 1;
    ev.text_len = 5u;
    check("send_composing_ack", send_ime_raw(src, 20u, &ev, comp, 5u, &rh, &ack) == 0 &&
          rh.status == PC_HW_OK && ack.accepted == 1u);
    check("recv_composing_exact", recv_ime_event(sub, 2000, &rx, rx_text, PC_IME_MAX_TEXT_BYTES) == 0 &&
          rx.op == PC_IME_OP_COMPOSING && rx.text_len == 5u && memcmp(rx_text, comp, 5u) == 0);

    /* 正例 2：中文 + Emoji 提交态 */
    const uint8_t *zh = (const uint8_t *)"你好世界😀";
    uint32_t zh_len = (uint32_t)strlen((const char *)zh);
    memset(&ev, 0, sizeof ev);
    ev.session_id = 1u;
    ev.op = PC_IME_OP_COMMIT;
    ev.sel_start = 1;
    ev.sel_end = 1;
    ev.text_len = zh_len;
    check("send_commit_zh_emoji_ack", send_ime_raw(src, 21u, &ev, zh, zh_len, &rh, &ack) == 0 &&
          rh.status == PC_HW_OK && ack.accepted == 1u);
    check("recv_commit_zh_emoji_exact", recv_ime_event(sub, 2000, &rx, rx_text, PC_IME_MAX_TEXT_BYTES) == 0 &&
          rx.op == PC_IME_OP_COMMIT && rx.text_len == zh_len && memcmp(rx_text, zh, zh_len) == 0);

    /* 正例 3：恰好 PC_IME_MAX_TEXT_BYTES 边界 */
    uint8_t max_buf[PC_IME_MAX_TEXT_BYTES];
    memset(max_buf, 'A', sizeof max_buf);
    memset(&ev, 0, sizeof ev);
    ev.session_id = 1u;
    ev.op = PC_IME_OP_COMMIT;
    ev.text_len = PC_IME_MAX_TEXT_BYTES;
    check("send_4096_boundary_ack", send_ime_raw(src, 22u, &ev, max_buf, PC_IME_MAX_TEXT_BYTES, &rh, &ack) == 0 &&
          rh.status == PC_HW_OK && ack.accepted == 1u);
    check("recv_4096_boundary_exact", recv_ime_event(sub, 2000, &rx, rx_text, PC_IME_MAX_TEXT_BYTES) == 0 &&
          rx.text_len == PC_IME_MAX_TEXT_BYTES && memcmp(rx_text, max_buf, PC_IME_MAX_TEXT_BYTES) == 0);

    /* 正例 4：DELETE / SELECTION / ACTION */
    memset(&ev, 0, sizeof ev);
    ev.session_id = 1u;
    ev.op = PC_IME_OP_DELETE;
    ev.sel_start = 1;
    ev.sel_end = 0;
    check("send_delete_ack", send_ime_raw(src, 23u, &ev, NULL, 0u, &rh, &ack) == 0 && ack.accepted == 1u);
    check("recv_delete_exact", recv_ime_event(sub, 2000, &rx, rx_text, PC_IME_MAX_TEXT_BYTES) == 0 &&
          rx.op == PC_IME_OP_DELETE && rx.sel_start == 1 && rx.sel_end == 0);

    ev.op = PC_IME_OP_SELECTION;
    ev.sel_start = 2;
    ev.sel_end = 4;
    check("send_selection_ack", send_ime_raw(src, 24u, &ev, NULL, 0u, &rh, &ack) == 0 && ack.accepted == 1u);
    check("recv_selection_exact", recv_ime_event(sub, 2000, &rx, rx_text, PC_IME_MAX_TEXT_BYTES) == 0 &&
          rx.op == PC_IME_OP_SELECTION && rx.sel_start == 2 && rx.sel_end == 4);

    ev.op = PC_IME_OP_ACTION;
    ev.sel_start = 0;
    ev.sel_end = 0;
    ev.action_id = 4u;
    check("send_action_ack", send_ime_raw(src, 25u, &ev, NULL, 0u, &rh, &ack) == 0 && ack.accepted == 1u);
    check("recv_action_exact", recv_ime_event(sub, 2000, &rx, rx_text, PC_IME_MAX_TEXT_BYTES) == 0 &&
          rx.op == PC_IME_OP_ACTION && rx.action_id == 4u);

    /* 负例：超 PC_IME_MAX_TEXT_BYTES、非法 UTF-8、NUL 字节、非法 op、非零 flags */
    uint8_t over_buf[PC_IME_MAX_TEXT_BYTES + 1u];
    memset(over_buf, 'B', sizeof over_buf);
    memset(&ev, 0, sizeof ev);
    ev.op = PC_IME_OP_COMMIT;
    ev.text_len = PC_IME_MAX_TEXT_BYTES + 1u;
    check("reject_4097_oversize", send_ime_raw(src, 30u, &ev, over_buf, PC_IME_MAX_TEXT_BYTES + 1u, &rh, &ack) == 0 &&
          rh.status == PC_HW_E_SIZE && ack.accepted == 0u);

    const uint8_t bad_utf8[] = { 0xFFu, 0xFEu };
    ev.text_len = 2u;
    check("reject_bad_utf8", send_ime_raw(src, 31u, &ev, bad_utf8, 2u, &rh, &ack) == 0 &&
          rh.status == PC_HW_E_PROTO && ack.accepted == 0u);

    const uint8_t nul_text[] = { 'a', 'b', 0x00u, 'c', 'd' };
    ev.text_len = 5u;
    check("reject_nul_byte", send_ime_raw(src, 32u, &ev, nul_text, 5u, &rh, &ack) == 0 &&
          rh.status == PC_HW_E_PROTO && ack.accepted == 0u);

    ev.op = 99u;
    ev.text_len = 0u;
    check("reject_bad_op", send_ime_raw(src, 33u, &ev, NULL, 0u, &rh, &ack) == 0 &&
          rh.status == PC_HW_E_UNSUPPORTED && ack.accepted == 0u);

    ev.op = PC_IME_OP_COMMIT;
    ev.flags = 1u;
    check("reject_nonzero_flags", send_ime_raw(src, 34u, &ev, NULL, 0u, &rh, &ack) == 0 &&
          rh.status == PC_HW_E_PROTO && ack.accepted == 0u);

    close(src);
    usleep(80000);
    check("stats_after_ok", hw_query_stats(sub, 40u, &st_after) == 0);
    printf("pc_ime_test: hw_open_fds before=%llu after=%llu delta=%lld\n",
           (unsigned long long)st_before.open_fds,
           (unsigned long long)st_after.open_fds,
           (long long)(st_after.open_fds - st_before.open_fds));
    check("hw_fd_delta_zero", st_after.open_fds == st_before.open_fds);
    close(sub);

    printf("pc_ime_test: summary mode=proto pass=%d fail=%d result=%s\n",
           g_pass, g_fail, g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}

static int run_listen(int expect_count, int timeout_ms) {
    int sub = hw_connect_role(PC_IME_ROLE_SUBSCRIBER);
    check("listen_connect_sub", sub >= 0);
    if (sub < 0) return 1;
    printf("IME_LISTEN_READY expect=%d\n", expect_count);
    fflush(stdout);

    const uint8_t *exp_comp = (const uint8_t *)"nihao";
    const uint8_t *exp_zh = (const uint8_t *)"你好世界😀";
    uint32_t exp_zh_len = (uint32_t)strlen((const char *)exp_zh);
    uint64_t deadline = mono_ms() + (uint64_t)timeout_ms;
    int got = 0;

    while (got < expect_count) {
        uint64_t now = mono_ms();
        if (now >= deadline) break;
        pc_ime_event_t rx;
        uint8_t text[PC_IME_MAX_TEXT_BYTES + 1u];
        if (recv_ime_event(sub, (int)(deadline - now), &rx, text, PC_IME_MAX_TEXT_BYTES) != 0) break;
        if (got == 0) {
            check("host_seq_0_composing", rx.op == PC_IME_OP_COMPOSING && rx.text_len == 5u && memcmp(text, exp_comp, 5u) == 0);
        } else if (got == 1) {
            check("host_seq_1_commit_zh_emoji", rx.op == PC_IME_OP_COMMIT && rx.text_len == exp_zh_len && memcmp(text, exp_zh, exp_zh_len) == 0);
        } else if (got == 2) {
            check("host_seq_2_delete", rx.op == PC_IME_OP_DELETE && rx.sel_start == 1 && rx.sel_end == 0 && rx.text_len == 0u);
        } else if (got == 3) {
            check("host_seq_3_selection", rx.op == PC_IME_OP_SELECTION && rx.sel_start == 2 && rx.sel_end == 4 && rx.text_len == 0u);
        } else if (got == 4) {
            check("host_seq_4_action_send", rx.op == PC_IME_OP_ACTION && rx.action_id == 4u && rx.text_len == 0u);
        }
        got++;
    }
    close(sub);
    check("listen_received_all", got == expect_count);
    printf("pc_ime_test: summary mode=listen got=%d expect=%d pass=%d fail=%d result=%s\n",
           got, expect_count, g_pass, g_fail, g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    const char *mode = arg_val(argc, argv, "--mode", "proto");
    if (strcmp(mode, "proto") == 0) return run_proto();
    if (strcmp(mode, "listen") == 0) {
        int exp = atoi(arg_val(argc, argv, "--expect", "5"));
        int tmo = atoi(arg_val(argc, argv, "--timeout-ms", "15000"));
        if (exp <= 0) exp = 5;
        if (tmo <= 0) tmo = 15000;
        return run_listen(exp, tmo);
    }
    fprintf(stderr, "usage: pc_ime_test --mode=proto | --mode=listen [--expect N] [--timeout-ms MS]\n");
    return 2;
}
