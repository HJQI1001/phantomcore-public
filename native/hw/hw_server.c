/* PhantomCore M2-3: :hw_bridge 服务端 JNI 与 Unix socket 多路分发（libphantom_hw.so，§6.1 / §6.6） */
#include <jni.h>
#include <android/log.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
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
#include "hw_priv.h"

#define TAG "PC_HW_SRV"

static pc_hw_server_t *g_srv;
static JavaVM *g_jvm;

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *reserved) {
    (void)reserved;
    g_jvm = vm;
    pc_common_page_init();
    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur < rl.rlim_max) {
        rl.rlim_cur = rl.rlim_max;
        (void)setrlimit(RLIMIT_NOFILE, &rl);
    }
    return JNI_VERSION_1_6;
}

JNIEnv *hw_attach_env(int *out_detached) {
    if (out_detached) *out_detached = 0;
    if (!g_jvm) return NULL;
    JNIEnv *env = NULL;
    jint r = (*g_jvm)->GetEnv(g_jvm, (void **)&env, JNI_VERSION_1_6);
    if (r == JNI_OK) return env;
    if (r == JNI_EDETACHED && (*g_jvm)->AttachCurrentThread(g_jvm, &env, NULL) == 0) {
        if (out_detached) *out_detached = 1;
        return env;
    }
    return NULL;
}

void hw_detach_env(int detached) {
    if (detached && g_jvm) {
        (void)(*g_jvm)->DetachCurrentThread(g_jvm);
    }
}

uint64_t hw_mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

uint64_t hw_count_open_fds(void) {
    DIR *d = opendir("/proc/self/fd");
    if (!d) return 0;
    uint64_t n = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        n++;
    }
    closedir(d);
    /* 排除 opendir 本身打开的目录 fd */
    return n > 0 ? n - 1 : 0;
}

static int verify_peer_uid(int fd) {
    struct ucred cr;
    socklen_t len = sizeof cr;
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &len) != 0) return 0;
    return cr.uid == getuid();
}

