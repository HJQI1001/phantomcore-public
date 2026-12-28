/* PhantomCore Phase 4 (M4-2a): :hw_bridge 中文输入法桥接通道（PC_CH_IME = 5，架构 4.4 节）
 * 隐私红线：本模块绝不向日志或磁盘落盘任何用户输入文本内容；入队前强制校验 UTF-8 与零 NUL。
 */
#include <errno.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "hw_priv.h"

/* 在持有 ime_lock 时按 FIFO 将待投递 IME 事件发往 Guest 订阅端，发送后清零槽位防残留 */
static void drain_ime_queue_locked(pc_hw_server_t *srv) {
    while (srv->ime_sub_fd >= 0 && srv->ime_q_count > 0u) {
        pc_ime_q_item_t *it = &srv->ime_q[srv->ime_q_head];
        pc_hw_hdr_t h;
        memset(&h, 0, sizeof h);
        h.magic = PC_HW_MAGIC;
        h.version = PC_HW_VERSION;
        h.type = PC_IME_EVENT;
        h.channel = PC_CH_IME;
        h.seq = it->seq;
        h.len = it->len;
        struct iovec iov[2] = { { &h, sizeof h }, { it->data, it->len } };
        struct msghdr msg;
        memset(&msg, 0, sizeof msg);
        msg.msg_iov = iov;
        msg.msg_iovlen = 2;
        ssize_t n = sendmsg(srv->ime_sub_fd, &msg, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n == (ssize_t)(sizeof h + it->len)) {
            memset(it->data, 0, it->len);
            it->len = 0u;
            it->seq = 0u;
            srv->ime_q_head = (srv->ime_q_head + 1u) % PC_IME_QUEUE_CAP;
            srv->ime_q_count--;
            srv->ime_forwarded++;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        } else {
            srv->ime_sub_fd = -1;
            break;
        }
    }
}

static void clear_ime_queue_locked(pc_hw_server_t *srv) {
    for (uint32_t i = 0u; i < PC_IME_QUEUE_CAP; i++) {
        if (srv->ime_q[i].len > 0u) {
            memset(srv->ime_q[i].data, 0, srv->ime_q[i].len);
            srv->ime_q[i].len = 0u;
            srv->ime_q[i].seq = 0u;
        }
    }
    srv->ime_q_head = 0u;
    srv->ime_q_tail = 0u;
    srv->ime_q_count = 0u;
}

static void send_ime_stats(pc_hw_server_t *srv, int conn_fd, uint32_t seq) {
    pc_hw_stats_t st;
    st.open_fds = hw_count_open_fds();
    st.active_conns = atomic_load(&srv->active_conns);
    st.total_msgs = atomic_load(&srv->total_msgs);
    st.total_errors = atomic_load(&srv->total_errors);
    (void)hw_send_msg(conn_fd, PC_CH_IME, PC_HW_STATS, seq, PC_HW_OK, &st, sizeof st, NULL, 0);
}

static void run_ime_subscriber_loop(pc_hw_server_t *srv, int conn_fd, uint32_t open_seq) {
    pthread_mutex_lock(&srv->ime_lock);
    srv->ime_sub_fd = conn_fd;
    clear_ime_queue_locked(srv);
    pthread_mutex_unlock(&srv->ime_lock);

    if (hw_send_msg(conn_fd, PC_CH_IME, PC_HW_OPENED, open_seq, PC_HW_OK, NULL, 0, NULL, 0) != 0) {
        pthread_mutex_lock(&srv->ime_lock);
        if (srv->ime_sub_fd == conn_fd) srv->ime_sub_fd = -1;
        pthread_mutex_unlock(&srv->ime_lock);
        return;
    }

    uint8_t buf[PC_HW_MAX_MSG];
    while (!atomic_load(&srv->stop)) {
        pthread_mutex_lock(&srv->ime_lock);
        if (srv->ime_sub_fd == conn_fd && srv->ime_q_count > 0u) {
            drain_ime_queue_locked(srv);
        }
        pthread_mutex_unlock(&srv->ime_lock);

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
            send_ime_stats(srv, conn_fd, h.seq);
        } else if (h.type == PC_HW_CLOSE) {
            (void)hw_send_msg(conn_fd, PC_CH_IME, PC_HW_CLOSE, h.seq, PC_HW_OK, NULL, 0, NULL, 0);
            break;
        }
    }

    pthread_mutex_lock(&srv->ime_lock);
    if (srv->ime_sub_fd == conn_fd) srv->ime_sub_fd = -1;
    clear_ime_queue_locked(srv);
    pthread_mutex_unlock(&srv->ime_lock);
}

