/* PhantomCore M2-3b: AAudio 共享内存无锁音频输出通道（§6.3 / §8.1）
 * 实时数据回调内严禁加锁、内存分配与 IO；预填 100 ms（4800 帧）后起播。 */
#include <aaudio/AAudio.h>
#include <android/log.h>
#include <fcntl.h>
#include <linux/memfd.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "pc/pc_base.h"
#include "hw_priv.h"

#define TAG "PC_HW_AUDIO"
#define WARMUP_FRAMES 9600ull /* 起播后前 200 ms（48kHz）不计入统计窗口 */

typedef struct audio_session {
    pc_hw_server_t *srv;
    int fd;
    int active;
    uint32_t sample_rate;
    uint16_t channels;
    uint32_t frame_bytes;
    uint32_t prefill_bytes;
    uint8_t *shm;
    size_t shm_len;
    pc_ring_t *ring;
    AAudioStream *stream;

    _Atomic int started;
    _Atomic int draining;
    _Atomic int drain_done;
    _Atomic int disconnected;
    _Atomic uint64_t frames_consumed;
    _Atomic uint64_t win_underrun;
    int xrun_base_set;
    int32_t xrun_base;
} audio_session_t;

/* 实时回调：只做无锁环形缓冲读取与补零，零锁/零分配/零 IO */
static aaudio_data_callback_result_t audio_data_cb(AAudioStream *stream, void *userData,
                                                   void *audioData, int32_t numFrames) {
    (void)stream;
    audio_session_t *a = (audio_session_t *)userData;
    if (!a || !audioData || numFrames <= 0) return AAUDIO_CALLBACK_RESULT_CONTINUE;

    uint32_t need = (uint32_t)numFrames * a->frame_bytes;
    uint64_t used = pc_ring_used(a->ring);
    uint64_t avail_frames = used / a->frame_bytes;
    uint32_t take_frames = avail_frames < (uint64_t)numFrames ? (uint32_t)avail_frames : (uint32_t)numFrames;
    uint32_t take_bytes = take_frames * a->frame_bytes;

    uint8_t *out = (uint8_t *)audioData;
    if (take_bytes > 0) {
        uint32_t got = pc_ring_read(a->ring, a->shm, out, take_bytes);
        if (got < take_bytes) {
            memset(out + got, 0, take_bytes - got);
            take_frames = got / a->frame_bytes;
            take_bytes = got;
        }
    }
    if (take_bytes < need) {
        memset(out + take_bytes, 0, need - take_bytes);
    }

    uint64_t consumed = atomic_fetch_add_explicit(&a->frames_consumed, take_frames, memory_order_relaxed) + take_frames;
    int draining = atomic_load_explicit(&a->draining, memory_order_acquire);
    if (!draining && take_frames < (uint32_t)numFrames && consumed >= WARMUP_FRAMES) {
        atomic_fetch_add_explicit(&a->ring->underrun, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&a->win_underrun, 1, memory_order_relaxed);
    }
    if (draining && pc_ring_used(a->ring) < a->frame_bytes) {
        atomic_store_explicit(&a->drain_done, 1, memory_order_release);
        return AAUDIO_CALLBACK_RESULT_STOP;
    }
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

static void audio_err_cb(AAudioStream *stream, void *userData, aaudio_result_t error) {
    (void)stream;
    audio_session_t *a = (audio_session_t *)userData;
    if (a && error == AAUDIO_ERROR_DISCONNECTED) {
        atomic_store_explicit(&a->disconnected, 1, memory_order_release);
    }
}

static void write_audio_diag(const audio_session_t *a, const char *state,
                             uint64_t frames_written, uint64_t frames_played,
                             uint64_t xrun, uint64_t underrun) {
    char path[320], tmp[340];
    snprintf(path, sizeof path, "%s/audio.json", a->srv->diag_dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *fp = fopen(tmp, "we");
    if (!fp) return;
    fprintf(fp,
            "{\n"
            "  \"state\": \"%s\",\n"
            "  \"sample_rate\": %u,\n"
            "  \"channels\": %u,\n"
            "  \"frames_written\": %llu,\n"
            "  \"frames_played\": %llu,\n"
            "  \"xrun\": %llu,\n"
            "  \"underrun\": %llu\n"
            "}\n",
            state, a->sample_rate, (unsigned)a->channels,
            (unsigned long long)frames_written,
            (unsigned long long)frames_played,
            (unsigned long long)xrun,
            (unsigned long long)underrun);
    fclose(fp);
    rename(tmp, path);
}

static void close_audio_session(audio_session_t *a) {
    if (a->stream) {
        if (atomic_load(&a->started)) {
            (void)AAudioStream_requestStop(a->stream);
        }
        (void)AAudioStream_close(a->stream);
        a->stream = NULL;
    }
    if (a->shm) {
        munmap(a->shm, a->shm_len);
        a->shm = NULL;
        a->shm_len = 0;
        a->ring = NULL;
    }
    a->active = 0;
    atomic_store(&a->started, 0);
    atomic_store(&a->draining, 0);
    atomic_store(&a->drain_done, 0);
    atomic_store(&a->disconnected, 0);
    atomic_store(&a->frames_consumed, 0);
    atomic_store(&a->win_underrun, 0);
    a->xrun_base_set = 0;
    a->xrun_base = 0;
}

static void maybe_start_stream(audio_session_t *a, int force) {
    if (!a->active || !a->stream || atomic_load(&a->started)) return;
    if (force || pc_ring_used(a->ring) >= a->prefill_bytes) {
        aaudio_result_t r = AAudioStream_requestStart(a->stream);
        if (r == AAUDIO_OK) {
            atomic_store(&a->started, 1);
            __android_log_print(ANDROID_LOG_INFO, TAG, "AAudio started rate=%u ch=%u prefill=%u",
                                a->sample_rate, (unsigned)a->channels, a->prefill_bytes);
        } else {
            __android_log_print(ANDROID_LOG_ERROR, TAG, "AAudio requestStart err=%d", (int)r);
        }
    }
}

static void update_xrun_base(audio_session_t *a) {
    if (a->active && a->stream && atomic_load(&a->started) && !a->xrun_base_set) {
        if (atomic_load_explicit(&a->frames_consumed, memory_order_relaxed) >= WARMUP_FRAMES) {
            a->xrun_base = AAudioStream_getXRunCount(a->stream);
            a->xrun_base_set = 1;
        }
    }
}

static int open_audio_session(audio_session_t *a, const pc_audio_open_t *req, int shm_fd, uint32_t seq) {
    close_audio_session(a);
    if (req->sample_rate < 8000u || req->sample_rate > 192000u ||
        req->channels == 0u || req->channels > 2u || req->format != 1u) {
        close(shm_fd);
        return PC_HW_E_UNSUPPORTED;
    }
    size_t ps = g_pc_host_page_size > 0 ? g_pc_host_page_size : 1u;
    if (req->ring_bytes < 16384u || (req->ring_bytes & (req->ring_bytes - 1u)) != 0 ||
        (req->ring_bytes % (uint32_t)ps) != 0) {
        close(shm_fd);
        return PC_HW_E_SIZE;
    }
    uint32_t data_off = (uint32_t)((sizeof(pc_ring_t) + ps - 1u) & ~(ps - 1u));
    uint64_t total = (uint64_t)data_off + (uint64_t)req->ring_bytes;
    struct stat st;
    if (fstat(shm_fd, &st) != 0 || st.st_size < 0 || (uint64_t)st.st_size < total) {
        close(shm_fd);
        return PC_HW_E_SIZE;
    }
    int seals = fcntl(shm_fd, F_GET_SEALS);
    if (seals >= 0 && (seals & F_SEAL_SHRINK) == 0) {
        close(shm_fd);
        return PC_HW_E_FD;
    }
    void *m = mmap(NULL, (size_t)total, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
    close(shm_fd);
    if (m == MAP_FAILED) return PC_HW_E_NOMEM;

    pc_ring_t *r = (pc_ring_t *)m;
    if (r->magic != PC_RING_MAGIC || r->data_off != data_off || r->data_len != req->ring_bytes) {
        munmap(m, (size_t)total);
        return PC_HW_E_PROTO;
    }

    AAudioStreamBuilder *b = NULL;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK || !b) {
        munmap(m, (size_t)total);
        return PC_HW_E_DEVICE;
    }
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setSampleRate(b, (int32_t)req->sample_rate);
    AAudioStreamBuilder_setChannelCount(b, (int32_t)req->channels);
    AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_NONE);
    AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_MEDIA);
    AAudioStreamBuilder_setContentType(b, AAUDIO_CONTENT_TYPE_MUSIC);
    AAudioStreamBuilder_setDataCallback(b, audio_data_cb, a);
    AAudioStreamBuilder_setErrorCallback(b, audio_err_cb, a);

    AAudioStream *stream = NULL;
    aaudio_result_t res = AAudioStreamBuilder_openStream(b, &stream);
    AAudioStreamBuilder_delete(b);
    if (res != AAUDIO_OK || !stream) {
        __android_log_print(ANDROID_LOG_ERROR, TAG, "AAudio openStream failed: %d", (int)res);
        munmap(m, (size_t)total);
        return PC_HW_E_DEVICE;
    }

    a->shm = m;
    a->shm_len = (size_t)total;
    a->ring = r;
    a->stream = stream;
    a->sample_rate = req->sample_rate;
    a->channels = req->channels;
    a->frame_bytes = (uint32_t)req->channels * 2u;
    /* 预填 100 ms（48kHz 下为 4800 帧） */
    a->prefill_bytes = (req->sample_rate / 10u) * a->frame_bytes;
    if (a->prefill_bytes > req->ring_bytes / 2u) a->prefill_bytes = req->ring_bytes / 2u;
    a->active = 1;
    write_audio_diag(a, "open", 0, 0, 0, 0);
    return hw_send_msg(a->fd, PC_CH_AUDIO, PC_HW_OPENED, seq, PC_HW_OK, NULL, 0, NULL, 0);
}

