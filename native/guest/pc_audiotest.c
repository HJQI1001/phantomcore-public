/* PhantomCore M2-3b: pc_audiotest —— Guest 48kHz 双声道 S16LE 正弦扫频输出与 underrun 校验（AC-209） */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/memfd.h>
#include <math.h>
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
#define TWO_PI     6.28318530717958647692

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
    h.channel = PC_CH_AUDIO;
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
    int fd = (int)syscall(__NR_memfd_create, "pc_audio", 1u | 2u);
    if (fd >= 0) {
        if (ftruncate(fd, (off_t)total) != 0) { close(fd); return -1; }
        (void)fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK);
        return fd;
    }
    fd = open("/data/local/tmp", O_RDWR | O_CLOEXEC | O_TMPFILE, 0600);
    if (fd < 0) {
        char p[64];
        snprintf(p, sizeof p, "/data/local/tmp/.shm-a-%d", (int)getpid());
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

static int run_audio_once(int fd, uint32_t rate, uint32_t sec, pc_audio_drain_t *out_dr) {
    long psl = sysconf(_SC_PAGESIZE);
    size_t ps = psl > 0 ? (size_t)psl : 1u;
    uint32_t data_off = (uint32_t)((sizeof(pc_ring_t) + ps - 1u) & ~(ps - 1u));
    size_t total = (size_t)data_off + RING_BYTES;

    int shm_fd = create_sealed_shm(total);
    if (shm_fd < 0) return -1;
    uint8_t *shm = mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
    if (shm == MAP_FAILED) { close(shm_fd); return -1; }
    pc_ring_t *r = (pc_ring_t *)(void *)shm;
    if (pc_ring_init(r, ps, RING_BYTES, 4u) != PC_HW_OK) {
        munmap(shm, total);
        close(shm_fd);
        return -1;
    }

    pc_audio_open_t req = { rate, 2u, 1u, RING_BYTES, 0u };
    int sr = hw_send(fd, PC_HW_OPEN, 1, &req, sizeof req, shm_fd);
    close(shm_fd);
    if (sr != 0) { munmap(shm, total); return -1; }

    pc_hw_hdr_t h;
    uint8_t buf[PC_HW_MAX_MSG];
    if (hw_recv(fd, &h, buf, sizeof buf) != 0 || h.type != PC_HW_OPENED) {
        munmap(shm, total);
        return -1;
    }

    uint64_t total_frames = (uint64_t)rate * sec;
    uint64_t written_frames = 0;
    const uint32_t chunk_frames = 480u; /* 10ms */
    int16_t pcm[480 * 2];
    double phase = 0.0;
    int kicked = 0;

    while (written_frames < total_frames) {
        uint32_t nframes = chunk_frames;
        if (total_frames - written_frames < nframes) nframes = (uint32_t)(total_frames - written_frames);
        for (uint32_t i = 0; i < nframes; i++) {
            double t = (double)(written_frames + i) / (double)total_frames;
            double freq = 220.0 + 660.0 * t; /* 220Hz -> 880Hz 扫频 */
            phase += TWO_PI * freq / (double)rate;
            if (phase >= TWO_PI) phase -= TWO_PI;
            int16_t s = (int16_t)(sin(phase) * 8192.0);
            pcm[i * 2] = s;
            pcm[i * 2 + 1] = s;
        }
        uint32_t bytes = nframes * 4u;
        while (pc_ring_write(r, shm, pcm, bytes) == 0) {
            usleep(2000);
        }
        written_frames += nframes;
        if (!kicked && written_frames >= rate / 10u) {
            (void)hw_send(fd, PC_AUDIO_KICK, 2, NULL, 0, -1);
            kicked = 1;
        }
    }

    if (hw_send(fd, PC_AUDIO_DRAIN, 3, NULL, 0, -1) != 0 ||
        hw_recv(fd, &h, buf, sizeof buf) != 0 ||
        h.type != PC_AUDIO_DRAINED || h.len != sizeof(pc_audio_drain_t)) {
        munmap(shm, total);
        return -1;
    }
    if (out_dr) memcpy(out_dr, buf, sizeof *out_dr);

    (void)hw_send(fd, PC_HW_CLOSE, 4, NULL, 0, -1);
    (void)hw_recv(fd, &h, buf, sizeof buf);
    munmap(shm, total);
    return 0;
}

int main(int argc, char **argv) {
    uint32_t sec = (uint32_t)pc_arg_long(argc, argv, "--sec", 15);
    uint32_t rate = (uint32_t)pc_arg_long(argc, argv, "--rate", 48000);
    int check_fd = pc_arg_flag(argc, argv, "--check-fd");

    int fd = hw_connect();
    if (fd < 0) {
        printf("pc_audiotest: connect %s failed: %s\n", PC_HW_SOCK, strerror(errno));
        return 1;
    }

    uint64_t host_base = 0, guest_base = 0;
    if (check_fd) {
        pc_audio_drain_t wd;
        if (run_audio_once(fd, rate, 1, &wd) != 0) {
            printf("pc_audiotest: warmup failed\n");
            close(fd);
            return 1;
        }
        sleep(1);
        (void)query_host_fds(fd, &host_base);
        guest_base = count_self_fds();
    }

    pc_audio_drain_t dr;
    memset(&dr, 0, sizeof dr);
    if (run_audio_once(fd, rate, sec, &dr) != 0) {
        printf("pc_audiotest: playback failed\n");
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
        printf("pc_audiotest: fd_check host=%llu->%llu(delta=%ld) guest=%llu->%llu(delta=%ld)\n",
               (unsigned long long)host_base, (unsigned long long)host_end, host_delta,
               (unsigned long long)guest_base, (unsigned long long)guest_end, guest_delta);
    }

    int pass = (dr.frames_written == dr.frames_played &&
                dr.frames_written == (uint64_t)rate * sec &&
                dr.xrun == 0 && dr.underrun == 0 &&
                host_delta == 0 && guest_delta == 0);
    printf("pc_audiotest: summary rate=%u sec=%u frames_written=%llu frames_played=%llu xrun=%llu underrun=%llu result=%s\n",
           rate, sec,
           (unsigned long long)dr.frames_written,
           (unsigned long long)dr.frames_played,
           (unsigned long long)dr.xrun,
           (unsigned long long)dr.underrun,
           pass ? "PASS" : "FAIL");
    close(fd);
    return pass ? 0 : 1;
}
