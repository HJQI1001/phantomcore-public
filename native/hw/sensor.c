/* PhantomCore M2-3c: ASensorManager 加速度计 / 陀螺仪转发通道（§6.4 / §8.1）
 * 请求采样间隔下限 5000 us（<=200 Hz，无需高采样权限），同时写 files/diag/sensor_host.csv 供逐位比对。 */
#include <android/log.h>
#include <android/looper.h>
#include <android/sensor.h>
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

#define TAG "PC_HW_SENSOR"

typedef struct sensor_session {
    pc_hw_server_t *srv;
    int fd;
    int active;
    uint32_t enabled_mask;
    uint64_t seq;
    uint8_t *shm;
    size_t shm_len;
    pc_ring_t *ring;
    FILE *csv;
    ASensorManager *mgr;
    ASensorEventQueue *queue;
    const ASensor *accel;
    const ASensor *gyro;
} sensor_session_t;

static void close_sensor_session(sensor_session_t *s) {
    if (s->queue) {
        if (s->accel && (s->enabled_mask & PC_SENSOR_ACCEL)) {
            (void)ASensorEventQueue_disableSensor(s->queue, s->accel);
        }
        if (s->gyro && (s->enabled_mask & PC_SENSOR_GYRO)) {
            (void)ASensorEventQueue_disableSensor(s->queue, s->gyro);
        }
        if (s->mgr) {
            (void)ASensorManager_destroyEventQueue(s->mgr, s->queue);
        }
        s->queue = NULL;
    }
    s->accel = NULL;
    s->gyro = NULL;
    s->enabled_mask = 0;
    if (s->csv) {
        fflush(s->csv);
        fclose(s->csv);
        s->csv = NULL;
    }
    if (s->shm) {
        munmap(s->shm, s->shm_len);
        s->shm = NULL;
        s->shm_len = 0;
        s->ring = NULL;
    }
    s->active = 0;
    s->seq = 0;
}

static int open_sensor_session(sensor_session_t *s, const pc_sensor_open_t *req, int shm_fd, uint32_t seq) {
    close_sensor_session(s);
    uint32_t mask = req->kind_mask & (PC_SENSOR_ACCEL | PC_SENSOR_GYRO);
    if (mask == 0) {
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

    ALooper *looper = ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS);
    ASensorManager *mgr = ASensorManager_getInstanceForPackage(s->srv->pkg_name);
    if (!looper || !mgr) {
        munmap(m, (size_t)total);
        return PC_HW_E_DEVICE;
    }
    ASensorEventQueue *q = ASensorManager_createEventQueue(mgr, looper, 1, NULL, NULL);
    if (!q) {
        munmap(m, (size_t)total);
        return PC_HW_E_DEVICE;
    }

    int32_t req_us = req->period_us < 5000u ? 5000 : (int32_t)req->period_us;
    pc_sensor_opened_t rep;
    memset(&rep, 0, sizeof rep);

    s->mgr = mgr;
    s->queue = q;
    if (mask & PC_SENSOR_ACCEL) {
        const ASensor *acc = ASensorManager_getDefaultSensor(mgr, ASENSOR_TYPE_ACCELEROMETER);
        if (acc) {
            int md = ASensor_getMinDelay(acc);
            rep.accel_min_delay_us = md > 0 ? (uint32_t)md : 0u;
            int32_t use_us = md > req_us ? md : req_us;
            if (ASensorEventQueue_enableSensor(q, acc) == 0 &&
                ASensorEventQueue_setEventRate(q, acc, use_us) == 0) {
                s->accel = acc;
                rep.enabled_mask |= PC_SENSOR_ACCEL;
            }
        }
    }
    if (mask & PC_SENSOR_GYRO) {
        const ASensor *gy = ASensorManager_getDefaultSensor(mgr, ASENSOR_TYPE_GYROSCOPE);
        if (gy) {
            int md = ASensor_getMinDelay(gy);
            rep.gyro_min_delay_us = md > 0 ? (uint32_t)md : 0u;
            int32_t use_us = md > req_us ? md : req_us;
            if (ASensorEventQueue_enableSensor(q, gy) == 0 &&
                ASensorEventQueue_setEventRate(q, gy, use_us) == 0) {
                s->gyro = gy;
                rep.enabled_mask |= PC_SENSOR_GYRO;
            }
        }
    }
    if (rep.enabled_mask == 0) {
        (void)ASensorManager_destroyEventQueue(mgr, q);
        s->queue = NULL;
        munmap(m, (size_t)total);
        return PC_HW_E_DEVICE;
    }

    char csv_path[320];
    snprintf(csv_path, sizeof csv_path, "%s/sensor_host.csv", s->srv->diag_dir);
    s->csv = fopen(csv_path, "we");
    if (s->csv) {
        fprintf(s->csv, "seq,kind,host_ts_ns,accuracy,vx,vy,vz\n");
        fflush(s->csv);
    }

    s->shm = m;
    s->shm_len = (size_t)total;
    s->ring = r;
    s->enabled_mask = rep.enabled_mask;
    s->seq = 0;
    s->active = 1;
    __android_log_print(ANDROID_LOG_INFO, TAG,
                        "sensor opened mask=0x%x accel_min=%uus gyro_min=%uus",
                        rep.enabled_mask, rep.accel_min_delay_us, rep.gyro_min_delay_us);
    return hw_send_msg(s->fd, PC_CH_SENSOR, PC_HW_OPENED, seq, PC_HW_OK, &rep, sizeof rep, NULL, 0);
}

