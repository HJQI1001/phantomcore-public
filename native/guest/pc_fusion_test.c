/* PhantomCore Phase 4 (M4-1a): Guest 侧融合会话属性视图与离屏槽关联验证夹具（AC-403）
 * 用法：pc_fusion_test --mode=verify --expect-active <id> --expect-count <n> [--bg-session <bg_id>]
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/system_properties.h>
#include <sys/un.h>
#include <unistd.h>
#include "pc/pc_fusion.h"
#include "pc/pc_gpu.h"

#define PC_GPU_SOCK_PATH "/dev/socket/" PC_POLY_SOCK_GPU

static int g_pass, g_fail;

static void check(const char *name, int cond) {
    if (cond) {
        g_pass++;
        printf("pc_fusion_test: PASS %s\n", name);
    } else {
        g_fail++;
        printf("pc_fusion_test: FAIL %s (errno=%d)\n", name, errno);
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

static int gpu_connect(void) {
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, PC_GPU_SOCK_PATH, sizeof sa.sun_path - 1);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int gpu_send(int fd, uint16_t type, uint32_t seq, const void *payload, uint32_t len) {
    pc_gpu_hdr_t h;
    memset(&h, 0, sizeof h);
    h.magic = PC_GPU_MAGIC;
    h.version = PC_GPU_VERSION;
    h.type = type;
    h.seq = seq;
    h.len = len;
    struct iovec iov[2];
    iov[0].iov_base = &h;
    iov[0].iov_len = sizeof h;
    size_t niov = 1u;
    if (payload && len > 0u) {
        iov[1].iov_base = (void *)payload;
        iov[1].iov_len = len;
        niov = 2u;
    }
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = iov;
    msg.msg_iovlen = niov;
    return sendmsg(fd, &msg, MSG_NOSIGNAL) >= (ssize_t)sizeof h ? 0 : -1;
}

static int gpu_recv(int fd, pc_gpu_hdr_t *h, void *buf, uint32_t cap) {
    struct iovec iov[2];
    iov[0].iov_base = h;
    iov[0].iov_len = sizeof *h;
    iov[1].iov_base = buf;
    iov[1].iov_len = cap;
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = iov;
    msg.msg_iovlen = 2u;
    ssize_t n = recvmsg(fd, &msg, 0);
    if (n < (ssize_t)sizeof *h) return -1;
    return pc_gpu_validate_hdr(h);
}

static int check_prop_eq(const char *test_name, const char *prop_name, const char *expect) {
    char val[PROP_VALUE_MAX];
    memset(val, 0, sizeof val);
    int len = __system_property_get(prop_name, val);
    int ok = (len > 0 && strcmp(val, expect) == 0);
    printf("pc_fusion_test: prop %s='%s' expect='%s'\n", prop_name, val, expect);
    check(test_name, ok);
    return ok ? 0 : -1;
}

int main(int argc, char **argv) {
    const char *mode = arg_val(argc, argv, "--mode", "verify");
    const char *exp_active_s = arg_val(argc, argv, "--expect-active", "");
    const char *exp_count_s = arg_val(argc, argv, "--expect-count", "");
    const char *bg_s = arg_val(argc, argv, "--bg-session", "");

    if (strcmp(mode, "verify") != 0 || exp_active_s[0] == '\0' || exp_count_s[0] == '\0') {
        fprintf(stderr, "usage: pc_fusion_test --mode=verify --expect-active <id> --expect-count <n> [--bg-session <bg_id>]\n");
        return 2;
    }

    uint32_t exp_active = (uint32_t)strtoul(exp_active_s, NULL, 10);
    int has_bg = (bg_s[0] != '\0');
    uint32_t bg_id = has_bg ? (uint32_t)strtoul(bg_s, NULL, 10) : 0u;

    /* 1. 核验 Guest 共享属性区中的融合模式只读视图 */
    (void)check_prop_eq("prop_reported_display_id_zero", "pc.fusion.reported_display_id", "0");
    (void)check_prop_eq("prop_max_sessions_4", "pc.fusion.max_sessions", "4");
    (void)check_prop_eq("prop_active_session", "pc.fusion.active_session", exp_active_s);
    (void)check_prop_eq("prop_session_count", "pc.fusion.session_count", exp_count_s);

    char gen_val[PROP_VALUE_MAX];
    memset(gen_val, 0, sizeof gen_val);
    int gen_len = __system_property_get("pc.fusion.lease_gen", gen_val);
    unsigned long long lease_gen = (gen_len > 0) ? strtoull(gen_val, NULL, 10) : 0ull;
    printf("pc_fusion_test: prop pc.fusion.lease_gen='%s'\n", gen_val);
    check("prop_lease_gen_positive", gen_len > 0 && lease_gen >= 1ull);

    /* 2. 核验 :gpu_slot 接受按会话切换 DISPLAY / OFFSCREEN 并拒绝非法 mode */
    int fd = gpu_connect();
    check("connect_gpu_sock", fd >= 0);
    if (fd >= 0) {
        pc_gpu_hdr_t rh;
        pc_gpu_backend_info_t info;
        memset(&info, 0, sizeof info);
        check("gpu_hello_ok",
              gpu_send(fd, PC_GPU_HELLO, 1u, NULL, 0u) == 0 &&
              gpu_recv(fd, &rh, &info, sizeof info) == 0 &&
              rh.type == PC_GPU_BACKEND);

        pc_gpu_sink_t req = pc_gpu_normalize_sink(PC_SINK_DISPLAY, 1u, exp_active);
        pc_gpu_sink_t rsp;
        memset(&rsp, 0, sizeof rsp);
        check("gpu_sink_display_active",
              gpu_send(fd, PC_GPU_SET_SINK, 2u, &req, sizeof req) == 0 &&
              gpu_recv(fd, &rh, &rsp, sizeof rsp) == 0 &&
              rh.type == PC_GPU_SET_SINK &&
              rsp.mode == PC_SINK_DISPLAY &&
              rsp.session_id == exp_active);

        if (has_bg) {
            req = pc_gpu_normalize_sink(PC_SINK_OFFSCREEN, 1u, bg_id);
            memset(&rsp, 0, sizeof rsp);
            check("gpu_sink_offscreen_bg",
                  gpu_send(fd, PC_GPU_SET_SINK, 3u, &req, sizeof req) == 0 &&
                  gpu_recv(fd, &rh, &rsp, sizeof rsp) == 0 &&
                  rh.type == PC_GPU_SET_SINK &&
                  rsp.mode == PC_SINK_OFFSCREEN &&
                  rsp.max_bg_hz == 1u &&
                  rsp.session_id == bg_id);
        }

        pc_gpu_sink_t bad = { 99u, 1u, exp_active, 0u };
        uint8_t err_buf[64];
        memset(err_buf, 0, sizeof err_buf);
        check("gpu_sink_reject_bad_mode",
              gpu_send(fd, PC_GPU_SET_SINK, 4u, &bad, sizeof bad) == 0 &&
              gpu_recv(fd, &rh, err_buf, sizeof err_buf) == 0 &&
              rh.type == PC_GPU_ERROR);

        close(fd);
    }

    printf("pc_fusion_test: summary mode=verify pass=%d fail=%d result=%s\n",
           g_pass, g_fail, g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}