static int handle_drain(audio_session_t *a, uint32_t seq) {
    if (!a->active || !a->stream) return PC_HW_E_DEVICE;
    atomic_store_explicit(&a->draining, 1, memory_order_release);
    maybe_start_stream(a, 1);

    uint64_t pending_frames = pc_ring_used(a->ring) / a->frame_bytes;
    uint64_t timeout_ms = (pending_frames * 1000ull) / a->sample_rate + 2500ull;
    uint64_t deadline = hw_mono_ns() + timeout_ms * 1000000ull;
    while (!atomic_load_explicit(&a->drain_done, memory_order_acquire) &&
           !atomic_load_explicit(&a->disconnected, memory_order_acquire) &&
           !atomic_load(&a->srv->stop)) {
        update_xrun_base(a);
        if (hw_mono_ns() >= deadline) return PC_HW_E_TIMEOUT;
        usleep(10000);
    }
    if (atomic_load_explicit(&a->disconnected, memory_order_acquire)) return PC_HW_E_DEVICE;
    /* 等待硬件尾帧输出完成 */
    usleep(150000);
    if (atomic_load(&a->started)) {
        (void)AAudioStream_requestStop(a->stream);
        atomic_store(&a->started, 0);
    }
    int32_t xcur = AAudioStream_getXRunCount(a->stream);
    uint64_t xrun = a->xrun_base_set && xcur >= a->xrun_base ? (uint64_t)(xcur - a->xrun_base) : 0ull;
    uint64_t underrun = atomic_load_explicit(&a->win_underrun, memory_order_relaxed);
    uint64_t frames_written = atomic_load_explicit(&a->ring->head, memory_order_acquire) / a->frame_bytes;
    uint64_t frames_played = atomic_load_explicit(&a->frames_consumed, memory_order_acquire);

    pc_audio_drain_t dr;
    dr.frames_written = frames_written;
    dr.frames_played = frames_played;
    dr.xrun = xrun;
    dr.underrun = underrun;
    write_audio_diag(a, "drained", frames_written, frames_played, xrun, underrun);
    return hw_send_msg(a->fd, PC_CH_AUDIO, PC_AUDIO_DRAINED, seq, PC_HW_OK, &dr, sizeof dr, NULL, 0);
}