static void run_ime_source_loop(pc_hw_server_t *srv, int conn_fd, uint32_t open_seq) {
    if (hw_send_msg(conn_fd, PC_CH_IME, PC_HW_OPENED, open_seq, PC_HW_OK, NULL, 0, NULL, 0) != 0) return;

    uint8_t buf[PC_HW_MAX_MSG];
    while (!atomic_load(&srv->stop)) {
        pc_hw_hdr_t h;
        int rx_fds[PC_HW_MAX_FDS];
        uint32_t rx_nfds = 0;
        ssize_t n = hw_recv_msg(conn_fd, &h, buf, sizeof buf, rx_fds, PC_HW_MAX_FDS, &rx_nfds);
        if (n <= 0) break;
        for (uint32_t i = 0; i < rx_nfds; i++) if (rx_fds[i] >= 0) close(rx_fds[i]);
        atomic_fetch_add(&srv->total_msgs, 1);

        if (h.type == PC_IME_EVENT) {
            pc_ime_ack_t ack;
            memset(&ack, 0, sizeof ack);
            if (h.len < sizeof(pc_ime_event_t)) {
                ack.accepted = 0u;
                ack.err_code = PC_HW_E_SIZE;
                atomic_fetch_add(&srv->total_errors, 1);
                (void)hw_send_msg(conn_fd, PC_CH_IME, PC_IME_ACK, h.seq, PC_HW_E_SIZE, &ack, sizeof ack, NULL, 0);
                continue;
            }
            pc_ime_event_t ev;
            memcpy(&ev, buf, sizeof ev);
            const uint8_t *text = buf + sizeof ev;
            int vrc = pc_ime_validate_event(&ev, text, h.len);
            if (vrc != PC_HW_OK) {
                ack.session_id = ev.session_id;
                ack.op = ev.op;
                ack.accepted = 0u;
                ack.err_code = vrc;
                atomic_fetch_add(&srv->total_errors, 1);
                memset(buf, 0, h.len);
                (void)hw_send_msg(conn_fd, PC_CH_IME, PC_IME_ACK, h.seq, vrc, &ack, sizeof ack, NULL, 0);
                continue;
            }

            int overflow = 0;
            pthread_mutex_lock(&srv->ime_lock);
            if (srv->ime_sub_fd >= 0) {
                if (srv->ime_q_count >= PC_IME_QUEUE_CAP) {
                    srv->ime_overflow++;
                    overflow = 1;
                } else {
                    pc_ime_q_item_t *it = &srv->ime_q[srv->ime_q_tail];
                    it->seq = h.seq;
                    it->len = h.len;
                    memcpy(it->data, buf, h.len);
                    srv->ime_q_tail = (srv->ime_q_tail + 1u) % PC_IME_QUEUE_CAP;
                    srv->ime_q_count++;
                    drain_ime_queue_locked(srv);
                }
            }
            pthread_mutex_unlock(&srv->ime_lock);
            memset(buf, 0, h.len);

            ack.session_id = ev.session_id;
            ack.op = ev.op;
            if (overflow) {
                ack.accepted = 0u;
                ack.err_code = PC_HW_E_LIMIT;
                atomic_fetch_add(&srv->total_errors, 1);
                (void)hw_send_msg(conn_fd, PC_CH_IME, PC_IME_ACK, h.seq, PC_HW_E_LIMIT, &ack, sizeof ack, NULL, 0);
            } else {
                ack.accepted = 1u;
                ack.err_code = PC_HW_OK;
                (void)hw_send_msg(conn_fd, PC_CH_IME, PC_IME_ACK, h.seq, PC_HW_OK, &ack, sizeof ack, NULL, 0);
            }
        } else if (h.type == PC_HW_STATS) {
            send_ime_stats(srv, conn_fd, h.seq);
        } else if (h.type == PC_HW_CLOSE) {
            (void)hw_send_msg(conn_fd, PC_CH_IME, PC_HW_CLOSE, h.seq, PC_HW_OK, NULL, 0, NULL, 0);
            break;
        } else {
            atomic_fetch_add(&srv->total_errors, 1);
            (void)hw_send_msg(conn_fd, PC_CH_IME, PC_HW_ERROR, h.seq, PC_HW_E_UNSUPPORTED, NULL, 0, NULL, 0);
        }
    }
}

void hw_ime_handle_conn(pc_hw_server_t *srv, int conn_fd,
                        const pc_hw_hdr_t *first_h, const uint8_t *first_buf,
                        int *first_fds, uint32_t first_nfds) {
    for (uint32_t i = 0; i < first_nfds; i++) if (first_fds[i] >= 0) close(first_fds[i]);
    if (!first_h || first_h->type != PC_HW_OPEN || first_h->len != sizeof(pc_ime_open_t)) {
        (void)hw_send_msg(conn_fd, PC_CH_IME, PC_HW_ERROR, first_h ? first_h->seq : 0, PC_HW_E_PROTO, NULL, 0, NULL, 0);
        return;
    }
    pc_ime_open_t req;
    memcpy(&req, first_buf, sizeof req);
    if (req.role == PC_IME_ROLE_SUBSCRIBER) {
        run_ime_subscriber_loop(srv, conn_fd, first_h->seq);
    } else if (req.role == PC_IME_ROLE_SOURCE) {
        run_ime_source_loop(srv, conn_fd, first_h->seq);
    } else {
        (void)hw_send_msg(conn_fd, PC_CH_IME, PC_HW_ERROR, first_h->seq, PC_HW_E_UNSUPPORTED, NULL, 0, NULL, 0);
    }
}
