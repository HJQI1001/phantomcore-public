/* PhantomCore M2-3d: 触控事件路由通道（1024 事件有界队列，不合并、不静默丢弃，§6.5） */
#include <errno.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "hw_priv.h"

/* 在持有 input_lock 时将队头事件按 FIFO 发送给订阅端 */
static void drain_input_queue_locked(pc_hw_server_t *srv) {
    while (srv->input_sub_fd >= 0 && srv->input_q_count > 0) {
        pc_touch_event_t *ev = &srv->input_q[srv->input_q_head];
        pc_hw_hdr_t h;
        memset(&h, 0, sizeof h);
        h.magic = PC_HW_MAGIC;
        h.version = PC_HW_VERSION;
        h.type = PC_INPUT_EVENT;
        h.channel = PC_CH_INPUT;
        h.seq = (uint32_t)(ev->seq & 0xffffffffu);
        h.len = sizeof *ev;
        struct iovec iov[2] = { { &h, sizeof h }, { ev, sizeof *ev } };
        struct msghdr msg;
        memset(&msg, 0, sizeof msg);
        msg.msg_iov = iov;
        msg.msg_iovlen = 2;
        ssize_t n = sendmsg(srv->input_sub_fd, &msg, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n == (ssize_t)(sizeof h + sizeof *ev)) {
            srv->input_q_head = (srv->input_q_head + 1u) % PC_INPUT_QUEUE_CAP;
            srv->input_q_count--;
            srv->input_forwarded++;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        } else {
            srv->input_sub_fd = -1;
            break;
        }
    }
}

static void run_subscriber_loop(pc_hw_server_t *srv, int conn_fd, uint32_t open_seq) {
    pthread_mutex_lock(&srv->input_lock);
    srv->input_sub_fd = conn_fd;
    /* 新订阅端接入时清空旧会话残留事件，保证序列干净 */
    srv->input_q_head = 0;
    srv->input_q_tail = 0;
    srv->input_q_count = 0;
    pthread_mutex_unlock(&srv->input_lock);

    if (hw_send_msg(conn_fd, PC_CH_INPUT, PC_HW_OPENED, open_seq, PC_HW_OK, NULL, 0, NULL, 0) != 0) {
        pthread_mutex_lock(&srv->input_lock);
        if (srv->input_sub_fd == conn_fd) srv->input_sub_fd = -1;
        pthread_mutex_unlock(&srv->input_lock);
        return;
    }

    uint8_t buf[PC_HW_MAX_MSG];
    while (!atomic_load(&srv->stop)) {
        pthread_mutex_lock(&srv->input_lock);
        if (srv->input_sub_fd == conn_fd && srv->input_q_count > 0) {
            drain_input_queue_locked(srv);
        }
        pthread_mutex_unlock(&srv->input_lock);

        struct pollfd pfd = { .fd = conn_fd, .events = POLLIN, .revents = 0 };
        int pr = poll(&pfd, 1, 5);
        if (pr == 0) continue;
        if (pr < 0 || (pfd.revents & (POLLHUP | POLLERR))) break;

        pc_hw_hdr_t h;
        int rx_fds[PC_HW_MAX_FDS];
        uint32_t rx_nfds = 0;
        ssize_t n = hw_recv_msg(conn_fd, &h, buf, sizeof buf, rx_fds, PC_HW_MAX_FDS, &rx_nfds);
        if (n <= 0) break;
        for (uint32_t i = 0; i < rx_nfds; i++) if (rx_fds[i] >= 0) close(rx_fds[i]);

        if (h.type == PC_HW_STATS) {
            pc_hw_stats_t st;
            st.open_fds = hw_count_open_fds();
            st.active_conns = atomic_load(&srv->active_conns);
            st.total_msgs = atomic_load(&srv->total_msgs);
            st.total_errors = atomic_load(&srv->total_errors);
            if (hw_send_msg(conn_fd, PC_CH_INPUT, PC_HW_STATS, h.seq, PC_HW_OK, &st, sizeof st, NULL, 0) != 0) break;
        } else if (h.type == PC_HW_CLOSE) {
            (void)hw_send_msg(conn_fd, PC_CH_INPUT, PC_HW_CLOSE, h.seq, PC_HW_OK, NULL, 0, NULL, 0);
            break;
        }
    }

    pthread_mutex_lock(&srv->input_lock);
    if (srv->input_sub_fd == conn_fd) srv->input_sub_fd = -1;
    pthread_mutex_unlock(&srv->input_lock);
}