static void pump_sensor_events(sensor_session_t *s) {
    if (!s->active || !s->queue) return;
    ASensorEvent evs[64];
    ssize_t n;
    while ((n = ASensorEventQueue_getEvents(s->queue, evs, 64)) > 0) {
        for (ssize_t i = 0; i < n; i++) {
            uint32_t kind = 0;
            float v0 = 0.0f, v1 = 0.0f, v2 = 0.0f;
            uint32_t acc = 0;
            if (evs[i].type == ASENSOR_TYPE_ACCELEROMETER && (s->enabled_mask & PC_SENSOR_ACCEL)) {
                kind = PC_SENSOR_ACCEL;
                v0 = evs[i].acceleration.x;
                v1 = evs[i].acceleration.y;
                v2 = evs[i].acceleration.z;
                acc = (uint32_t)evs[i].acceleration.status;
            } else if (evs[i].type == ASENSOR_TYPE_GYROSCOPE && (s->enabled_mask & PC_SENSOR_GYRO)) {
                kind = PC_SENSOR_GYRO;
                v0 = evs[i].vector.x;
                v1 = evs[i].vector.y;
                v2 = evs[i].vector.z;
                acc = (uint32_t)evs[i].vector.status;
            } else {
                continue;
            }
            pc_sensor_sample_t smp;
            memset(&smp, 0, sizeof smp);
            smp.seq = ++s->seq;
            smp.host_ts_ns = evs[i].timestamp;
            smp.kind = kind;
            smp.accuracy = acc;
            smp.v[0] = v0;
            smp.v[1] = v1;
            smp.v[2] = v2;
            if (pc_ring_write(s->ring, s->shm, &smp, sizeof smp) == 0) {
                atomic_fetch_add_explicit(&s->ring->overrun, 1, memory_order_relaxed);
            }
            if (s->csv) {
                fprintf(s->csv, "%llu,%u,%lld,%u,%.9g,%.9g,%.9g\n",
                        (unsigned long long)smp.seq, smp.kind,
                        (long long)smp.host_ts_ns, smp.accuracy,
                        (double)smp.v[0], (double)smp.v[1], (double)smp.v[2]);
            }
        }
    }
}

