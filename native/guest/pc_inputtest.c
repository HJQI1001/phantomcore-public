/* PhantomCore M2-3d: pc_inputtest —— Guest 订阅并记录触控事件（AC-209） */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include "guest_common.h"
#include "pc/pc_hw.h"

#define PC_HW_SOCK "/dev/socket/" PC_POLY_SOCK_HW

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

static int hw_send(int fd, uint16_t type, uint32_t seq, const void *payload, uint32_t len) {
    pc_hw_hdr_t h;
    memset(&h, 0, sizeof h);
    h.magic = PC_HW_MAGIC;
    h.version = PC_HW_VERSION;
    h.type = type;
    h.channel = PC_CH_INPUT;
    h.seq = seq;
    h.len = len;
    struct iovec iov[2] = { { &h, sizeof h }, { (void *)payload, len } };
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = iov;
    msg.msg_iovlen = (payload && len > 0) ? 2 : 1;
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

static int query_host_fds(int fd, uint64_t *out) {
    pc_hw_hdr_t h;
    uint8_t buf[PC_HW_MAX_MSG];
    if (hw_send(fd, PC_HW_STATS, 99, NULL, 0) != 0) return -1;
    if (hw_recv(fd, &h, buf, sizeof buf) != 0 || h.type != PC_HW_STATS || h.len < sizeof(pc_hw_stats_t)) return -1;
    pc_hw_stats_t st;
    memcpy(&st, buf, sizeof st);
    *out = st.open_fds;
    return 0;
}

int main(int argc, char **argv) {
    uint32_t sec = (uint32_t)pc_arg_long(argc, argv, "--sec", 20);
    uint64_t min_ev = (uint64_t)pc_arg_long(argc, argv, "--min-events", 1);
    const char *out_csv = arg_str(argc, argv, "--out", "");
    int check_fd = pc_arg_flag(argc, argv, "--check-fd");

    int fd = hw_connect();
    if (fd < 0) {
        printf("pc_inputtest: connect %s failed: %s\n", PC_HW_SOCK, strerror(errno));
        return 1;
    }

    pc_input_open_t req = { PC_INPUT_ROLE_SUBSCRIBER, 0u };
    pc_hw_hdr_t h;
    uint8_t buf[PC_HW_MAX_MSG];
    if (hw_send(fd, PC_HW_OPEN, 1, &req, sizeof req) != 0 ||
        hw_recv(fd, &h, buf, sizeof buf) != 0 ||
        h.type != PC_HW_OPENED) {
        printf("pc_inputtest: subscribe failed\n");
        close(fd);
        return 1;
    }

    uint64_t host_base = 0, guest_base = 0;
    if (check_fd) {
        (void)query_host_fds(fd, &host_base);
        guest_base = count_self_fds();
    }

    FILE *csv = NULL;
    if (out_csv && out_csv[0]) {
        csv = fopen(out_csv, "we");
        if (csv) fprintf(csv, "seq,event_time_ns,action,pointer_id,x,y,view_x,view_y,view_w,view_h\n");
    }

    printf("pc_inputtest: ready sec=%u\n", sec);
    fflush(stdout);

    uint64_t count = 0;
    uint64_t end_ns = pc_mono_ns() + (uint64_t)sec * 1000000000ull;
    while (pc_mono_ns() < end_ns) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN, .revents = 0 };
        int pr = poll(&pfd, 1, 100);
        if (pr == 0) continue;
        if (pr < 0 || (pfd.revents & (POLLHUP | POLLERR))) break;
        if (hw_recv(fd, &h, buf, sizeof buf) != 0) break;
        if (h.type == PC_INPUT_EVENT && h.len == sizeof(pc_touch_event_t)) {
            pc_touch_event_t ev;
            memcpy(&ev, buf, sizeof ev);
            count++;
            if (csv) {
                fprintf(csv, "%llu,%lld,%u,%u,%d,%d,%.3f,%.3f,%u,%u\n",
                        (unsigned long long)ev.seq, (long long)ev.event_time_ns,
                        ev.action, ev.pointer_id, ev.x, ev.y,
                        (double)ev.view_x, (double)ev.view_y, ev.view_w, ev.view_h);
                fflush(csv);
            }
        }
    }
    if (csv) fclose(csv);

    long host_delta = 0, guest_delta = 0;
    if (check_fd) {
        uint64_t host_end = 0;
        (void)query_host_fds(fd, &host_end);
        uint64_t guest_end = count_self_fds();
        host_delta = (long)host_end - (long)host_base;
        guest_delta = (long)guest_end - (long)guest_base;
        printf("pc_inputtest: fd_check host=%llu->%llu(delta=%ld) guest=%llu->%llu(delta=%ld)\n",
               (unsigned long long)host_base, (unsigned long long)host_end, host_delta,
               (unsigned long long)guest_base, (unsigned long long)guest_end, guest_delta);
    }

    (void)hw_send(fd, PC_HW_CLOSE, 2, NULL, 0);
    (void)hw_recv(fd, &h, buf, sizeof buf);
    close(fd);

    int pass = (count >= min_ev && host_delta == 0 && guest_delta == 0);
    printf("pc_inputtest: summary events=%llu min=%llu result=%s\n",
           (unsigned long long)count, (unsigned long long)min_ev, pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}
