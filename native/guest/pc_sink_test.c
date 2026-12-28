/* PhantomCore M4-0a: Guest 离屏渲染槽（OffscreenSink）协议与持续帧流测试（AC-401） */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include "guest_common.h"
#include "pc/pc_gpu.h"

#define PC_GPU_SOCK_PATH "/dev/socket/" PC_POLY_SOCK_GPU

static int g_pass, g_fail;

static void check(const char *name, int cond) {
    if (cond) {
        g_pass++;
        printf("pc_sink_test: PASS %s\n", name);
    } else {
        g_fail++;
        printf("pc_sink_test: FAIL %s (errno=%d)\n", name, errno);
    }
    fflush(stdout);
}

static const char *arg_str(int argc, char **argv, const char *key, const char *def) {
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
    size_t niov = 1;
    if (payload && len > 0) {
        iov[1].iov_base = (void *)payload;
        iov[1].iov_len = len;
        niov = 2;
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
    msg.msg_iovlen = 2;
    ssize_t n = recvmsg(fd, &msg, 0);
    if (n < (ssize_t)sizeof *h) return -1;
    if (pc_gpu_validate_hdr(h) != 0) return -1;
    return 0;
}

static int test_bad_sink(const char *name, pc_gpu_sink_t bad) {
    int fd = gpu_connect();
    if (fd < 0) {
        check(name, 0);
        return -1;
    }
    pc_gpu_hdr_t rh;
    uint8_t buf[64];
    memset(buf, 0, sizeof buf);
    int rejected = (gpu_send(fd, PC_GPU_SET_SINK, 1, &bad, sizeof bad) == 0 &&
                    gpu_recv(fd, &rh, buf, sizeof buf) == 0 &&
                    rh.type == PC_GPU_ERROR);
    close(fd);
    check(name, rejected);
    return rejected ? 0 : -1;
}

/* 协议正负例验证：切换 OFFSCREEN/DISPLAY 及非法字段拒收 */
static int run_proto(void) {
    int fd = gpu_connect();
    check("connect_gpu_sock", fd >= 0);
    if (fd < 0) return 1;

    pc_gpu_hdr_t rh;
    pc_gpu_backend_info_t info;
    memset(&info, 0, sizeof info);
    check("hello_ok", gpu_send(fd, PC_GPU_HELLO, 1, NULL, 0) == 0 &&
          gpu_recv(fd, &rh, &info, sizeof info) == 0 && rh.type == PC_GPU_BACKEND);

    pc_gpu_sink_t req = pc_gpu_normalize_sink(PC_SINK_OFFSCREEN, 1u, 0u);
    pc_gpu_sink_t rsp;
    memset(&rsp, 0, sizeof rsp);
    check("set_sink_offscreen_1hz", gpu_send(fd, PC_GPU_SET_SINK, 2, &req, sizeof req) == 0 &&
          gpu_recv(fd, &rh, &rsp, sizeof rsp) == 0 && rh.type == PC_GPU_SET_SINK &&
          rsp.mode == PC_SINK_OFFSCREEN && rsp.max_bg_hz == 1u);

    req = pc_gpu_normalize_sink(PC_SINK_OFFSCREEN, 3u, 0u);
    memset(&rsp, 0, sizeof rsp);
    check("set_sink_offscreen_3hz", gpu_send(fd, PC_GPU_SET_SINK, 3, &req, sizeof req) == 0 &&
          gpu_recv(fd, &rh, &rsp, sizeof rsp) == 0 && rh.type == PC_GPU_SET_SINK &&
          rsp.mode == PC_SINK_OFFSCREEN && rsp.max_bg_hz == 3u);

    req = pc_gpu_normalize_sink(PC_SINK_DISPLAY, 1u, 0u);
    memset(&rsp, 0, sizeof rsp);
    check("set_sink_display", gpu_send(fd, PC_GPU_SET_SINK, 4, &req, sizeof req) == 0 &&
          gpu_recv(fd, &rh, &rsp, sizeof rsp) == 0 && rh.type == PC_GPU_SET_SINK &&
          rsp.mode == PC_SINK_DISPLAY);
    close(fd);

    /* 负例：非法模式、后台 0Hz、超限 99Hz、非零 flags 均须返回 PC_GPU_ERROR */
    test_bad_sink("reject_bad_mode", (pc_gpu_sink_t){ 9u, 1u, 0u, 0u });
    test_bad_sink("reject_zero_bg_hz", (pc_gpu_sink_t){ PC_SINK_OFFSCREEN, 0u, 0u, 0u });
    test_bad_sink("reject_bg_hz_99", (pc_gpu_sink_t){ PC_SINK_OFFSCREEN, 99u, 0u, 0u });
    test_bad_sink("reject_nonzero_flags", (pc_gpu_sink_t){ PC_SINK_DISPLAY, 1u, 0u, 1u });

    printf("pc_sink_test: summary mode=proto pass=%d fail=%d result=%s\n",
           g_pass, g_fail, g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}

/* 持续帧流测试：在前后台频繁销毁/重建 Surface 期间保持 seq 严格递增且零错误 */
static int run_stream(long sec, long fps) {
    if (sec <= 0) sec = 30;
    if (fps <= 0) fps = 30;
    int fd = gpu_connect();
    if (fd < 0) {
        printf("pc_sink_test: connect failed: %s\n", strerror(errno));
        return 1;
    }

    pc_gpu_hdr_t rh;
    pc_gpu_backend_info_t info;
    memset(&info, 0, sizeof info);
    if (gpu_send(fd, PC_GPU_HELLO, 1, NULL, 0) != 0 ||
        gpu_recv(fd, &rh, &info, sizeof info) != 0 ||
        rh.type != PC_GPU_BACKEND || info.width == 0 || info.height == 0) {
        close(fd);
        printf("pc_sink_test: handshake failed\n");
        return 1;
    }

    pc_gpu_pace_t preq;
    memset(&preq, 0, sizeof preq);
    preq.target_hz = (uint32_t)fps;
    pc_gpu_pace_t pace = pc_gpu_clamp_pace((uint32_t)fps, PC_GPU_PACE_SAFE_MAX_HZ, 0);
    if (gpu_send(fd, PC_GPU_SET_PACE, 2, &preq, sizeof preq) == 0 &&
        gpu_recv(fd, &rh, &pace, sizeof pace) == 0 &&
        rh.type == PC_GPU_SET_PACE && pc_gpu_validate_pace(&pace) == 0) {
        /* 沿用服务端钳制后的呈现节拍 */
    }

    uint64_t seq = info.start_seq;
    uint64_t prev_seq = seq;
    uint64_t sent = 0, errs = 0;
    int seq_ok = 1;
    uint32_t msg_seq = 3;
    uint64_t start_ns = pc_mono_ns();
    uint64_t next_ns = start_ns;
    uint64_t end_ns = start_ns + (uint64_t)sec * 1000000000ull;

    while (pc_mono_ns() < end_ns) {
        seq++;
        pc_gpu_cmd_t cmds[3];
        memset(cmds, 0, sizeof cmds);
        cmds[0].op = PC_GL_VIEWPORT;
        cmds[0].argc = 4;
        cmds[0].arg[2] = info.width;
        cmds[0].arg[3] = info.height;

        cmds[1].op = PC_GL_CLEAR_COLOR;
        cmds[1].argc = 4;
        cmds[1].arg[0] = pc_gpu_f2u((float)((seq * 5u) % 256u) / 255.0f);
        cmds[1].arg[1] = pc_gpu_f2u((float)((seq * 11u) % 256u) / 255.0f);
        cmds[1].arg[2] = pc_gpu_f2u((float)((seq * 17u) % 256u) / 255.0f);
        cmds[1].arg[3] = pc_gpu_f2u(1.0f);

        cmds[2].op = PC_GL_CLEAR;
        cmds[2].argc = 1;
        cmds[2].arg[0] = PC_GL_COLOR_BUFFER_BIT_VAL;

        if (gpu_send(fd, PC_GPU_CMDS, msg_seq++, cmds, sizeof cmds) != 0) {
            errs++;
            break;
        }
        pc_gpu_frame_t pf;
        memset(&pf, 0, sizeof pf);
        pf.frame_seq = seq;
        pf.guest_mono_ns = pc_mono_ns();
        pf.width = info.width;
        pf.height = info.height;
        if (gpu_send(fd, PC_GPU_PRESENT, msg_seq++, &pf, sizeof pf) != 0) {
            errs++;
            break;
        }
        pc_gpu_frame_t ack;
        memset(&ack, 0, sizeof ack);
        if (gpu_recv(fd, &rh, &ack, sizeof ack) != 0 || rh.type != PC_GPU_FRAME_DONE || rh.status != 0) {
            errs++;
            break;
        }
        if (ack.frame_seq <= prev_seq) seq_ok = 0;
        prev_seq = ack.frame_seq;
        sent++;

        next_ns += pace.interval_ns;
        uint64_t now = pc_mono_ns();
        if (now < next_ns) pc_sleep_until_mono_ns(next_ns);
        else if (now - next_ns > pace.interval_ns) next_ns = now;
    }

    close(fd);
    int ok = (sent > 0 && errs == 0 && seq_ok);
    printf("pc_sink_test: summary mode=stream sec=%ld frames=%llu last_seq=%llu seq_strict=%d errs=%llu result=%s\n",
           sec, (unsigned long long)sent, (unsigned long long)prev_seq,
           seq_ok, (unsigned long long)errs, ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

int main(int argc, char **argv) {
    const char *mode = arg_str(argc, argv, "--mode", "proto");
    if (strcmp(mode, "proto") == 0) return run_proto();
    if (strcmp(mode, "stream") == 0) {
        long sec = pc_arg_long(argc, argv, "--sec", 30);
        long fps = pc_arg_long(argc, argv, "--fps", 30);
        return run_stream(sec, fps);
    }
    fprintf(stderr, "usage: pc_sink_test --mode=proto|stream [--sec S] [--fps F]\n");
    return 2;
}
