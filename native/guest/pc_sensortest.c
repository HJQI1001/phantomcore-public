/* PhantomCore M2-3c: pc_sensortest —— Guest 加速度计 / 陀螺仪采样与逐位日志输出（AC-209） */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/memfd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <unistd.h>
#include "guest_common.h"
#include "pc/pc_hw.h"

#define PC_HW_SOCK "/dev/socket/" PC_POLY_SOCK_HW
#define RING_BYTES 65536u

static const char *arg_str(int argc, char **argv, const char *key, const char *def) {
    size_t kl = strlen(key);
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], key, kl) == 0) {
            if (argv[i][kl] == '=') return argv[i] + kl + 1;
            if (argv[i][kl] == 0 && i + 1 < argc) return argv[i + 1];
        }
    }
    return def;
}

static uint64_t count_self_fds(void) {
    DIR *d = opendir("/proc/self/fd");
    if (!d) return 0;
    uint64_t n = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        n++;
    }
    closedir(d);
    return n > 0 ? n - 1 : 0;
}

static int hw_connect(void) {
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, PC_HW_SOCK, sizeof sa.sun_path - 1);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int hw_send(int fd, uint16_t type, uint32_t seq, const void *payload, uint32_t len, int attach_fd) {
    pc_hw_hdr_t h;
    memset(&h, 0, sizeof h);
    h.magic = PC_HW_MAGIC;
    h.version = PC_HW_VERSION;
    h.type = type;
    h.channel = PC_CH_SENSOR;
    h.n_fds = attach_fd >= 0 ? 1u : 0u;
    h.seq = seq;
    h.len = len;
    struct iovec iov[2] = { { &h, sizeof h }, { (void *)payload, len } };
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = iov;
    msg.msg_iovlen = (payload && len > 0) ? 2 : 1;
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
    return sendmsg(fd, &msg, MSG_NOSIGNAL) >= (ssize_t)sizeof h ? 0 : -1;
}

static int hw_recv(int fd, pc_hw_hdr_t *h, void *buf, uint32_t cap) {
    struct iovec iov[2] = { { h, sizeof *h }, { buf, cap } };
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = iov;
    msg.msg_iovlen = 2;
    ssize_t n = recvmsg(fd, &msg, 0);
    if (n < (ssize_t)sizeof *h || pc_hw_validate_hdr(h) != PC_HW_OK) return -1;
    return 0;
}

static int create_sealed_shm(size_t total) {
    int fd = (int)syscall(__NR_memfd_create, "pc_sensor", 1u | 2u);
    if (fd >= 0) {
        if (ftruncate(fd, (off_t)total) != 0) { close(fd); return -1; }
        (void)fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK);
        return fd;
    }
    fd = open("/data/local/tmp", O_RDWR | O_CLOEXEC | O_TMPFILE, 0600);
    if (fd < 0) {
        char p[64];
        snprintf(p, sizeof p, "/data/local/tmp/.shm-s-%d", (int)getpid());
        fd = open(p, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd >= 0) (void)unlink(p);
    }
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)total) != 0) { close(fd); return -1; }
    return fd;
}

static int query_host_fds(int fd, uint64_t *out) {
    pc_hw_hdr_t h;
    uint8_t buf[PC_HW_MAX_MSG];
    if (hw_send(fd, PC_HW_STATS, 99, NULL, 0, -1) != 0) return -1;
    if (hw_recv(fd, &h, buf, sizeof buf) != 0 || h.type != PC_HW_STATS || h.len < sizeof(pc_hw_stats_t)) return -1;
    pc_hw_stats_t st;
    memcpy(&st, buf, sizeof st);
    *out = st.open_fds;
    return 0;
}

typedef struct stats {
    uint64_t total_samples;
    uint64_t win_samples;
    int64_t first_ts;
    int64_t last_ts;
    double max_gap_ms;
    uint64_t overrun;
    pc_sensor_opened_t info;
} stats_t;

