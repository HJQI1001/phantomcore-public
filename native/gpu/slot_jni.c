/* PhantomCore M2-2: :gpu_slot 服务端 JNI（libphantom_gpuslot.so，§5.1 / §5.4）
 * 监听 files/run/gs/pc_gpu（Guest 侧 /dev/socket/pc_gpu）与 files/run/gpu_out.sock（主进程）。 */
#include <jni.h>
#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include "pc_common.h"
#include "slot_priv.h"

#define TAG "PC_GPU_SLOT"

typedef int (*pc_kq_start_fn)(const char *socket_path);
typedef void (*pc_kq_stop_fn)(void);
typedef int (*pc_vk_copy_fn)(uint64_t guest_boxed_image, void *dst_ahb, uint32_t width,
                             uint32_t height, int wait_release_fence_fd, int *out_acquire_fence_fd);
typedef void (*pc_vk_release_ahb_fn)(void *dst_ahb);

typedef struct slot_server {
    pthread_t th;
    _Atomic int stop;
    int wake_fd[2];
    int gpu_listen;
    int out_listen;
    int gpu_client;
    int out_client;
    uint32_t backend_id;
    uint64_t session_id;
    uint64_t last_seq;
    uint64_t frames_rendered;
    uint64_t frames_sent;
    uint64_t frames_dropped;
    uint64_t ahb_handles_sent;
    uint64_t max_acquire_wait_us;
    uint64_t max_render_us;
    uint64_t max_fence_wait_us;
    uint64_t max_send_us;
    uint32_t cur_slot;
    int has_cur_slot;
    int cur_slot_dirty;
    int cur_slot_dropped;
    char gpu_sock_path[256];
    char kumquat_sock_path[256];
    char out_sock_path[256];
    char stats_path[256];
    char pace_path[256];
    char host_caps_path[256];
    uint32_t max_supported_hz;
    int disable_high_refresh;
    pc_gpu_pace_t pace;
    /* OffscreenSink 状态与统计（M4-0a） */
    pc_gpu_sink_t sink;
    uint64_t sink_switches;
    uint64_t offscreen_frames_drained;
    uint64_t offscreen_frames_throttled;
    uint64_t last_offscreen_drain_ns;
    uint64_t last_sink_switch_ns;
    uint64_t last_display_restore_us;
    uint64_t max_display_restore_us;
    int pending_display_restore;
    pc_slot_gles_t gles;
    uint64_t last_stats_ns;
    /* Vulkan/gfxstream 进程内运行态 */
    void *gfx_dl;
    void *kq_dl;
    pc_kq_start_fn fn_kq_start;
    pc_kq_stop_fn fn_kq_stop;
    pc_vk_copy_fn fn_vk_copy;
    pc_vk_release_ahb_fn fn_vk_release_ahb;
    int vk_ready;
} slot_server_t;

static slot_server_t *g_srv;

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *reserved) {
    (void)vm;
    (void)reserved;
    pc_common_page_init();
    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur < 1024u) {
        rlim_t target = rl.rlim_max < 1024u ? rl.rlim_max : 1024u;
        if (target > rl.rlim_cur) {
            rl.rlim_cur = target;
            (void)setrlimit(RLIMIT_NOFILE, &rl);
        }
    }
    return JNI_VERSION_1_6;
}

static uint64_t now_mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void update_max_u64(uint64_t *dst, uint64_t v) {
    if (v > *dst) *dst = v;
}

static int verify_peer_uid(int fd) {
    struct ucred cr;
    socklen_t len = sizeof cr;
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &len) != 0) return 0;
    return cr.uid == getuid();
}

static int create_seq_listener(const char *path) {
    unlink(path);
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof sa.sun_path) {
        close(fd);
        return -1;
    }
    strncpy(sa.sun_path, path, sizeof sa.sun_path - 1);
    if (bind(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        __android_log_print(ANDROID_LOG_ERROR, TAG, "bind %s failed: %s", path, strerror(errno));
        close(fd);
        return -1;
    }
    chmod(path, 0600);
    if (listen(fd, 4) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int send_pkt(int fd, uint16_t type, uint32_t seq, int32_t status,
                    const void *payload, uint32_t len, int attach_fd) {
    pc_gpu_hdr_t h;
    memset(&h, 0, sizeof h);
    h.magic = PC_GPU_MAGIC;
    h.version = PC_GPU_VERSION;
    h.type = type;
    h.seq = seq;
    h.len = len;
    h.status = status;
    h.n_fds = attach_fd >= 0 ? 1u : 0u;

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
    char cbuf[CMSG_SPACE(sizeof(int))];
    if (attach_fd >= 0) {
        memset(cbuf, 0, sizeof cbuf);
        msg.msg_control = cbuf;
        msg.msg_controllen = sizeof cbuf;
        struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_RIGHTS;
        cm->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(cm), &attach_fd, sizeof(int));
    }
    ssize_t n = sendmsg(fd, &msg, MSG_NOSIGNAL);
    return n >= (ssize_t)sizeof h ? 0 : -1;
}

static ssize_t recv_pkt_flags(int fd, pc_gpu_hdr_t *h, void *buf, uint32_t cap, int *out_fd, int extra_flags) {
    if (out_fd) *out_fd = -1;
    struct iovec iov[2];
    iov[0].iov_base = h;
    iov[0].iov_len = sizeof *h;
    iov[1].iov_base = buf;
    iov[1].iov_len = cap;

    char cbuf[CMSG_SPACE(sizeof(int) * 2)];
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = iov;
    msg.msg_iovlen = 2;
    msg.msg_control = cbuf;
    msg.msg_controllen = sizeof cbuf;

    ssize_t n = recvmsg(fd, &msg, MSG_CMSG_CLOEXEC | extra_flags);
    if (n <= 0) return n;
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm; cm = CMSG_NXTHDR(&msg, cm)) {
        if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS && cm->cmsg_len >= CMSG_LEN(sizeof(int))) {
            int f = -1;
            memcpy(&f, CMSG_DATA(cm), sizeof(int));
            if (out_fd && *out_fd < 0) {
                *out_fd = f;
            } else if (f >= 0) {
                close(f);
            }
        }
    }
    return n;
}

static ssize_t recv_pkt(int fd, pc_gpu_hdr_t *h, void *buf, uint32_t cap, int *out_fd) {
    return recv_pkt_flags(fd, h, buf, cap, out_fd, 0);
}

/* 从宿主 JSON 文件中提取整数或布尔键值（简化只读解析） */
static int json_read_file(const char *path, char *buf, size_t cap) {
    if (!path || !buf || cap < 2u) return -1;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, cap - 1u);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = '\0';
    return 0;
}

