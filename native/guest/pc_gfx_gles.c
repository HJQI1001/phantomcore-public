/* PhantomCore M2-2: Guest GLES 指令流客户端（经 /dev/socket/pc_gpu 发往 :gpu_slot，§5.4） */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include "guest_common.h"
#include "pc/pc_gpu.h"

#define PC_GPU_SOCK_PATH "/dev/socket/" PC_POLY_SOCK_GPU
#define PC_CMD_BATCH_MAX 1024

/* 5x7 点阵数字（与 CPU 版 pc_gfxdemo 保持一致） */
static const uint8_t GFONT[10][7] = {
    {0x0e,0x11,0x13,0x15,0x19,0x11,0x0e}, {0x04,0x0c,0x04,0x04,0x04,0x04,0x0e},
    {0x0e,0x11,0x01,0x02,0x04,0x08,0x1f}, {0x1f,0x02,0x04,0x02,0x01,0x11,0x0e},
    {0x02,0x06,0x0a,0x12,0x1f,0x02,0x02}, {0x1f,0x10,0x1e,0x01,0x01,0x11,0x0e},
    {0x06,0x08,0x10,0x1e,0x11,0x11,0x0e}, {0x1f,0x01,0x02,0x04,0x08,0x08,0x08},
    {0x0e,0x11,0x11,0x0e,0x11,0x11,0x0e}, {0x0e,0x11,0x11,0x0f,0x01,0x02,0x0c}
};

typedef struct cmd_batch {
    pc_gpu_cmd_t cmds[PC_CMD_BATCH_MAX];
    uint32_t count;
} cmd_batch_t;

static void batch_push(cmd_batch_t *b, uint16_t op, uint16_t argc,
                       uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    if (b->count >= PC_CMD_BATCH_MAX) return;
    pc_gpu_cmd_t *c = &b->cmds[b->count++];
    c->op = op;
    c->argc = argc;
    c->arg[0] = a0;
    c->arg[1] = a1;
    c->arg[2] = a2;
    c->arg[3] = a3;
}

static void batch_rect_top(cmd_batch_t *b, uint32_t H,
                           uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (w == 0 || h == 0 || y + h > H) return;
    /* OpenGL 裁剪区原点在左下，这里按屏幕高度翻转使文字正立 */
    uint32_t gl_y = H - (y + h);
    batch_push(b, PC_GL_SCISSOR, 4, x, gl_y, w, h);
    batch_push(b, PC_GL_CLEAR, 1, PC_GL_COLOR_BUFFER_BIT_VAL, 0, 0, 0);
}