static int run_sensor_once(int fd, uint32_t mask, uint32_t period_us, uint32_t sec,
                           const char *out_csv, stats_t *out_st) {
    memset(out_st, 0, sizeof *out_st);
    long psl = sysconf(_SC_PAGESIZE);
    size_t ps = psl > 0 ? (size_t)psl : 1u;
    uint32_t data_off = (uint32_t)((sizeof(pc_ring_t) + ps - 1u) & ~(ps - 1u));
    size_t total = (size_t)data_off + RING_BYTES;

    int shm_fd = create_sealed_shm(total);
    if (shm_fd < 0) return -1;
    uint8_t *shm = mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
    if (shm == MAP_FAILED) { close(shm_fd); return -1; }
    pc_ring_t *r = (pc_ring_t *)(void *)shm;
    if (pc_ring_init(r, ps, RING_BYTES, sizeof(pc_sensor_sample_t)) != PC_HW_OK) {
        munmap(shm, total);
        close(shm_fd);
        return -1;
    }

    pc_sensor_open_t req = { mask, period_us, RING_BYTES, 0u };
    int sr = hw_send(fd, PC_HW_OPEN, 1, &req, sizeof req, shm_fd);
    close(shm_fd);
    if (sr != 0) { munmap(shm, total); return -1; }

    pc_hw_hdr_t h;
    uint8_t buf[PC_HW_MAX_MSG];
    if (hw_recv(fd, &h, buf, sizeof buf) != 0 || h.type != PC_HW_OPENED || h.len != sizeof(pc_sensor_opened_t)) {
        munmap(shm, total);
        return -1;
    }
    memcpy(&out_st->info, buf, sizeof out_st->info);

    FILE *csv = NULL;
    if (out_csv && out_csv[0]) {
        csv = fopen(out_csv, "we");
        if (csv) fprintf(csv, "seq,kind,host_ts_ns,accuracy,vx,vy,vz\n");
    }

    uint64_t t0 = pc_mono_ns();
    uint64_t end_ns = t0 + (uint64_t)sec * 1000000000ull;
    uint64_t warm_ns = t0 + (sec >= 3 ? 1000000000ull : 0ull);
    int64_t prev_ts = 0;

    while (pc_mono_ns() < end_ns) {
        pc_sensor_sample_t smp;
        int got = 0;
        while (pc_ring_read(r, shm, &smp, sizeof smp) == sizeof smp) {
            got = 1;
            out_st->total_samples++;
            if (csv) {
                fprintf(csv, "%llu,%u,%lld,%u,%.9g,%.9g,%.9g\n",
                        (unsigned long long)smp.seq, smp.kind,
                        (long long)smp.host_ts_ns, smp.accuracy,
                        (double)smp.v[0], (double)smp.v[1], (double)smp.v[2]);
            }
            if (pc_mono_ns() >= warm_ns) {
                if (out_st->win_samples == 0) {
                    out_st->first_ts = smp.host_ts_ns;
                } else {
                    double gap_ms = (double)(smp.host_ts_ns - prev_ts) / 1e6;
                    if (gap_ms > out_st->max_gap_ms) out_st->max_gap_ms = gap_ms;
                }
                prev_ts = smp.host_ts_ns;
                out_st->last_ts = smp.host_ts_ns;
                out_st->win_samples++;
            }
        }
        if (!got) {
            (void)hw_send(fd, PC_SENSOR_KICK, 2, NULL, 0, -1);
            usleep(2000);
        }
    }

    (void)hw_send(fd, PC_HW_CLOSE, 3, NULL, 0, -1);
    (void)hw_recv(fd, &h, buf, sizeof buf);
    /* 读取关闭前最后一批写入环的样本，确保与宿主 CSV 一一对应 */
    pc_sensor_sample_t smp;
    while (pc_ring_read(r, shm, &smp, sizeof smp) == sizeof smp) {
        out_st->total_samples++;
        if (csv) {
            fprintf(csv, "%llu,%u,%lld,%u,%.9g,%.9g,%.9g\n",
                    (unsigned long long)smp.seq, smp.kind,
                    (long long)smp.host_ts_ns, smp.accuracy,
                    (double)smp.v[0], (double)smp.v[1], (double)smp.v[2]);
        }
    }
    out_st->overrun = atomic_load_explicit(&r->overrun, memory_order_acquire);
    if (csv) { fflush(csv); fclose(csv); }
    munmap(shm, total);
    return 0;
}