static int json_parse_uint(const char *buf, const char *key, uint32_t *out) {
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *k = strstr(buf, pat);
    if (!k) return -1;
    const char *col = strchr(k + strlen(pat), ':');
    if (!col) return -1;
    col++;
    while (*col == ' ' || *col == '\t' || *col == '\n' || *col == '\r') col++;
    if (*col < '0' || *col > '9') return -1;
    *out = (uint32_t)strtoul(col, NULL, 10);
    return 0;
}

static int json_parse_bool(const char *buf, const char *key, int *out) {
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *k = strstr(buf, pat);
    if (!k) return -1;
    const char *col = strchr(k + strlen(pat), ':');
    if (!col) return -1;
    col++;
    while (*col == ' ' || *col == '\t' || *col == '\n' || *col == '\r') col++;
    if (strncmp(col, "true", 4) == 0 || *col == '1') { *out = 1; return 0; }
    if (strncmp(col, "false", 5) == 0 || *col == '0') { *out = 0; return 0; }
    return -1;
}

/* 读取宿主 Display.Mode 上限与怪癖表 disable_high_refresh 标志 */
static void load_host_pace_caps(slot_server_t *s) {
    char buf[8192];
    uint32_t max_hz = s->max_supported_hz >= PC_GPU_PACE_MIN_HZ ? s->max_supported_hz : PC_GPU_PACE_SAFE_MAX_HZ;
    int disable_hr = 0;
    if (json_read_file(s->pace_path, buf, sizeof buf) == 0) {
        uint32_t v = 0;
        int d = 0;
        if (json_parse_uint(buf, "max_supported_hz", &v) == 0 && v >= PC_GPU_PACE_MIN_HZ) {
            max_hz = v;
        }
        if (json_parse_bool(buf, "disable_high_refresh", &d) == 0 && d) {
            disable_hr = 1;
        }
    }
    if (json_read_file(s->host_caps_path, buf, sizeof buf) == 0) {
        int d = 0;
        if (json_parse_bool(buf, "disable_high_refresh", &d) == 0 && d) {
            disable_hr = 1;
        }
    }
    if (max_hz > PC_GPU_PACE_MAX_HZ) max_hz = PC_GPU_PACE_MAX_HZ;
    s->max_supported_hz = max_hz;
    s->disable_high_refresh = disable_hr;
}

/* 原子写入诊断统计 files/diag/gpu_slot_stats.json */
static void write_stats(slot_server_t *s, int force) {
    uint64_t t = now_mono_ns();
    if (!force && t - s->last_stats_ns < 500000000ull) return;
    s->last_stats_ns = t;
    char tmp[280];
    snprintf(tmp, sizeof tmp, "%s.tmp", s->stats_path);
    FILE *fp = fopen(tmp, "we");
    if (!fp) return;
    fprintf(fp,
            "{\n"
            "  \"session_id\": %llu,\n"
            "  \"backend\": \"%s\",\n"
            "  \"renderer\": \"%s\",\n"
            "  \"software_renderer\": %s,\n"
            "  \"has_native_fence\": %s,\n"
            "  \"max_supported_hz\": %u,\n"
            "  \"disable_high_refresh\": %s,\n"
            "  \"pace_target_hz\": %u,\n"
            "  \"pace_clamped_hz\": %u,\n"
            "  \"pace_interval_ns\": %llu,\n"
            "  \"frames_rendered\": %llu,\n"
            "  \"frames_sent\": %llu,\n"
            "  \"frames_dropped\": %llu,\n"
            "  \"ahb_handles_sent\": %llu,\n"
            "  \"max_acquire_wait_us\": %llu,\n"
            "  \"max_render_us\": %llu,\n"
            "  \"max_fence_wait_us\": %llu,\n"
            "  \"max_send_us\": %llu,\n"
            "  \"sink_mode\": \"%s\",\n"
            "  \"sink_max_bg_hz\": %u,\n"
            "  \"sink_session_id\": %u,\n"
            "  \"sink_switches\": %llu,\n"
            "  \"offscreen_frames_drained\": %llu,\n"
            "  \"offscreen_frames_throttled\": %llu,\n"
            "  \"last_display_restore_us\": %llu,\n"
            "  \"max_display_restore_us\": %llu,\n"
            "  \"last_seq\": %llu\n"
            "}\n",
            (unsigned long long)s->session_id,
            s->backend_id == PC_GPU_BE_VK ? "vk" : "gles",
            s->gles.renderer,
            s->gles.software_renderer ? "true" : "false",
            s->gles.has_native_fence ? "true" : "false",
            s->max_supported_hz,
            s->disable_high_refresh ? "true" : "false",
            s->pace.target_hz,
            s->pace.clamped_hz,
            (unsigned long long)s->pace.interval_ns,
            (unsigned long long)s->frames_rendered,
            (unsigned long long)s->frames_sent,
            (unsigned long long)s->frames_dropped,
            (unsigned long long)s->ahb_handles_sent,
            (unsigned long long)s->max_acquire_wait_us,
            (unsigned long long)s->max_render_us,
            (unsigned long long)s->max_fence_wait_us,
            (unsigned long long)s->max_send_us,
            s->sink.mode == PC_SINK_OFFSCREEN ? "offscreen" : "display",
            s->sink.max_bg_hz,
            s->sink.session_id,
            (unsigned long long)s->sink_switches,
            (unsigned long long)s->offscreen_frames_drained,
            (unsigned long long)s->offscreen_frames_throttled,
            (unsigned long long)s->last_display_restore_us,
            (unsigned long long)s->max_display_restore_us,
            (unsigned long long)s->last_seq);
    fclose(fp);
    rename(tmp, s->stats_path);
}

static void ep_add(int ep, int fd) {
    struct epoll_event ev;
    ev.events = EPOLLIN | EPOLLRDHUP;
    ev.data.fd = fd;
    epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev);
}

static void close_gpu_client(slot_server_t *s, int ep) {
    if (s->gpu_client >= 0) {
        epoll_ctl(ep, EPOLL_CTL_DEL, s->gpu_client, NULL);
        close(s->gpu_client);
        s->gpu_client = -1;
        write_stats(s, 1);
    }
    s->has_cur_slot = 0;
    s->cur_slot_dirty = 0;
    s->cur_slot_dropped = 0;
}

/* 原地归还在途槽（保留已发句柄标记，供 out_client 在线切入 OFFSCREEN） */
static void release_inflight_keep_sent(slot_server_t *s) {
    for (uint32_t i = 0; i < PC_GPU_SLOTS; i++) {
        pc_ahb_slot_t *sl = &s->gles.slots[i];
        sl->in_flight = 0;
        if (sl->release_fence >= 0) {
            close(sl->release_fence);
            sl->release_fence = -1;
        }
    }
    s->has_cur_slot = 0;
    s->cur_slot_dirty = 0;
    s->cur_slot_dropped = 0;
}