static int create_listener(const char *path) {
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
    if (listen(fd, (int)PC_HW_MAX_CONNS) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int hw_send_msg(int fd, uint16_t channel, uint16_t type, uint32_t seq, int32_t status,
                const void *payload, uint32_t len, const int *fds, uint32_t nfds) {
    if (nfds > PC_HW_MAX_FDS || len > PC_HW_MAX_MSG) return PC_HW_E_SIZE;
    pc_hw_hdr_t h;
    memset(&h, 0, sizeof h);
    h.magic = PC_HW_MAGIC;
    h.version = PC_HW_VERSION;
    h.type = type;
    h.channel = channel;
    h.n_fds = (uint16_t)nfds;
    h.seq = seq;
    h.len = len;
    h.status = status;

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
    char cbuf[CMSG_SPACE(sizeof(int) * PC_HW_MAX_FDS)];
    if (nfds > 0 && fds) {
        memset(cbuf, 0, sizeof cbuf);
        msg.msg_control = cbuf;
        msg.msg_controllen = CMSG_SPACE(sizeof(int) * nfds);
        struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_RIGHTS;
        cm->cmsg_len = CMSG_LEN(sizeof(int) * nfds);
        memcpy(CMSG_DATA(cm), fds, sizeof(int) * nfds);
    }
    ssize_t n = sendmsg(fd, &msg, MSG_NOSIGNAL);
    return n >= (ssize_t)sizeof h ? 0 : PC_HW_E_PEER_GONE;
}

ssize_t hw_recv_msg(int fd, pc_hw_hdr_t *h, void *buf, uint32_t cap,
                    int *fds, uint32_t max_fds, uint32_t *out_nfds) {
    if (out_nfds) *out_nfds = 0;
    struct iovec iov[2];
    iov[0].iov_base = h;
    iov[0].iov_len = sizeof *h;
    iov[1].iov_base = buf;
    iov[1].iov_len = cap;

    char cbuf[CMSG_SPACE(sizeof(int) * (PC_HW_MAX_FDS + 1))];
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = iov;
    msg.msg_iovlen = 2;
    msg.msg_control = cbuf;
    msg.msg_controllen = sizeof cbuf;

    ssize_t n = recvmsg(fd, &msg, MSG_CMSG_CLOEXEC);
    if (n <= 0) return n;

    int rx_fds[PC_HW_MAX_FDS + 2];
    uint32_t rx_n = 0;
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm; cm = CMSG_NXTHDR(&msg, cm)) {
        if (cm->cmsg_level != SOL_SOCKET || cm->cmsg_type != SCM_RIGHTS) continue;
        size_t data_len = cm->cmsg_len >= CMSG_LEN(0) ? cm->cmsg_len - CMSG_LEN(0) : 0;
        size_t cnt = data_len / sizeof(int);
        const int *p = (const int *)(const void *)CMSG_DATA(cm);
        for (size_t i = 0; i < cnt; i++) {
            if (rx_n < (PC_HW_MAX_FDS + 2)) {
                rx_fds[rx_n++] = p[i];
            } else if (p[i] >= 0) {
                close(p[i]);
            }
        }
    }

    int bad = 0;
    if ((msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) != 0) bad = 1;
    if ((size_t)n < sizeof *h || pc_hw_validate_hdr(h) != PC_HW_OK) bad = 1;
    if (!bad && ((size_t)n != sizeof *h + h->len || rx_n != h->n_fds || rx_n > max_fds)) bad = 1;

    if (bad) {
        for (uint32_t i = 0; i < rx_n; i++) {
            if (rx_fds[i] >= 0) close(rx_fds[i]);
        }
        return PC_HW_E_FD;
    }
    if (fds && out_nfds) {
        for (uint32_t i = 0; i < rx_n; i++) fds[i] = rx_fds[i];
        *out_nfds = rx_n;
    } else {
        for (uint32_t i = 0; i < rx_n; i++) {
            if (rx_fds[i] >= 0) close(rx_fds[i]);
        }
    }
    return n;
}

typedef struct worker_arg {
    pc_hw_server_t *srv;
    int slot;
    int fd;
} worker_arg_t;

static void *conn_worker(void *p) {
    worker_arg_t wa = *(worker_arg_t *)p;
    free(p);
    pc_hw_server_t *srv = wa.srv;
    int fd = wa.fd;

    /* 读取首个带通道语义的消息后再分派至对应子系统 */
    pc_hw_hdr_t h;
    uint8_t buf[PC_HW_MAX_MSG];
    int rx_fds[PC_HW_MAX_FDS];
    uint32_t rx_nfds = 0;
    while (!atomic_load(&srv->stop)) {
        rx_nfds = 0;
        ssize_t n = hw_recv_msg(fd, &h, buf, sizeof buf, rx_fds, PC_HW_MAX_FDS, &rx_nfds);
        if (n <= 0) break;
        atomic_fetch_add(&srv->total_msgs, 1);
        if (h.type == PC_HW_HELLO) {
            for (uint32_t i = 0; i < rx_nfds; i++) if (rx_fds[i] >= 0) close(rx_fds[i]);
            if (hw_send_msg(fd, h.channel, PC_HW_HELLO, h.seq, PC_HW_OK, NULL, 0, NULL, 0) != 0) break;
            continue;
        }
        if (h.type == PC_HW_STATS) {
            for (uint32_t i = 0; i < rx_nfds; i++) if (rx_fds[i] >= 0) close(rx_fds[i]);
            pc_hw_stats_t st;
            st.open_fds = hw_count_open_fds();
            st.active_conns = atomic_load(&srv->active_conns);
            st.total_msgs = atomic_load(&srv->total_msgs);
            st.total_errors = atomic_load(&srv->total_errors);
            if (hw_send_msg(fd, h.channel, PC_HW_STATS, h.seq, PC_HW_OK, &st, sizeof st, NULL, 0) != 0) break;
            continue;
        }
        switch (h.channel) {
        case PC_CH_CODEC:
            hw_codec_handle_conn(srv, fd, &h, buf, rx_fds, rx_nfds);
            goto done;
        case PC_CH_AUDIO:
            hw_audio_handle_conn(srv, fd, &h, buf, rx_fds, rx_nfds);
            goto done;
        case PC_CH_SENSOR:
            hw_sensor_handle_conn(srv, fd, &h, buf, rx_fds, rx_nfds);
            goto done;
        case PC_CH_INPUT:
            hw_input_handle_conn(srv, fd, &h, buf, rx_fds, rx_nfds);
            goto done;
        case PC_CH_IME:
            hw_ime_handle_conn(srv, fd, &h, buf, rx_fds, rx_nfds);
            goto done;
        case PC_CH_BRIDGE:
            hw_bridge_handle_conn(srv, fd, &h, buf, rx_fds, rx_nfds);
            goto done;
        default:
            for (uint32_t i = 0; i < rx_nfds; i++) if (rx_fds[i] >= 0) close(rx_fds[i]);
            atomic_fetch_add(&srv->total_errors, 1);
            (void)hw_send_msg(fd, h.channel, PC_HW_ERROR, h.seq, PC_HW_E_UNSUPPORTED, NULL, 0, NULL, 0);
            goto done;
        }
    }

done:
    close(fd);
    pthread_mutex_lock(&srv->lock);
    srv->slot_fd[wa.slot] = -1;
    srv->slot_active[wa.slot] = 0;
    pthread_mutex_unlock(&srv->lock);
    atomic_fetch_sub(&srv->active_conns, 1);
    return NULL;
}

static void *accept_loop(void *arg) {
    pc_hw_server_t *s = (pc_hw_server_t *)arg;
    int ep = epoll_create1(EPOLL_CLOEXEC);
    if (ep < 0) return NULL;
    struct epoll_event ev;
    ev.events = EPOLLIN;
    ev.data.fd = s->wake_fd[0];
    epoll_ctl(ep, EPOLL_CTL_ADD, s->wake_fd[0], &ev);
    ev.data.fd = s->listen_fd;
    epoll_ctl(ep, EPOLL_CTL_ADD, s->listen_fd, &ev);

    struct epoll_event evs[4];
    while (!atomic_load(&s->stop)) {
        int nf = epoll_wait(ep, evs, 4, 500);
        if (nf < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (int i = 0; i < nf; i++) {
            if (evs[i].data.fd == s->wake_fd[0]) {
                char tmp[16];
                while (read(s->wake_fd[0], tmp, sizeof tmp) > 0) {}
                continue;
            }
            for (;;) {
                int c = accept4(s->listen_fd, NULL, NULL, SOCK_CLOEXEC);
                if (c < 0) break;
                if (!verify_peer_uid(c)) {
                    close(c);
                    continue;
                }
                int slot = -1;
                pthread_t to_join = 0;
                int need_join = 0;
                pthread_mutex_lock(&s->lock);
                for (int k = 0; k < (int)PC_HW_MAX_CONNS; k++) {
                    if (!s->slot_active[k]) {
                        if (!s->slot_joined[k]) {
                            to_join = s->slot_th[k];
                            need_join = 1;
                            s->slot_joined[k] = 1;
                        }
                        slot = k;
                        break;
                    }
                }
                pthread_mutex_unlock(&s->lock);
                if (need_join) pthread_join(to_join, NULL);
                if (slot < 0) {
                    (void)hw_send_msg(c, 0, PC_HW_ERROR, 0, PC_HW_E_LIMIT, NULL, 0, NULL, 0);
                    atomic_fetch_add(&s->total_errors, 1);
                    close(c);
                    continue;
                }
                worker_arg_t *wa = malloc(sizeof *wa);
                if (!wa) {
                    close(c);
                    continue;
                }
                wa->srv = s;
                wa->slot = slot;
                wa->fd = c;
                pthread_mutex_lock(&s->lock);
                s->slot_active[slot] = 1;
                s->slot_joined[slot] = 0;
                s->slot_fd[slot] = c;
                atomic_fetch_add(&s->active_conns, 1);
                int pr = pthread_create(&s->slot_th[slot], NULL, conn_worker, wa);
                if (pr != 0) {
                    s->slot_active[slot] = 0;
                    s->slot_joined[slot] = 1;
                    s->slot_fd[slot] = -1;
                    atomic_fetch_sub(&s->active_conns, 1);
                    pthread_mutex_unlock(&s->lock);
                    free(wa);
                    close(c);
                    continue;
                }
                pthread_mutex_unlock(&s->lock);
            }
        }
    }
    close(ep);
    return NULL;
}

static void copy_jstr(JNIEnv *env, jstring js, char *dst, size_t cap) {
    dst[0] = '\0';
    if (!js || cap == 0) return;
    const char *p = (*env)->GetStringUTFChars(env, js, NULL);
    if (p) {
        snprintf(dst, cap, "%s", p);
        (*env)->ReleaseStringUTFChars(env, js, p);
    }
}

JNIEXPORT jboolean JNICALL
Java_io_github_shtouq_phantomcore_HwBridgeService_nativeStart(
    JNIEnv *env, jclass cls, jobject jservice, jstring jfilesDir,
    jstring jhwAvc, jstring jswAvc, jint avcMaxW, jint avcMaxH,
    jstring jhwHevc, jstring jswHevc, jint hevcMaxW, jint hevcMaxH) {
    (void)cls;
    if (g_srv) return JNI_TRUE;
    pc_hw_server_t *s = calloc(1, sizeof *s);
    if (!s) return JNI_FALSE;
    pthread_mutex_init(&s->lock, NULL);
    pthread_mutex_init(&s->input_lock, NULL);
    pthread_mutex_init(&s->ime_lock, NULL);
    pthread_mutex_init(&s->bridge_lock, NULL);
    pc_bridge_notif_limiter_init(&s->bridge_lim);
    s->input_sub_fd = -1;
    s->ime_sub_fd = -1;
    if (jservice) s->service_ref = (*env)->NewGlobalRef(env, jservice);
    s->listen_fd = -1;
    s->wake_fd[0] = -1;
    s->wake_fd[1] = -1;
    snprintf(s->pkg_name, sizeof s->pkg_name, "io.github.shtouq.phantomcore");
    for (int i = 0; i < (int)PC_HW_MAX_CONNS; i++) {
        s->slot_fd[i] = -1;
        s->slot_joined[i] = 1;
    }

    copy_jstr(env, jfilesDir, s->files_dir, sizeof s->files_dir);
    copy_jstr(env, jhwAvc, s->catalog.avc.hw_name, sizeof s->catalog.avc.hw_name);
    copy_jstr(env, jswAvc, s->catalog.avc.sw_name, sizeof s->catalog.avc.sw_name);
    s->catalog.avc.max_w = avcMaxW > 0 ? (uint32_t)avcMaxW : 0u;
    s->catalog.avc.max_h = avcMaxH > 0 ? (uint32_t)avcMaxH : 0u;

    copy_jstr(env, jhwHevc, s->catalog.hevc.hw_name, sizeof s->catalog.hevc.hw_name);
    copy_jstr(env, jswHevc, s->catalog.hevc.sw_name, sizeof s->catalog.hevc.sw_name);
    s->catalog.hevc.max_w = hevcMaxW > 0 ? (uint32_t)hevcMaxW : 0u;
    s->catalog.hevc.max_h = hevcMaxH > 0 ? (uint32_t)hevcMaxH : 0u;

    char gs_dir[280];
    snprintf(gs_dir, sizeof gs_dir, "%s/run/gs", s->files_dir);
    snprintf(s->diag_dir, sizeof s->diag_dir, "%s/diag", s->files_dir);
    mkdir(gs_dir, 0700);
    mkdir(s->diag_dir, 0700);
    snprintf(s->sock_path, sizeof s->sock_path, "%s/run/gs/" PC_POLY_SOCK_HW, s->files_dir);

    if (pipe2(s->wake_fd, O_NONBLOCK | O_CLOEXEC) != 0) {
        pthread_mutex_destroy(&s->lock);
        free(s);
        return JNI_FALSE;
    }
    s->listen_fd = create_listener(s->sock_path);
    if (s->listen_fd < 0) {
        close(s->wake_fd[0]);
        close(s->wake_fd[1]);
        pthread_mutex_destroy(&s->lock);
        free(s);
        return JNI_FALSE;
    }

    g_srv = s;
    if (pthread_create(&s->accept_th, NULL, accept_loop, s) != 0) {
        unlink(s->sock_path);
        close(s->listen_fd);
        close(s->wake_fd[0]);
        close(s->wake_fd[1]);
        pthread_mutex_destroy(&s->lock);
        g_srv = NULL;
        free(s);
        return JNI_FALSE;
    }
    __android_log_print(ANDROID_LOG_INFO, TAG,
                        "pc_hw ready avc(hw=%s,sw=%s,%ux%u) hevc(hw=%s,sw=%s,%ux%u)",
                        s->catalog.avc.hw_name, s->catalog.avc.sw_name, s->catalog.avc.max_w, s->catalog.avc.max_h,
                        s->catalog.hevc.hw_name, s->catalog.hevc.sw_name, s->catalog.hevc.max_w, s->catalog.hevc.max_h);
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_io_github_shtouq_phantomcore_HwBridgeService_nativeStop(JNIEnv *env, jclass cls) {
    (void)env;
    (void)cls;
    pc_hw_server_t *s = g_srv;
    if (!s) return;
    g_srv = NULL;
    atomic_store(&s->stop, 1);
    char b = 1;
    (void)write(s->wake_fd[1], &b, 1);
    pthread_join(s->accept_th, NULL);

    pthread_mutex_lock(&s->lock);
    for (int i = 0; i < (int)PC_HW_MAX_CONNS; i++) {
        if (s->slot_fd[i] >= 0) shutdown(s->slot_fd[i], SHUT_RDWR);
    }
    pthread_mutex_unlock(&s->lock);

    for (int i = 0; i < (int)PC_HW_MAX_CONNS; i++) {
        pthread_t th = 0;
        int need = 0;
        pthread_mutex_lock(&s->lock);
        if (!s->slot_joined[i]) {
            th = s->slot_th[i];
            s->slot_joined[i] = 1;
            need = 1;
        }
        pthread_mutex_unlock(&s->lock);
        if (need) pthread_join(th, NULL);
    }

    unlink(s->sock_path);
    close(s->listen_fd);
    close(s->wake_fd[0]);
    close(s->wake_fd[1]);
    if (s->service_ref) {
        (*env)->DeleteGlobalRef(env, s->service_ref);
        s->service_ref = NULL;
    }
    pthread_mutex_destroy(&s->bridge_lock);
    pthread_mutex_destroy(&s->ime_lock);
    pthread_mutex_destroy(&s->input_lock);
    pthread_mutex_destroy(&s->lock);
    free(s);
}