int main(int argc, char **argv) {
    const char *kind_s = arg_str(argc, argv, "--kind", "accel");
    uint32_t sec = (uint32_t)pc_arg_long(argc, argv, "--sec", 30);
    uint32_t period_us = (uint32_t)pc_arg_long(argc, argv, "--period-us", 10000);
    const char *out_csv = arg_str(argc, argv, "--out", "");
    int check_fd = pc_arg_flag(argc, argv, "--check-fd");

    uint32_t mask = PC_SENSOR_ACCEL;
    if (strcmp(kind_s, "gyro") == 0) mask = PC_SENSOR_GYRO;
    else if (strcmp(kind_s, "both") == 0) mask = PC_SENSOR_ACCEL | PC_SENSOR_GYRO;

    int fd = hw_connect();
    if (fd < 0) {
        printf("pc_sensortest: connect %s failed: %s\n", PC_HW_SOCK, strerror(errno));
        return 1;
    }

    uint64_t host_base = 0, guest_base = 0;
    if (check_fd) {
        stats_t wst;
        if (run_sensor_once(fd, mask, period_us, 1, "", &wst) != 0) {
            printf("pc_sensortest: warmup failed\n");
            close(fd);
            return 1;
        }
        sleep(1);
        (void)query_host_fds(fd, &host_base);
        guest_base = count_self_fds();
    }

    stats_t st;
    if (run_sensor_once(fd, mask, period_us, sec, out_csv, &st) != 0) {
        printf("pc_sensortest: run failed\n");
        close(fd);
        return 1;
    }

    long host_delta = 0, guest_delta = 0;
    if (check_fd) {
        sleep(2);
        uint64_t host_end = 0;
        (void)query_host_fds(fd, &host_end);
        uint64_t guest_end = count_self_fds();
        host_delta = (long)host_end - (long)host_base;
        guest_delta = (long)guest_end - (long)guest_base;
        printf("pc_sensortest: fd_check host=%llu->%llu(delta=%ld) guest=%llu->%llu(delta=%ld)\n",
               (unsigned long long)host_base, (unsigned long long)host_end, host_delta,
               (unsigned long long)guest_base, (unsigned long long)guest_end, guest_delta);
    }

    double dur_s = (st.win_samples > 1 && st.last_ts > st.first_ts)
                       ? (double)(st.last_ts - st.first_ts) / 1e9 : 0.0;
    double mean_hz = dur_s > 0.0 ? (double)(st.win_samples - 1) / dur_s : 0.0;
    int pass = (st.win_samples > 10 && mean_hz >= 50.0 && st.max_gap_ms <= 100.0 &&
                st.overrun == 0 && host_delta == 0 && guest_delta == 0);
    printf("pc_sensortest: summary kind=%s total=%llu win=%llu mean_hz=%.2f max_gap_ms=%.2f "
           "overrun=%llu accel_min_delay_us=%u gyro_min_delay_us=%u result=%s\n",
           kind_s, (unsigned long long)st.total_samples, (unsigned long long)st.win_samples,
           mean_hz, st.max_gap_ms, (unsigned long long)st.overrun,
           st.info.accel_min_delay_us, st.info.gyro_min_delay_us,
           pass ? "PASS" : "FAIL");
    close(fd);
    return pass ? 0 : 1;
}