static void batch_number_top(cmd_batch_t *b, uint32_t H, uint64_t val,
                             uint32_t x0, uint32_t y0, uint32_t scale,
                             float r, float g, float bl) {
    batch_push(b, PC_GL_CLEAR_COLOR, 4, pc_gpu_f2u(r), pc_gpu_f2u(g), pc_gpu_f2u(bl), pc_gpu_f2u(1.0f));
    char s[24];
    int n = snprintf(s, sizeof s, "%llu", (unsigned long long)val);
    for (int i = 0; i < n; i++) {
        int d = s[i] - '0';
        if (d < 0 || d > 9) continue;
        uint32_t dx = x0 + (uint32_t)i * 6u * scale;
        for (int row = 0; row < 7; row++) {
            for (int col = 0; col < 5; col++) {
                if (GFONT[d][row] & (0x10u >> col)) {
                    batch_rect_top(b, H, dx + (uint32_t)col * scale, y0 + (uint32_t)row * scale, scale, scale);
                }
            }
        }
    }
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

int pc_gfx_query_backend(void) {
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
    pc_gpu_hdr_t rh;
    pc_gpu_backend_info_t info;
    memset(&info, 0, sizeof info);
    int be = -1;
    if (gpu_send(fd, PC_GPU_HELLO, 1, NULL, 0) == 0 &&
        gpu_recv(fd, &rh, &info, sizeof info) == 0 &&
        rh.type == PC_GPU_BACKEND) {
        be = (int)info.backend_id;
    }
    close(fd);
    return be;
}

int pc_gfx_gles_probe(void) {
    return pc_gfx_query_backend() == (int)PC_GPU_BE_GLES;
}

int pc_gfx_gles_run(long frames, long fps, long sec) {
    if (fps <= 0) fps = 30;
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        printf("pc_gfxdemo: gles socket failed: %s\n", strerror(errno));
        return 1;
    }
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, PC_GPU_SOCK_PATH, sizeof sa.sun_path - 1);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        printf("pc_gfxdemo: connect %s failed: %s\n", PC_GPU_SOCK_PATH, strerror(errno));
        close(fd);
        return 1;
    }

    pc_gpu_hdr_t rh;
    pc_gpu_backend_info_t info;
    memset(&info, 0, sizeof info);
    if (gpu_send(fd, PC_GPU_HELLO, 1, NULL, 0) != 0 ||
        gpu_recv(fd, &rh, &info, sizeof info) != 0 ||
        rh.type != PC_GPU_BACKEND || info.width == 0 || info.height == 0) {
        printf("pc_gfxdemo: gles handshake failed\n");
        close(fd);
        return 1;
    }

    uint32_t W = info.width, H = info.height;
    uint64_t seq = info.start_seq;
    uint64_t done = 0;
    uint32_t msg_seq = 2;

    pc_gpu_pace_t pace = pc_gpu_clamp_pace((uint32_t)fps, PC_GPU_PACE_SAFE_MAX_HZ, 0);
    pc_gpu_pace_t preq;
    memset(&preq, 0, sizeof preq);
    preq.target_hz = (uint32_t)fps;
    if (gpu_send(fd, PC_GPU_SET_PACE, msg_seq++, &preq, sizeof preq) == 0 &&
        gpu_recv(fd, &rh, &pace, sizeof pace) == 0 &&
        rh.type == PC_GPU_SET_PACE && pc_gpu_validate_pace(&pace) == 0) {
        /* 服务端已按宿主 Display.Mode 上限与怪癖表返回钳制后节拍 */
    } else {
        pace = pc_gpu_clamp_pace((uint32_t)fps, PC_GPU_PACE_SAFE_MAX_HZ, 0);
    }

    uint64_t period = pace.interval_ns;
    uint64_t start_ns = pc_mono_ns();
    uint64_t next = start_ns;
    uint64_t end_ns = (sec > 0) ? (start_ns + (uint64_t)sec * 1000000000ull) : 0ull;

    printf("pc_gfxdemo: backend=gles %ux%u target_fps=%u clamped_fps=%u interval_ns=%llu start_seq=%llu\n",
           W, H, pace.target_hz, pace.clamped_hz, (unsigned long long)period, (unsigned long long)seq);
    fflush(stdout);

    static cmd_batch_t batch;
    for (;;) {
        uint64_t t0 = pc_mono_ns();
        seq++;
        batch.count = 0;

        float br = (float)((seq * 3u) % 256u) / 255.0f;
        float bg = (float)((seq * 5u) % 256u) / 255.0f;
        float bb = (float)((seq * 7u) % 256u) / 255.0f;

        batch_push(&batch, PC_GL_VIEWPORT, 4, 0, 0, W, H);
        batch_push(&batch, PC_GL_DISABLE, 1, PC_GL_SCISSOR_TEST_VAL, 0, 0, 0);
        batch_push(&batch, PC_GL_CLEAR_COLOR, 4, pc_gpu_f2u(br), pc_gpu_f2u(bg), pc_gpu_f2u(bb), pc_gpu_f2u(1.0f));
        batch_push(&batch, PC_GL_CLEAR, 1, PC_GL_COLOR_BUFFER_BIT_VAL, 0, 0, 0);

        batch_push(&batch, PC_GL_ENABLE, 1, PC_GL_SCISSOR_TEST_VAL, 0, 0, 0);
        /* 移动白色竖条 */
        uint32_t bar = (uint32_t)((seq * 8u) % W);
        uint32_t bw = (W - bar < 24u) ? (W - bar) : 24u;
        batch_push(&batch, PC_GL_CLEAR_COLOR, 4, pc_gpu_f2u(1.0f), pc_gpu_f2u(1.0f), pc_gpu_f2u(1.0f), pc_gpu_f2u(1.0f));
        batch_rect_top(&batch, H, bar, 0, bw, H);

        /* 大号帧序号与单调毫秒时间戳 */
        batch_number_top(&batch, H, seq, 40, 200, 16, 1.0f, 1.0f, 0.0f);
        batch_number_top(&batch, H, t0 / 1000000ull, 40, 500, 10, 0.0f, 1.0f, 0.0f);

        uint32_t cmd_bytes = batch.count * (uint32_t)sizeof(pc_gpu_cmd_t);
        if (gpu_send(fd, PC_GPU_CMDS, msg_seq++, batch.cmds, cmd_bytes) != 0) {
            printf("pc_gfxdemo: gles send cmds failed\n");
            break;
        }

        pc_gpu_frame_t pf;
        memset(&pf, 0, sizeof pf);
        pf.frame_seq = seq;
        pf.guest_mono_ns = pc_mono_ns();
        pf.width = W;
        pf.height = H;
        if (gpu_send(fd, PC_GPU_PRESENT, msg_seq++, &pf, sizeof pf) != 0) {
            printf("pc_gfxdemo: gles send present failed\n");
            break;
        }

        pc_gpu_frame_t ack;
        if (gpu_recv(fd, &rh, &ack, sizeof ack) != 0 || rh.type != PC_GPU_FRAME_DONE) {
            printf("pc_gfxdemo: gles frame_done failed\n");
            break;
        }

        if (seq % pace.clamped_hz == 0) {
            printf("pc_gfxdemo: frame seq=%llu (gles)\n", (unsigned long long)seq);
            fflush(stdout);
        }
        done++;
        if (frames > 0 && (long)done >= frames) break;
        if (end_ns > 0ull && pc_mono_ns() >= end_ns) break;
        next += period;
        uint64_t now = pc_mono_ns();
        if (now < next) pc_sleep_until_mono_ns(next);
        else if (now - next > period) next = now;
    }

    uint64_t elapsed_ns = pc_mono_ns() - start_ns;
    double avg_fps = elapsed_ns > 0ull ? ((double)done * 1000000000.0) / (double)elapsed_ns : 0.0;
    close(fd);
    printf("pc_gfxdemo: done backend=gles frames=%llu target_fps=%u clamped_fps=%u elapsed_ms=%.1f avg_fps=%.2f\n",
           (unsigned long long)done, pace.target_hz, pace.clamped_hz,
           (double)elapsed_ns / 1000000.0, avg_fps);
    return (frames > 0 && (long)done < frames) ? 1 : 0;
}