/* 统一应用离屏槽模式切换并记录统计时间戳 */
static void apply_sink_mode(slot_server_t *s, const pc_gpu_sink_t *req) {
    pc_gpu_sink_t next = pc_gpu_normalize_sink(req->mode, req->max_bg_hz, req->session_id);
    int mode_changed = (next.mode != s->sink.mode);
    int param_changed = (next.max_bg_hz != s->sink.max_bg_hz || next.session_id != s->sink.session_id);
    if (!mode_changed && !param_changed) return;
    uint64_t now = now_mono_ns();
    if (mode_changed) {
        s->sink_switches++;
        s->last_sink_switch_ns = now;
        s->last_offscreen_drain_ns = 0;
        if (next.mode == PC_SINK_OFFSCREEN) {
            release_inflight_keep_sent(s);
            s->pending_display_restore = 0;
        } else {
            /* 仅在活跃帧流从 OFFSCREEN 切回 DISPLAY 时计时，排除冷启首帧前空闲等待 */
            s->pending_display_restore = (s->last_seq > 0 && s->gpu_client >= 0) ? 1 : 0;
        }
    }
    s->sink = next;
    write_stats(s, 1);
    __android_log_print(ANDROID_LOG_INFO, TAG,
                        "sink mode=%s bg_hz=%u sid=%u switches=%llu",
                        next.mode == PC_SINK_OFFSCREEN ? "offscreen" : "display",
                        next.max_bg_hz, next.session_id,
                        (unsigned long long)s->sink_switches);
}

static void close_out_client(slot_server_t *s, int ep) {
    if (s->out_client >= 0) {
        epoll_ctl(ep, EPOLL_CTL_DEL, s->out_client, NULL);
        close(s->out_client);
        s->out_client = -1;
    }
    /* 主进程断开时归还在途槽并自动切换至 OFFSCREEN 排空模式 */
    slot_ahb_reset_inflight(&s->gles);
    s->has_cur_slot = 0;
    s->cur_slot_dirty = 0;
    s->cur_slot_dropped = 0;
    if (s->sink.mode != PC_SINK_OFFSCREEN) {
        pc_gpu_sink_t off = pc_gpu_normalize_sink(PC_SINK_OFFSCREEN, s->sink.max_bg_hz, s->sink.session_id);
        apply_sink_mode(s, &off);
    }
}

static int handle_out_packet_flags(slot_server_t *s, int ep, uint8_t *buf, uint32_t cap, int extra_flags);

/* 非阻塞排空 out_client 上待处理的槽位归还与模式切换报文（使用独立小缓冲，不覆盖 Guest 负载） */
static void drain_out_packets(slot_server_t *s, int ep) {
    uint8_t out_buf[256];
    for (int i = 0; i < 16 && s->out_client >= 0; i++) {
        if (handle_out_packet_flags(s, ep, out_buf, (uint32_t)sizeof out_buf, MSG_DONTWAIT) <= 0) {
            break;
        }
    }
}

/* 获取空闲 AHB 槽：先排空归还报文，仍无空槽时有界等待最多 25ms，降低高刷连续丢帧 */
static int acquire_slot_with_wait(slot_server_t *s, int ep, uint32_t *out_slot, int use_gpu_fence_wait) {
    uint64_t t_start = now_mono_ns();
    uint64_t fence_wait_us = 0;
    drain_out_packets(s, ep);
    if (s->out_client < 0 || s->sink.mode == PC_SINK_OFFSCREEN) {
        update_max_u64(&s->max_acquire_wait_us, (now_mono_ns() - t_start) / 1000ull);
        return -1;
    }
    if (slot_ahb_acquire_free(&s->gles, out_slot, use_gpu_fence_wait, &fence_wait_us) == 0) {
        update_max_u64(&s->max_fence_wait_us, fence_wait_us);
        update_max_u64(&s->max_acquire_wait_us, (now_mono_ns() - t_start) / 1000ull);
        return 0;
    }
    uint64_t deadline = t_start + 25000000ull;
    while (!atomic_load(&s->stop) && s->out_client >= 0 && s->sink.mode == PC_SINK_DISPLAY) {
        uint64_t now = now_mono_ns();
        if (now >= deadline) break;
        int rem_ms = (int)((deadline - now + 999999ull) / 1000000ull);
        if (rem_ms > 5) rem_ms = 5;
        struct pollfd pfds[2] = {
            { .fd = s->out_client, .events = POLLIN, .revents = 0 },
            { .fd = s->wake_fd[0], .events = POLLIN, .revents = 0 }
        };
        int pr = poll(pfds, 2, rem_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr > 0 && (pfds[1].revents & POLLIN)) break;
        if (pr > 0 && (pfds[0].revents & (POLLHUP | POLLERR | POLLRDHUP))) {
            close_out_client(s, ep);
            break;
        }
        if (pr > 0 && (pfds[0].revents & POLLIN)) {
            drain_out_packets(s, ep);
        }
        if (s->out_client < 0 || s->sink.mode == PC_SINK_OFFSCREEN) break;
        if (slot_ahb_acquire_free(&s->gles, out_slot, use_gpu_fence_wait, &fence_wait_us) == 0) {
            update_max_u64(&s->max_fence_wait_us, fence_wait_us);
            update_max_u64(&s->max_acquire_wait_us, (now_mono_ns() - t_start) / 1000ull);
            return 0;
        }
    }
    update_max_u64(&s->max_acquire_wait_us, (now_mono_ns() - t_start) / 1000ull);
    return -1;
}

static int ensure_render_slot(slot_server_t *s, int ep) {
    if (s->has_cur_slot) return 0;
    uint32_t idx = 0;
    if (acquire_slot_with_wait(s, ep, &idx, 1) != 0) return -1;
    s->cur_slot = idx;
    s->has_cur_slot = 1;
    s->cur_slot_dirty = 0;
    return 0;
}