static int handle_audio_msg(audio_session_t *a, const pc_hw_hdr_t *h, const uint8_t *buf,
                            int *rx_fds, uint32_t rx_nfds, int *should_exit) {
    (void)should_exit;
    if (h->type == PC_HW_HELLO) {
        for (uint32_t i = 0; i < rx_nfds; i++) if (rx_fds[i] >= 0) close(rx_fds[i]);
        return hw_send_msg(a->fd, PC_CH_AUDIO, PC_HW_HELLO, h->seq, PC_HW_OK, NULL, 0, NULL, 0);
    }
    if (h->type == PC_HW_STATS) {
        for (uint32_t i = 0; i < rx_nfds; i++) if (rx_fds[i] >= 0) close(rx_fds[i]);
        pc_hw_stats_t st;
        st.open_fds = hw_count_open_fds();
        st.active_conns = atomic_load(&a->srv->active_conns);
        st.total_msgs = atomic_load(&a->srv->total_msgs);
        st.total_errors = atomic_load(&a->srv->total_errors);
        return hw_send_msg(a->fd, PC_CH_AUDIO, PC_HW_STATS, h->seq, PC_HW_OK, &st, sizeof st, NULL, 0);
    }
    switch (h->type) {
    case PC_HW_OPEN:
        if (h->len != sizeof(pc_audio_open_t) || rx_nfds != 1u) {
            for (uint32_t i = 0; i < rx_nfds; i++) if (rx_fds[i] >= 0) close(rx_fds[i]);
            return hw_send_msg(a->fd, PC_CH_AUDIO, PC_HW_ERROR, h->seq, PC_HW_E_PROTO, NULL, 0, NULL, 0);
        }
        {
            pc_audio_open_t req;
            memcpy(&req, buf, sizeof req);
            int rc = open_audio_session(a, &req, rx_fds[0], h->seq);
            if (rc != PC_HW_OK) {
                atomic_fetch_add(&a->srv->total_errors, 1);
                (void)hw_send_msg(a->fd, PC_CH_AUDIO, PC_HW_ERROR, h->seq, rc, NULL, 0, NULL, 0);
            }
            return PC_HW_OK;
        }
    case PC_AUDIO_KICK:
        for (uint32_t i = 0; i < rx_nfds; i++) if (rx_fds[i] >= 0) close(rx_fds[i]);
        maybe_start_stream(a, 0);
        return PC_HW_OK;
    case PC_AUDIO_DRAIN:
        for (uint32_t i = 0; i < rx_nfds; i++) if (rx_fds[i] >= 0) close(rx_fds[i]);
        {
            int rc = handle_drain(a, h->seq);
            if (rc != PC_HW_OK) {
                atomic_fetch_add(&a->srv->total_errors, 1);
                (void)hw_send_msg(a->fd, PC_CH_AUDIO, PC_HW_ERROR, h->seq, rc, NULL, 0, NULL, 0);
            }
            return PC_HW_OK;
        }
    case PC_HW_CLOSE:
        for (uint32_t i = 0; i < rx_nfds; i++) if (rx_fds[i] >= 0) close(rx_fds[i]);
        close_audio_session(a);
        return hw_send_msg(a->fd, PC_CH_AUDIO, PC_HW_CLOSE, h->seq, PC_HW_OK, NULL, 0, NULL, 0);
    default:
        for (uint32_t i = 0; i < rx_nfds; i++) if (rx_fds[i] >= 0) close(rx_fds[i]);
        return hw_send_msg(a->fd, PC_CH_AUDIO, PC_HW_ERROR, h->seq, PC_HW_E_PROTO, NULL, 0, NULL, 0);
    }
}