static int handle_sensor_msg(sensor_session_t *s, const pc_hw_hdr_t *h, const uint8_t *buf,
                             int *rx_fds, uint32_t rx_nfds) {
    if (h->type == PC_HW_HELLO) {
        for (uint32_t i = 0; i < rx_nfds; i++) if (rx_fds[i] >= 0) close(rx_fds[i]);
        return hw_send_msg(s->fd, PC_CH_SENSOR, PC_HW_HELLO, h->seq, PC_HW_OK, NULL, 0, NULL, 0);
    }
    if (h->type == PC_HW_STATS) {
        for (uint32_t i = 0; i < rx_nfds; i++) if (rx_fds[i] >= 0) close(rx_fds[i]);
        pc_hw_stats_t st;
        st.open_fds = hw_count_open_fds();
        st.active_conns = atomic_load(&s->srv->active_conns);
        st.total_msgs = atomic_load(&s->srv->total_msgs);
        st.total_errors = atomic_load(&s->srv->total_errors);
        return hw_send_msg(s->fd, PC_CH_SENSOR, PC_HW_STATS, h->seq, PC_HW_OK, &st, sizeof st, NULL, 0);
    }
    switch (h->type) {
    case PC_HW_OPEN:
        if (h->len != sizeof(pc_sensor_open_t) || rx_nfds != 1u) {
            for (uint32_t i = 0; i < rx_nfds; i++) if (rx_fds[i] >= 0) close(rx_fds[i]);
            return hw_send_msg(s->fd, PC_CH_SENSOR, PC_HW_ERROR, h->seq, PC_HW_E_PROTO, NULL, 0, NULL, 0);
        }
        {
            pc_sensor_open_t req;
            memcpy(&req, buf, sizeof req);
            int rc = open_sensor_session(s, &req, rx_fds[0], h->seq);
            if (rc != PC_HW_OK) {
                atomic_fetch_add(&s->srv->total_errors, 1);
                (void)hw_send_msg(s->fd, PC_CH_SENSOR, PC_HW_ERROR, h->seq, rc, NULL, 0, NULL, 0);
            }
            return PC_HW_OK;
        }
    case PC_SENSOR_KICK:
        for (uint32_t i = 0; i < rx_nfds; i++) if (rx_fds[i] >= 0) close(rx_fds[i]);
        pump_sensor_events(s);
        return PC_HW_OK;
    case PC_HW_CLOSE:
        for (uint32_t i = 0; i < rx_nfds; i++) if (rx_fds[i] >= 0) close(rx_fds[i]);
        close_sensor_session(s);
        return hw_send_msg(s->fd, PC_CH_SENSOR, PC_HW_CLOSE, h->seq, PC_HW_OK, NULL, 0, NULL, 0);
    default:
        for (uint32_t i = 0; i < rx_nfds; i++) if (rx_fds[i] >= 0) close(rx_fds[i]);
        return hw_send_msg(s->fd, PC_CH_SENSOR, PC_HW_ERROR, h->seq, PC_HW_E_PROTO, NULL, 0, NULL, 0);
    }
}

void hw_sensor_handle_conn(pc_hw_server_t *srv, int conn_fd,
                           const pc_hw_hdr_t *first_h, const uint8_t *first_buf,
                           int *first_fds, uint32_t first_nfds) {
    sensor_session_t s;
    memset(&s, 0, sizeof s);
    s.srv = srv;
    s.fd = conn_fd;

    if (first_h && handle_sensor_msg(&s, first_h, first_buf, first_fds, first_nfds) != PC_HW_OK) {
        close_sensor_session(&s);
        return;
    }

    uint8_t buf[PC_HW_MAX_MSG];
    while (!atomic_load(&srv->stop)) {
        if (s.active) {
            int out_fd = -1, out_events = 0;
            void *out_data = NULL;
            (void)ALooper_pollOnce(10, &out_fd, &out_events, &out_data);
            pump_sensor_events(&s);
        }
        struct pollfd pfd = { .fd = conn_fd, .events = POLLIN, .revents = 0 };
        int pr = poll(&pfd, 1, s.active ? 0 : 10);
        if (pr == 0) continue;
        if (pr < 0 || (pfd.revents & (POLLHUP | POLLERR))) break;

        pc_hw_hdr_t h;
        int rx_fds[PC_HW_MAX_FDS];
        uint32_t rx_nfds = 0;
        ssize_t n = hw_recv_msg(conn_fd, &h, buf, sizeof buf, rx_fds, PC_HW_MAX_FDS, &rx_nfds);
        if (n <= 0) break;
        if (handle_sensor_msg(&s, &h, buf, rx_fds, rx_nfds) != PC_HW_OK) break;
    }
    close_sensor_session(&s);
}