static void handle_gpu_packet(slot_server_t *s, int ep, uint8_t *buf, uint32_t cap) {
    pc_gpu_hdr_t h;
    int rfd = -1;
    ssize_t n = recv_pkt(s->gpu_client, &h, buf, cap, &rfd);
    if (rfd >= 0) close(rfd);
    if (n <= 0) {
        close_gpu_client(s, ep);
        return;
    }
    if ((size_t)n < sizeof h || pc_gpu_validate_hdr(&h) != 0 || (size_t)n != sizeof h + h.len) {
        (void)send_pkt(s->gpu_client, PC_GPU_ERROR, h.seq, -1, NULL, 0, -1);
        close_gpu_client(s, ep);
        return;
    }

    switch (h.type) {
    case PC_GPU_HELLO: {
        pc_gpu_backend_info_t info;
        memset(&info, 0, sizeof info);
        info.backend_id = s->backend_id;
        info.width = PC_SLOT_W;
        info.height = PC_SLOT_H;
        info.slots = PC_GPU_SLOTS;
        info.start_seq = s->last_seq;
        (void)send_pkt(s->gpu_client, PC_GPU_BACKEND, h.seq, 0, &info, sizeof info, -1);
        break;
    }
    case PC_GPU_SET_PACE: {
        if (h.len != sizeof(pc_gpu_pace_t)) {
            (void)send_pkt(s->gpu_client, PC_GPU_ERROR, h.seq, -7, NULL, 0, -1);
            close_gpu_client(s, ep);
            return;
        }
        pc_gpu_pace_t req;
        memcpy(&req, buf, sizeof req);
        load_host_pace_caps(s);
        pc_gpu_pace_t res = pc_gpu_clamp_pace(req.target_hz, s->max_supported_hz, s->disable_high_refresh);
        s->pace = res;
        (void)send_pkt(s->gpu_client, PC_GPU_SET_PACE, h.seq, 0, &res, sizeof res, -1);
        if (s->out_client >= 0) {
            (void)send_pkt(s->out_client, PC_OUT_PACE, h.seq, 0, &res, sizeof res, -1);
        }
        write_stats(s, 1);
        __android_log_print(ANDROID_LOG_INFO, TAG,
                            "pace req=%u clamped=%u max=%u disable_hr=%d interval_ns=%llu",
                            res.target_hz, res.clamped_hz, s->max_supported_hz,
                            s->disable_high_refresh, (unsigned long long)res.interval_ns);
        break;
    }
    case PC_GPU_SET_SINK: {
        if (h.len != sizeof(pc_gpu_sink_t)) {
            (void)send_pkt(s->gpu_client, PC_GPU_ERROR, h.seq, -8, NULL, 0, -1);
            close_gpu_client(s, ep);
            return;
        }
        pc_gpu_sink_t req;
        memcpy(&req, buf, sizeof req);
        if (pc_gpu_validate_sink(&req) != 0) {
            (void)send_pkt(s->gpu_client, PC_GPU_ERROR, h.seq, -8, NULL, 0, -1);
            close_gpu_client(s, ep);
            return;
        }
        apply_sink_mode(s, &req);
        (void)send_pkt(s->gpu_client, PC_GPU_SET_SINK, h.seq, 0, &s->sink, sizeof s->sink, -1);
        if (s->out_client >= 0) {
            (void)send_pkt(s->out_client, PC_OUT_SINK, h.seq, 0, &s->sink, sizeof s->sink, -1);
        }
        break;
    }
    case PC_GPU_CMDS: {
        if (h.len == 0 || (h.len % sizeof(pc_gpu_cmd_t)) != 0) {
            (void)send_pkt(s->gpu_client, PC_GPU_ERROR, h.seq, -2, NULL, 0, -1);
            close_gpu_client(s, ep);
            return;
        }
        drain_out_packets(s, ep);
        uint32_t cnt = h.len / (uint32_t)sizeof(pc_gpu_cmd_t);
        const pc_gpu_cmd_t *cmds = (const pc_gpu_cmd_t *)(void *)buf;
        if (s->sink.mode == PC_SINK_OFFSCREEN || s->out_client < 0) {
            uint64_t interval_ns = pc_gpu_sink_bg_interval_ns(&s->sink);
            if (interval_ns == 0ull) interval_ns = 1000000000ull;
            uint64_t now = now_mono_ns();
            if (s->last_offscreen_drain_ns != 0ull && (now - s->last_offscreen_drain_ns) < interval_ns) {
                /* 后台节流窗内仅校验指令合法性，跳过实际 GPU 绘制降低能耗 */
                for (uint32_t i = 0; i < cnt; i++) {
                    if (pc_gpu_validate_cmd(&cmds[i]) != 0) {
                        (void)send_pkt(s->gpu_client, PC_GPU_ERROR, h.seq, -10, NULL, 0, -1);
                        close_gpu_client(s, ep);
                        return;
                    }
                }
                s->cur_slot_dirty = 0;
                s->cur_slot_dropped = 0;
                break;
            }
            if (!s->has_cur_slot) {
                uint32_t idx = 0;
                if (slot_ahb_acquire_free(&s->gles, &idx, 1, NULL) != 0) {
                    s->cur_slot_dirty = 0;
                    s->cur_slot_dropped = 0;
                    break;
                }
                s->cur_slot = idx;
                s->has_cur_slot = 1;
                s->cur_slot_dirty = 0;
            }
        } else if (ensure_render_slot(s, ep) != 0) {
            if (s->sink.mode == PC_SINK_OFFSCREEN || s->out_client < 0) {
                s->cur_slot_dirty = 0;
                s->cur_slot_dropped = 0;
                break;
            }
            /* 无空闲槽时丢弃本批渲染并标记，避免后续 PRESENT 重复计数 */
            s->frames_dropped++;
            s->cur_slot_dropped = 1;
            break;
        }
        uint64_t t_ren = now_mono_ns();
        int rc = slot_gles_exec_cmds(&s->gles, s->cur_slot, cmds, cnt);
        update_max_u64(&s->max_render_us, (now_mono_ns() - t_ren) / 1000ull);
        if (rc != 0) {
            (void)send_pkt(s->gpu_client, PC_GPU_ERROR, h.seq, rc, NULL, 0, -1);
            close_gpu_client(s, ep);
            return;
        }
        s->cur_slot_dirty = 1;
        s->cur_slot_dropped = 0;
        break;
    }
    case PC_GPU_PRESENT: {
        if (h.len != sizeof(pc_gpu_frame_t)) {
            (void)send_pkt(s->gpu_client, PC_GPU_ERROR, h.seq, -3, NULL, 0, -1);
            close_gpu_client(s, ep);
            return;
        }
        drain_out_packets(s, ep);
        pc_gpu_frame_t req;
        memcpy(&req, buf, sizeof req);
        if (req.frame_seq <= s->last_seq) req.frame_seq = s->last_seq + 1u;
        s->last_seq = req.frame_seq;

        if (s->sink.mode == PC_SINK_OFFSCREEN || s->out_client < 0) {
            uint64_t interval_ns = pc_gpu_sink_bg_interval_ns(&s->sink);
            if (interval_ns == 0ull) interval_ns = 1000000000ull;
            uint64_t now = now_mono_ns();
            if (s->last_offscreen_drain_ns == 0ull || (now - s->last_offscreen_drain_ns) >= interval_ns) {
                /* 到达后台节流周期：向离屏 AHB 排空 1 帧并立即回收 fence */
                if (s->has_cur_slot && s->cur_slot_dirty) {
                    int fence_fd = -1;
                    uint32_t crc = 0;
                    if (slot_gles_present(&s->gles, s->cur_slot, 0, &fence_fd, &crc) == 0) {
                        if (fence_fd >= 0) close(fence_fd);
                    }
                }
                s->last_offscreen_drain_ns = now;
                s->offscreen_frames_drained++;
                s->frames_rendered++;
            } else {
                s->offscreen_frames_throttled++;
            }
            s->has_cur_slot = 0;
            s->cur_slot_dirty = 0;
            s->cur_slot_dropped = 0;
            (void)send_pkt(s->gpu_client, PC_GPU_FRAME_DONE, h.seq, 0, &req, sizeof req, -1);
            write_stats(s, 0);
            break;
        }

        if (!s->cur_slot_dirty || !s->has_cur_slot) {
            if (!s->cur_slot_dropped) s->frames_dropped++;
            s->cur_slot_dropped = 0;
            s->has_cur_slot = 0;
            s->cur_slot_dirty = 0;
            (void)send_pkt(s->gpu_client, PC_GPU_FRAME_DONE, h.seq, 0, &req, sizeof req, -1);
            write_stats(s, 0);
            break;
        }

        uint32_t crc_stride = s->pace.clamped_hz >= PC_GPU_PACE_MIN_HZ ? s->pace.clamped_hz : PC_GPU_PACE_MIN_HZ;
        int sample = (s->frames_rendered % crc_stride == 0u) ? 1 : 0;
        int fence_fd = -1;
        uint32_t crc = 0;
        uint64_t t_pres = now_mono_ns();
        int pres_rc = slot_gles_present(&s->gles, s->cur_slot, sample, &fence_fd, &crc);
        update_max_u64(&s->max_render_us, (now_mono_ns() - t_pres) / 1000ull);
        if (pres_rc != 0) {
            s->frames_dropped++;
            s->cur_slot_dropped = 0;
            s->has_cur_slot = 0;
            s->cur_slot_dirty = 0;
            (void)send_pkt(s->gpu_client, PC_GPU_FRAME_DONE, h.seq, -4, &req, sizeof req, -1);
            break;
        }

        pc_gpu_out_frame_t out;
        memset(&out, 0, sizeof out);
        out.frame.frame_seq = req.frame_seq;
        out.frame.guest_mono_ns = req.guest_mono_ns;
        out.frame.slot = s->cur_slot;
        out.frame.width = PC_SLOT_W;
        out.frame.height = PC_SLOT_H;
        out.frame.crc32 = crc;
        out.session_id = s->session_id;
        out.reserved = s->backend_id;
        int need_ahb = !s->gles.slots[s->cur_slot].sent_to_out;
        if (need_ahb) out.flags |= PC_OUT_FLAG_HAS_AHB;
        if (fence_fd >= 0) out.flags |= PC_OUT_FLAG_HAS_FENCE;

        uint64_t t_send = now_mono_ns();
        int sr = send_pkt(s->out_client, PC_OUT_FRAME, h.seq, 0, &out, sizeof out, fence_fd);
        if (fence_fd >= 0) close(fence_fd);
        if (sr != 0) {
            update_max_u64(&s->max_send_us, (now_mono_ns() - t_send) / 1000ull);
            s->frames_dropped++;
            close_out_client(s, ep);
        } else {
            if (need_ahb) {
                if (slot_ahb_send_handle(&s->gles, s->cur_slot, s->out_client) != 0) {
                    update_max_u64(&s->max_send_us, (now_mono_ns() - t_send) / 1000ull);
                    s->frames_dropped++;
                    close_out_client(s, ep);
                } else {
                    update_max_u64(&s->max_send_us, (now_mono_ns() - t_send) / 1000ull);
                    s->gles.slots[s->cur_slot].sent_to_out = 1;
                    s->ahb_handles_sent++;
                    s->gles.slots[s->cur_slot].in_flight = 1;
                    s->gles.slots[s->cur_slot].frame_seq = req.frame_seq;
                    s->frames_sent++;
                }
            } else {
                update_max_u64(&s->max_send_us, (now_mono_ns() - t_send) / 1000ull);
                s->gles.slots[s->cur_slot].in_flight = 1;
                s->gles.slots[s->cur_slot].frame_seq = req.frame_seq;
                s->frames_sent++;
            }
            if (s->pending_display_restore) {
                uint64_t rus = (now_mono_ns() - s->last_sink_switch_ns) / 1000ull;
                s->last_display_restore_us = rus;
                if (rus > s->max_display_restore_us) s->max_display_restore_us = rus;
                s->pending_display_restore = 0;
                __android_log_print(ANDROID_LOG_INFO, TAG,
                                    "display_restore_us=%llu max_us=%llu seq=%llu",
                                    (unsigned long long)rus,
                                    (unsigned long long)s->max_display_restore_us,
                                    (unsigned long long)req.frame_seq);
                write_stats(s, 1);
            }
        }
        s->frames_rendered++;
        s->has_cur_slot = 0;
        s->cur_slot_dirty = 0;
        s->cur_slot_dropped = 0;
        (void)send_pkt(s->gpu_client, PC_GPU_FRAME_DONE, h.seq, 0, &req, sizeof req, -1);
        write_stats(s, 0);
        break;
    }
    case PC_GPU_VK_PRESENT: {
        if (s->backend_id != PC_GPU_BE_VK || !s->vk_ready || h.len != sizeof(pc_gpu_vk_present_t)) {
            (void)send_pkt(s->gpu_client, PC_GPU_ERROR, h.seq, -6, NULL, 0, -1);
            close_gpu_client(s, ep);
            return;
        }
        drain_out_packets(s, ep);
        pc_gpu_vk_present_t req;
        memcpy(&req, buf, sizeof req);
        if (req.frame.frame_seq <= s->last_seq) req.frame.frame_seq = s->last_seq + 1u;
        s->last_seq = req.frame.frame_seq;

        uint32_t slot_idx = 0;
        if (s->sink.mode == PC_SINK_OFFSCREEN || s->out_client < 0) {
            uint64_t interval_ns = pc_gpu_sink_bg_interval_ns(&s->sink);
            if (interval_ns == 0ull) interval_ns = 1000000000ull;
            uint64_t now = now_mono_ns();
            if (s->last_offscreen_drain_ns == 0ull || (now - s->last_offscreen_drain_ns) >= interval_ns) {
                if (slot_ahb_acquire_free(&s->gles, &slot_idx, 0, NULL) == 0) {
                    int fence_fd = -1;
                    if (s->fn_vk_copy(req.guest_vk_image, s->gles.slots[slot_idx].ahb,
                                      PC_SLOT_W, PC_SLOT_H, -1, &fence_fd) == 0) {
                        if (fence_fd >= 0) close(fence_fd);
                    } else if (fence_fd >= 0) {
                        close(fence_fd);
                    }
                }
                s->last_offscreen_drain_ns = now;
                s->offscreen_frames_drained++;
                s->frames_rendered++;
            } else {
                s->offscreen_frames_throttled++;
            }
            (void)send_pkt(s->gpu_client, PC_GPU_FRAME_DONE, h.seq, 0, &req.frame, sizeof req.frame, -1);
            write_stats(s, 0);
            break;
        }

        if (acquire_slot_with_wait(s, ep, &slot_idx, 0) != 0) {
            if (s->sink.mode != PC_SINK_OFFSCREEN && s->out_client >= 0) s->frames_dropped++;
            (void)send_pkt(s->gpu_client, PC_GPU_FRAME_DONE, h.seq, 0, &req.frame, sizeof req.frame, -1);
            write_stats(s, 0);
            break;
        }

        int fence_fd = -1;
        uint64_t t_vk = now_mono_ns();
        int rc = s->fn_vk_copy(req.guest_vk_image, s->gles.slots[slot_idx].ahb,
                               PC_SLOT_W, PC_SLOT_H, -1, &fence_fd);
        update_max_u64(&s->max_render_us, (now_mono_ns() - t_vk) / 1000ull);
        if (rc != 0) {
            __android_log_print(ANDROID_LOG_ERROR, TAG, "vk_copy failed rc=%d img=0x%llx",
                                rc, (unsigned long long)req.guest_vk_image);
            if (fence_fd >= 0) close(fence_fd);
            s->frames_dropped++;
            (void)send_pkt(s->gpu_client, PC_GPU_FRAME_DONE, h.seq, rc, &req.frame, sizeof req.frame, -1);
            write_stats(s, 0);
            break;
        }

        uint32_t crc = 0;
        uint32_t crc_stride = s->pace.clamped_hz >= PC_GPU_PACE_MIN_HZ ? s->pace.clamped_hz : PC_GPU_PACE_MIN_HZ;
        if ((s->frames_rendered % crc_stride) == 0u) {
            if (fence_fd >= 0) {
                struct pollfd fpfd = { .fd = fence_fd, .events = POLLIN, .revents = 0 };
                (void)poll(&fpfd, 1, 200);
            }
            if (slot_ahb_crc32(&s->gles, slot_idx, &crc) != 0) crc = 0;
        }

        pc_gpu_out_frame_t out;
        memset(&out, 0, sizeof out);
        out.frame.frame_seq = req.frame.frame_seq;
        out.frame.guest_mono_ns = req.frame.guest_mono_ns;
        out.frame.slot = slot_idx;
        out.frame.width = PC_SLOT_W;
        out.frame.height = PC_SLOT_H;
        out.frame.crc32 = crc;
        out.session_id = s->session_id;
        out.reserved = s->backend_id;
        int need_ahb = !s->gles.slots[slot_idx].sent_to_out;
        if (need_ahb) out.flags |= PC_OUT_FLAG_HAS_AHB;
        if (fence_fd >= 0) out.flags |= PC_OUT_FLAG_HAS_FENCE;

        uint64_t t_send = now_mono_ns();
        int sr = send_pkt(s->out_client, PC_OUT_FRAME, h.seq, 0, &out, sizeof out, fence_fd);
        if (fence_fd >= 0) close(fence_fd);
        if (sr != 0) {
            update_max_u64(&s->max_send_us, (now_mono_ns() - t_send) / 1000ull);
            s->frames_dropped++;
            close_out_client(s, ep);
        } else {
            if (need_ahb) {
                if (slot_ahb_send_handle(&s->gles, slot_idx, s->out_client) != 0) {
                    update_max_u64(&s->max_send_us, (now_mono_ns() - t_send) / 1000ull);
                    s->frames_dropped++;
                    close_out_client(s, ep);
                } else {
                    update_max_u64(&s->max_send_us, (now_mono_ns() - t_send) / 1000ull);
                    s->gles.slots[slot_idx].sent_to_out = 1;
                    s->ahb_handles_sent++;
                    s->gles.slots[slot_idx].in_flight = 1;
                    s->gles.slots[slot_idx].frame_seq = req.frame.frame_seq;
                    s->frames_sent++;
                }
            } else {
                update_max_u64(&s->max_send_us, (now_mono_ns() - t_send) / 1000ull);
                s->gles.slots[slot_idx].in_flight = 1;
                s->gles.slots[slot_idx].frame_seq = req.frame.frame_seq;
                s->frames_sent++;
            }
            if (s->pending_display_restore) {
                uint64_t rus = (now_mono_ns() - s->last_sink_switch_ns) / 1000ull;
                s->last_display_restore_us = rus;
                if (rus > s->max_display_restore_us) s->max_display_restore_us = rus;
                s->pending_display_restore = 0;
                __android_log_print(ANDROID_LOG_INFO, TAG,
                                    "display_restore_us=%llu max_us=%llu seq=%llu",
                                    (unsigned long long)rus,
                                    (unsigned long long)s->max_display_restore_us,
                                    (unsigned long long)req.frame.frame_seq);
                write_stats(s, 1);
            }
        }
        s->frames_rendered++;
        (void)send_pkt(s->gpu_client, PC_GPU_FRAME_DONE, h.seq, 0, &req.frame, sizeof req.frame, -1);
        write_stats(s, 0);
        break;
    }
    default:
        (void)send_pkt(s->gpu_client, PC_GPU_ERROR, h.seq, -5, NULL, 0, -1);
        close_gpu_client(s, ep);
        break;
    }
}