void hw_audio_handle_conn(pc_hw_server_t *srv, int conn_fd,
                          const pc_hw_hdr_t *first_h, const uint8_t *first_buf,
                          int *first_fds, uint32_t first_nfds) {
    audio_session_t a;
    memset(&a, 0, sizeof a);
    a.srv = srv;
    a.fd = conn_fd;

    int should_exit = 0;
    if (first_h && handle_audio_msg(&a, first_h, first_buf, first_fds, first_nfds, &should_exit) != PC_HW_OK) {
        close_audio_session(&a);
        return;
    }

    uint8_t buf[PC_HW_MAX_MSG];
    while (!atomic_load(&srv->stop) && !should_exit) {
        maybe_start_stream(&a, 0);
        update_xrun_base(&a);
        if (atomic_load_explicit(&a.disconnected, memory_order_acquire)) {
            (void)hw_send_msg(conn_fd, PC_CH_AUDIO, PC_HW_ERROR, 0, PC_HW_E_DEVICE, NULL, 0, NULL, 0);
            break;
        }
        struct pollfd pfd = { .fd = conn_fd, .events = POLLIN, .revents = 0 };
        int pr = poll(&pfd, 1, 10);
        if (pr == 0) continue;
        if (pr < 0 || (pfd.revents & (POLLHUP | POLLERR))) break;

        pc_hw_hdr_t h;
        int rx_fds[PC_HW_MAX_FDS];
        uint32_t rx_nfds = 0;
        ssize_t n = hw_recv_msg(conn_fd, &h, buf, sizeof buf, rx_fds, PC_HW_MAX_FDS, &rx_nfds);
        if (n <= 0) break;
        if (handle_audio_msg(&a, &h, buf, rx_fds, rx_nfds, &should_exit) != PC_HW_OK) break;
    }
    close_audio_session(&a);
}