static void run_source_loop(pc_hw_server_t *srv, int conn_fd, uint32_t open_seq) {
    if (hw_send_msg(conn_fd, PC_CH_INPUT, PC_HW_OPENED, open_seq, PC_HW_OK, NULL, 0, NULL, 0) != 0) return;

    uint8_t buf[PC_HW_MAX_MSG];
    while (!atomic_load(&srv->stop)) {
        pc_hw_hdr_t h;
        int rx_fds[PC_HW_MAX_FDS];
        uint32_t rx_nfds = 0;
        ssize_t n = hw_recv_msg(conn_fd, &h, buf, sizeof buf, rx_fds, PC_HW_MAX_FDS, &rx_nfds);
        if (n <= 0) break;
        for (uint32_t i = 0; i < rx_nfds; i++) if (rx_fds[i] >= 0) close(rx_fds[i]);

        if (h.type == PC_INPUT_EVENT && h.len == sizeof(pc_touch_event_t)) {
            pc_touch_event_t ev;
            memcpy(&ev, buf, sizeof ev);
            int overflow = 0;
            pthread_mutex_lock(&srv->input_lock);
            if (srv->input_sub_fd >= 0) {
                if (srv->input_q_count >= PC_INPUT_QUEUE_CAP) {
                    srv->input_overflow++;
                    overflow = 1;
                } else {
                    srv->input_q[srv->input_q_tail] = ev;
                    srv->input_q_tail = (srv->input_q_tail + 1u) % PC_INPUT_QUEUE_CAP;
                    srv->input_q_count++;
                    drain_input_queue_locked(srv);
                }
            }
            pthread_mutex_unlock(&srv->input_lock);
            if (overflow) {
                atomic_fetch_add(&srv->total_errors, 1);
                (void)hw_send_msg(conn_fd, PC_CH_INPUT, PC_HW_ERROR, h.seq, PC_HW_E_LIMIT, NULL, 0, NULL, 0);
            }
        } else if (h.type == PC_HW_CLOSE) {
            (void)hw_send_msg(conn_fd, PC_CH_INPUT, PC_HW_CLOSE, h.seq, PC_HW_OK, NULL, 0, NULL, 0);
            break;
        }
    }
}

void hw_input_handle_conn(pc_hw_server_t *srv, int conn_fd,
                          const pc_hw_hdr_t *first_h, const uint8_t *first_buf,
                          int *first_fds, uint32_t first_nfds) {
    for (uint32_t i = 0; i < first_nfds; i++) if (first_fds[i] >= 0) close(first_fds[i]);
    if (!first_h || first_h->type != PC_HW_OPEN || first_h->len != sizeof(pc_input_open_t)) {
        (void)hw_send_msg(conn_fd, PC_CH_INPUT, PC_HW_ERROR, first_h ? first_h->seq : 0, PC_HW_E_PROTO, NULL, 0, NULL, 0);
        return;
    }
    pc_input_open_t req;
    memcpy(&req, first_buf, sizeof req);
    if (req.role == PC_INPUT_ROLE_SUBSCRIBER) {
        run_subscriber_loop(srv, conn_fd, first_h->seq);
    } else if (req.role == PC_INPUT_ROLE_SOURCE) {
        run_source_loop(srv, conn_fd, first_h->seq);
    } else {
        (void)hw_send_msg(conn_fd, PC_CH_INPUT, PC_HW_ERROR, first_h->seq, PC_HW_E_UNSUPPORTED, NULL, 0, NULL, 0);
    }
}