static int handle_out_packet_flags(slot_server_t *s, int ep, uint8_t *buf, uint32_t cap, int extra_flags) {
    pc_gpu_hdr_t h;
    int rfd = -1;
    ssize_t n = recv_pkt_flags(s->out_client, &h, buf, cap, &rfd, extra_flags);
    if (n < 0 && (extra_flags & MSG_DONTWAIT) && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
        if (rfd >= 0) close(rfd);
        return 0;
    }
    if (n <= 0) {
        if (rfd >= 0) close(rfd);
        close_out_client(s, ep);
        return -1;
    }
    if ((size_t)n < sizeof h || pc_gpu_validate_hdr(&h) != 0) {
        if (rfd >= 0) close(rfd);
        close_out_client(s, ep);
        return -1;
    }
    if (h.type == PC_OUT_RELEASE && h.len == sizeof(pc_gpu_out_release_t)) {
        pc_gpu_out_release_t rel;
        memcpy(&rel, buf, sizeof rel);
        if (rel.slot < PC_GPU_SLOTS) {
            pc_ahb_slot_t *sl = &s->gles.slots[rel.slot];
            if (sl->release_fence >= 0) close(sl->release_fence);
            sl->release_fence = rfd;
            sl->in_flight = 0;
            rfd = -1;
        }
    } else if (h.type == PC_OUT_SINK && h.len == sizeof(pc_gpu_sink_t)) {
        pc_gpu_sink_t req;
        memcpy(&req, buf, sizeof req);
        if (pc_gpu_validate_sink(&req) == 0) {
            apply_sink_mode(s, &req);
        }
    }
    if (rfd >= 0) close(rfd);
    return 1;
}

static void handle_out_packet(slot_server_t *s, int ep, uint8_t *buf, uint32_t cap) {
    (void)handle_out_packet_flags(s, ep, buf, cap, 0);
}

static int init_vk_backend(slot_server_t *s) {
    if (slot_ahb_init_pool_raw(&s->gles, PC_SLOT_W, PC_SLOT_H) != 0) {
        __android_log_print(ANDROID_LOG_ERROR, TAG, "slot_ahb_init_pool_raw failed");
        return -1;
    }
    s->gfx_dl = dlopen("libgfxstream_backend.so", RTLD_NOW | RTLD_GLOBAL);
    if (!s->gfx_dl) {
        __android_log_print(ANDROID_LOG_ERROR, TAG, "dlopen libgfxstream_backend.so failed: %s", dlerror());
        slot_ahb_destroy_pool(&s->gles);
        return -1;
    }
    s->fn_vk_copy = (pc_vk_copy_fn)dlsym(s->gfx_dl, "gfxstream_pc_copy_guest_image_to_ahb");
    s->fn_vk_release_ahb = (pc_vk_release_ahb_fn)dlsym(s->gfx_dl, "gfxstream_pc_release_ahb_cache");
    if (!s->fn_vk_copy || !s->fn_vk_release_ahb) {
        __android_log_print(ANDROID_LOG_ERROR, TAG, "missing gfxstream_pc_* symbols");
        dlclose(s->gfx_dl);
        s->gfx_dl = NULL;
        slot_ahb_destroy_pool(&s->gles);
        return -1;
    }
    s->kq_dl = dlopen("libphantom_kumquat.so", RTLD_NOW | RTLD_LOCAL);
    if (!s->kq_dl) {
        __android_log_print(ANDROID_LOG_ERROR, TAG, "dlopen libphantom_kumquat.so failed: %s", dlerror());
        dlclose(s->gfx_dl);
        s->gfx_dl = NULL;
        slot_ahb_destroy_pool(&s->gles);
        return -1;
    }
    s->fn_kq_start = (pc_kq_start_fn)dlsym(s->kq_dl, "pc_kumquat_start");
    s->fn_kq_stop = (pc_kq_stop_fn)dlsym(s->kq_dl, "pc_kumquat_stop");
    if (!s->fn_kq_start || !s->fn_kq_stop) {
        __android_log_print(ANDROID_LOG_ERROR, TAG, "missing pc_kumquat_* symbols");
        dlclose(s->kq_dl);
        s->kq_dl = NULL;
        dlclose(s->gfx_dl);
        s->gfx_dl = NULL;
        slot_ahb_destroy_pool(&s->gles);
        return -1;
    }
    int rc = s->fn_kq_start(s->kumquat_sock_path);
    if (rc != 0) {
        __android_log_print(ANDROID_LOG_ERROR, TAG, "pc_kumquat_start failed rc=%d path=%s",
                            rc, s->kumquat_sock_path);
        dlclose(s->kq_dl);
        s->kq_dl = NULL;
        dlclose(s->gfx_dl);
        s->gfx_dl = NULL;
        slot_ahb_destroy_pool(&s->gles);
        return -1;
    }
    chmod(s->kumquat_sock_path, 0600);
    s->gles.has_native_fence = 1;
    s->gles.software_renderer = 0;
    snprintf(s->gles.renderer, sizeof s->gles.renderer, "gfxstream-vulkan");
    s->vk_ready = 1;
    __android_log_print(ANDROID_LOG_INFO, TAG, "vk/kumquat ready at %s", s->kumquat_sock_path);
    return 0;
}

static void destroy_vk_backend(slot_server_t *s) {
    if (s->fn_vk_release_ahb) {
        for (uint32_t i = 0; i < PC_GPU_SLOTS; i++) {
            if (s->gles.slots[i].ahb) {
                s->fn_vk_release_ahb(s->gles.slots[i].ahb);
            }
        }
    }
    if (s->fn_kq_stop) {
        s->fn_kq_stop();
    }
    unlink(s->kumquat_sock_path);
    slot_ahb_destroy_pool(&s->gles);
    s->vk_ready = 0;
    s->fn_kq_start = NULL;
    s->fn_kq_stop = NULL;
    s->fn_vk_copy = NULL;
    s->fn_vk_release_ahb = NULL;
    if (s->kq_dl) {
        dlclose(s->kq_dl);
        s->kq_dl = NULL;
    }
    if (s->gfx_dl) {
        dlclose(s->gfx_dl);
        s->gfx_dl = NULL;
    }
}

static void *server_main(void *arg) {
    slot_server_t *s = (slot_server_t *)arg;
    if (s->backend_id == PC_GPU_BE_VK) {
        if (init_vk_backend(s) != 0) {
            write_stats(s, 1);
            return NULL;
        }
    } else {
        if (slot_gles_init(&s->gles, PC_SLOT_W, PC_SLOT_H) != 0) {
            __android_log_print(ANDROID_LOG_ERROR, TAG, "slot_gles_init failed");
            write_stats(s, 1);
            return NULL;
        }
    }
    write_stats(s, 1);

    int ep = epoll_create1(EPOLL_CLOEXEC);
    if (ep < 0) {
        if (s->backend_id == PC_GPU_BE_VK) destroy_vk_backend(s);
        else slot_gles_destroy(&s->gles);
        return NULL;
    }
    ep_add(ep, s->wake_fd[0]);
    ep_add(ep, s->gpu_listen);
    ep_add(ep, s->out_listen);

    const uint32_t buf_cap = 262144u;
    uint8_t *buf = malloc(buf_cap);
    if (!buf) {
        close(ep);
        if (s->backend_id == PC_GPU_BE_VK) destroy_vk_backend(s);
        else slot_gles_destroy(&s->gles);
        return NULL;
    }

    struct epoll_event evs[8];
    while (!atomic_load(&s->stop)) {
        int nf = epoll_wait(ep, evs, 8, 500);
        if (nf < 0) {
            if (errno == EINTR) continue;
            break;
        }
        /* 先处理唤醒、连接与 out_client 归还事件，再处理 gpu_client 渲染请求以减少无槽丢帧 */
        int cur_gpu = s->gpu_client;
        int cur_out = s->out_client;
        for (int i = 0; i < nf; i++) {
            int fd = evs[i].data.fd;
            if (fd == s->wake_fd[0]) {
                char tmp[16];
                while (read(fd, tmp, sizeof tmp) > 0) {}
                continue;
            }
            if (fd == s->gpu_listen) {
                int c = accept4(s->gpu_listen, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
                if (c < 0) continue;
                if (!verify_peer_uid(c)) {
                    close(c);
                    continue;
                }
                close_gpu_client(s, ep);
                s->gpu_client = c;
                ep_add(ep, c);
            } else if (fd == s->out_listen) {
                int c = accept4(s->out_listen, NULL, NULL, SOCK_CLOEXEC);
                if (c < 0) continue;
                if (!verify_peer_uid(c)) {
                    close(c);
                    continue;
                }
                close_out_client(s, ep);
                s->out_client = c;
                slot_ahb_reset_sent(&s->gles);
                ep_add(ep, c);
                if (s->pace.clamped_hz > 0u) {
                    (void)send_pkt(s->out_client, PC_OUT_PACE, 0, 0, &s->pace, sizeof s->pace, -1);
                }
            } else if (fd == cur_out && s->out_client == cur_out && cur_out >= 0) {
                if (evs[i].events & (EPOLLHUP | EPOLLERR | EPOLLRDHUP)) {
                    close_out_client(s, ep);
                } else {
                    handle_out_packet(s, ep, buf, buf_cap);
                }
            }
        }
        for (int i = 0; i < nf; i++) {
            int fd = evs[i].data.fd;
            if (fd == cur_gpu && s->gpu_client == cur_gpu && cur_gpu >= 0) {
                if (evs[i].events & (EPOLLHUP | EPOLLERR | EPOLLRDHUP)) {
                    close_gpu_client(s, ep);
                } else {
                    handle_gpu_packet(s, ep, buf, buf_cap);
                }
            }
        }
    }

    write_stats(s, 1);
    free(buf);
    close_gpu_client(s, ep);
    close_out_client(s, ep);
    close(ep);
    if (s->backend_id == PC_GPU_BE_VK) destroy_vk_backend(s);
    else slot_gles_destroy(&s->gles);
    return NULL;
}

JNIEXPORT jboolean JNICALL
Java_io_github_shtouq_phantomcore_GpuSlotService_nativeStart(
    JNIEnv *env, jclass cls, jstring jfilesDir, jstring jbackend, jlong sessionId) {
    (void)cls;
    if (g_srv) return JNI_TRUE;
    const char *files = jfilesDir ? (*env)->GetStringUTFChars(env, jfilesDir, NULL) : "";
    const char *be = jbackend ? (*env)->GetStringUTFChars(env, jbackend, NULL) : "gles";

    slot_server_t *s = calloc(1, sizeof *s);
    if (!s) {
        if (jfilesDir) (*env)->ReleaseStringUTFChars(env, jfilesDir, files);
        if (jbackend) (*env)->ReleaseStringUTFChars(env, jbackend, be);
        return JNI_FALSE;
    }
    s->gpu_listen = -1;
    s->out_listen = -1;
    s->gpu_client = -1;
    s->out_client = -1;
    s->wake_fd[0] = -1;
    s->wake_fd[1] = -1;
    s->backend_id = strcmp(be, "vk") == 0 ? PC_GPU_BE_VK : PC_GPU_BE_GLES;
    s->session_id = (uint64_t)sessionId;

    char gs_dir[256], diag_dir[256];
    snprintf(gs_dir, sizeof gs_dir, "%s/run/gs", files);
    snprintf(diag_dir, sizeof diag_dir, "%s/diag", files);
    mkdir(gs_dir, 0700);
    mkdir(diag_dir, 0700);
    snprintf(s->gpu_sock_path, sizeof s->gpu_sock_path, "%s/run/gs/" PC_POLY_SOCK_GPU, files);
    snprintf(s->kumquat_sock_path, sizeof s->kumquat_sock_path, "%s/run/gs/kumquat-gpu-0", files);
    snprintf(s->out_sock_path, sizeof s->out_sock_path, "%s/run/" PC_POLY_SOCK_GPU_OUT, files);
    snprintf(s->stats_path, sizeof s->stats_path, "%s/diag/gpu_slot_stats.json", files);
    snprintf(s->pace_path, sizeof s->pace_path, "%s/run/display_pace.json", files);
    snprintf(s->host_caps_path, sizeof s->host_caps_path, "%s/diag/host_caps.json", files);
    s->max_supported_hz = PC_GPU_PACE_SAFE_MAX_HZ;
    s->disable_high_refresh = 0;
    s->pace = pc_gpu_clamp_pace(PC_GPU_PACE_DEFAULT_HZ, PC_GPU_PACE_SAFE_MAX_HZ, 0);
    load_host_pace_caps(s);
    s->pace = pc_gpu_clamp_pace(PC_GPU_PACE_DEFAULT_HZ, s->max_supported_hz, s->disable_high_refresh);
    s->sink = pc_gpu_normalize_sink(PC_SINK_OFFSCREEN, PC_GPU_SINK_DEFAULT_BG_HZ, 0u);

    if (jfilesDir) (*env)->ReleaseStringUTFChars(env, jfilesDir, files);
    if (jbackend) (*env)->ReleaseStringUTFChars(env, jbackend, be);

    if (pipe2(s->wake_fd, O_NONBLOCK | O_CLOEXEC) != 0) {
        free(s);
        return JNI_FALSE;
    }
    s->gpu_listen = create_seq_listener(s->gpu_sock_path);
    s->out_listen = create_seq_listener(s->out_sock_path);
    if (s->gpu_listen < 0 || s->out_listen < 0) {
        if (s->gpu_listen >= 0) close(s->gpu_listen);
        if (s->out_listen >= 0) close(s->out_listen);
        close(s->wake_fd[0]);
        close(s->wake_fd[1]);
        free(s);
        return JNI_FALSE;
    }

    g_srv = s;
    if (pthread_create(&s->th, NULL, server_main, s) != 0) {
        close(s->gpu_listen);
        close(s->out_listen);
        close(s->wake_fd[0]);
        close(s->wake_fd[1]);
        g_srv = NULL;
        free(s);
        return JNI_FALSE;
    }
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_io_github_shtouq_phantomcore_GpuSlotService_nativeStop(JNIEnv *env, jclass cls) {
    (void)env;
    (void)cls;
    slot_server_t *s = g_srv;
    if (!s) return;
    g_srv = NULL;
    atomic_store(&s->stop, 1);
    char b = 1;
    (void)write(s->wake_fd[1], &b, 1);
    pthread_join(s->th, NULL);
    unlink(s->gpu_sock_path);
    unlink(s->out_sock_path);
    close(s->gpu_listen);
    close(s->out_listen);
    close(s->wake_fd[0]);
    close(s->wake_fd[1]);
    free(s);
}
