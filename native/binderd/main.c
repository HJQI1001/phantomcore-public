/* PhantomCore M4: binderd 主程序（libphantom_binderd.so）。
 * 参数：--run=<files/run> [--vpid-fd=N]
 * 监听 <run>/binderd.sock（SOCK_SEQPACKET，0600），单线程 epoll。
 * 连接类型在第一帧确定：OPEN -> 进程控制连接；ATTACH -> 线程连接。 */
#include <errno.h>
#include <sys/syscall.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/epoll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <linux/android/binder.h>
#include "binderd_priv.h"
#include "pc_common.h"
#include "pc/pc_vpid_ops.h"

pc_binder_proc_t *bd_proc_iter(int i);

#define BD_MAX_CONN 1024
enum conn_kind { CK_UNKNOWN = 0, CK_PROC, CK_THREAD, CK_LISTEN, CK_SIGNAL };

struct bd_conn {
    int in_use;
    int fd;
    int kind;
    pc_binder_proc_t *proc;
    bd_thread_t *thr;
    int32_t peer_pid;
    uint32_t peer_uid;
};

static bd_conn_t g_conns[BD_MAX_CONN];
static int g_ep = -1;
static char g_run[400];
static pc_vpid_table_t *g_vpid;
static volatile sig_atomic_t g_dump = 0, g_stop = 0;

static void on_sig(int s) { if (s == SIGUSR1) g_dump = 1; else g_stop = 1; }

static bd_conn_t *conn_of(int fd) {
    for (int i = 0; i < BD_MAX_CONN; i++) if (g_conns[i].in_use && g_conns[i].fd == fd && fd >= 0) {
        if (g_conns[i].fd == fd) return &g_conns[i];
    }
    return 0;
}
static bd_conn_t *conn_add(int fd, int kind) {
    for (int i = 0; i < BD_MAX_CONN; i++) if (!g_conns[i].in_use) {
        g_conns[i].in_use = 1;
        g_conns[i].fd = fd;
        g_conns[i].kind = kind;
        g_conns[i].proc = 0;
        g_conns[i].thr = 0;
        return &g_conns[i];
    }
    return 0;
}

static int send_hdr(int fd, pc_bw_hdr_t *h, const int *fds, uint32_t nfds) {
    struct iovec iov = { h, sizeof *h };
    char cbuf[CMSG_SPACE(BD_MAX_FDS * sizeof(int))];
    struct msghdr m;
    memset(&m, 0, sizeof m);
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    h->n_fds = nfds;
    if (nfds > BD_MAX_FDS) return -1;
    if (nfds) {
        m.msg_control = cbuf;
        m.msg_controllen = CMSG_SPACE(nfds * sizeof(int));
        struct cmsghdr *c = CMSG_FIRSTHDR(&m);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(nfds * sizeof(int));
        memcpy(CMSG_DATA(c), fds, nfds * sizeof(int));
    }
    return (int)sendmsg(fd, &m, MSG_NOSIGNAL);
}

static int recv_hdr(int fd, pc_bw_hdr_t *h, int *fds, uint32_t *nfds) {
    struct iovec iov = { h, sizeof *h };
    char cbuf[CMSG_SPACE(BD_MAX_FDS * sizeof(int))];
    struct msghdr m;
    memset(&m, 0, sizeof m);
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    m.msg_control = cbuf;
    m.msg_controllen = sizeof cbuf;
    ssize_t r = recvmsg(fd, &m, MSG_CMSG_CLOEXEC);
    *nfds = 0;
    if (r < 0) return (int)r;
    int excess = 0;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
            uint32_t n = (uint32_t)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
            for (uint32_t i = 0; i < n; i++) {
                int got;
                memcpy(&got, CMSG_DATA(c) + i * sizeof(int), sizeof got);
                if (*nfds < BD_MAX_FDS) fds[(*nfds)++] = got;
                else { close(got); excess = 1; }
            }
        }
    if (r == 0 && !*nfds) return 0;
    if (excess || (m.msg_flags & MSG_CTRUNC) || (size_t)r < sizeof *h || h->magic != PC_BW_MAGIC ||
        h->version != PC_PROTO_VERSION || h->n_fds != *nfds) {
        for (uint32_t i = 0; i < *nfds; i++) close(fds[i]);
        return -2;
    }
    return 1;
}

/* 把线程输出缓冲作为应答发出；若线程没有等待中的请求，则在其进程控制 socket 上发 WORK 唤醒 epoll */
static int bd_has_payload_br(bd_thread_t *t);
static void bd_reply_status_only(bd_thread_t *t);

void bd_reply_thread(bd_thread_t *t) {
    /* 线程正在等待时应答，即使 BR 流为空（如只写不读、BC_ENTER_LOOPER 等） */
    if (!t || !t->waiting) {
        if (t && t->proc && t->proc->ctl_fd >= 0 && t->out_len > 0) {
            pc_bw_hdr_t w;
            memset(&w, 0, sizeof w);
            w.magic = PC_BW_MAGIC;
            w.version = PC_PROTO_VERSION;
            w.type = PC_BW_WORK;
            w.proc_id = t->proc->id;
            send_hdr(t->proc->ctl_fd, &w, 0, 0);
        }
        return;
    }
    if (t->req.read_cap == 0 && bd_has_payload_br(t)) {
        /* 只写不读的请求：带数据的 BR 留给之后的读，避免被没有读缓冲的客户端丢弃 */
        bd_reply_status_only(t);
        return;
    }
    uint32_t off = PC_BW_ARENA_SIZE / 2;
    uint32_t n = t->out_len;
    if (t->req.read_cap && n > t->req.read_cap) n = t->req.read_cap;
    memcpy(t->arena + off, t->out, n);
    pc_bw_hdr_t h = t->req;
    h.type = PC_BW_READ_DONE;
    h.status = 0;
    h.read_off = off;
    h.read_len = n;
    send_hdr(t->fd, &h, t->out_fds, t->out_nfds);
    for (uint32_t i = 0; i < t->out_nfds; i++) close(t->out_fds[i]); /* 转发后立即关闭自己的副本 */
    t->out_nfds = 0;
    t->out_len = 0;
    t->waiting = 0;
}


/* 输出缓冲里是否有带数据的 BR（事务、回复、死亡通知等） */
static int bd_has_payload_br(bd_thread_t *t) {
    uint32_t p = 0;
    while (p + 4 <= t->out_len) {
        uint32_t cmd;
        memcpy(&cmd, t->out + p, 4);
        if (cmd == BR_TRANSACTION || cmd == BR_REPLY || cmd == BR_TRANSACTION_SEC_CTX ||
            cmd == BR_DEAD_BINDER || cmd == BR_CLEAR_DEATH_NOTIFICATION_DONE || cmd == BR_OK + 0x7fff0000u) {
            if (cmd != BR_OK + 0x7fff0000u) return 1;
        }
        p += 4 + _IOC_SIZE(cmd);
    }
    return 0;
}

/* 只写不读时：应答中只带状态类 BR，带数据的 BR 及其 fd 留在输出缓冲 */
static void bd_reply_status_only(bd_thread_t *t) {
    uint8_t keep[sizeof t->out], send[sizeof t->out];
    uint32_t p = 0, kl = 0, sl = 0, fi = 0;
    int keep_fds[BD_MAX_FDS], send_fds[BD_MAX_FDS];
    uint32_t nkeep = 0, nsend = 0;
    while (p + 4 <= t->out_len) {
        uint32_t cmd;
        memcpy(&cmd, t->out + p, 4);
        uint32_t sz = _IOC_SIZE(cmd);
        if (sz > t->out_len - p - 4) break; /* 命令载荷不得越过输出缓冲 */
        int payload = (cmd == BR_TRANSACTION || cmd == BR_REPLY || cmd == BR_TRANSACTION_SEC_CTX ||
                       cmd == BR_DEAD_BINDER || cmd == BR_CLEAR_DEATH_NOTIFICATION_DONE);
        uint32_t nf = 0;
        if (cmd == BR_TRANSACTION || cmd == BR_REPLY || cmd == BR_TRANSACTION_SEC_CTX) {
            /* 统计该事务携带的 fd 数 */
            struct binder_transaction_data tr;
            size_t need_sz = cmd == BR_TRANSACTION_SEC_CTX ? sizeof(struct binder_transaction_data_secctx)
                                                           : sizeof(struct binder_transaction_data);
            if (sz >= need_sz) {
            if (cmd == BR_TRANSACTION_SEC_CTX) {
                struct binder_transaction_data_secctx sx;
                memcpy(&sx, t->out + p + 4, sizeof sx);
                tr = sx.transaction_data;
            } else {
                memcpy(&tr, t->out + p + 4, sizeof tr);
            }
            pc_binder_proc_t *pr = t->proc;
            if (pr && pr->srv_map && tr.data.ptr.offsets >= pr->guest_map_base &&
                tr.data.ptr.buffer >= pr->guest_map_base) {
                uint64_t ooff = tr.data.ptr.offsets - pr->guest_map_base;
                uint64_t doff = tr.data.ptr.buffer - pr->guest_map_base;
                uint64_t mlen = pr->map_len;
                /* offsets 数组与数据区都必须完整落在 map_len 之内 */
                if (ooff <= mlen && tr.offsets_size <= mlen - ooff &&
                    doff <= mlen && tr.data_size <= mlen - doff) {
                    for (uint64_t k = 0; k + 8 <= tr.offsets_size; k += 8) {
                        uint64_t oo;
                        memcpy(&oo, (uint8_t *)pr->srv_map + ooff + k, 8);
                        if (oo > tr.data_size || tr.data_size - oo < sizeof(struct binder_object_header)) continue;
                        struct binder_object_header oh;
                        memcpy(&oh, (uint8_t *)pr->srv_map + doff + oo, sizeof oh);
                        if (oh.type == BINDER_TYPE_FD) nf++;
                    }
                }
            }
            }
        }
        if (payload) {
            memcpy(keep + kl, t->out + p, 4 + sz);
            kl += 4 + sz;
            for (uint32_t i = 0; i < nf && fi < t->out_nfds; i++) keep_fds[nkeep++] = t->out_fds[fi++];
        } else {
            memcpy(send + sl, t->out + p, 4 + sz);
            sl += 4 + sz;
        }
        p += 4 + sz;
    }
    pc_bw_hdr_t e = t->req;
    e.type = PC_BW_READ_DONE;
    e.status = 0;
    e.read_off = PC_BW_ARENA_SIZE / 2;
    e.read_len = sl;
    memcpy(t->arena + e.read_off, send, sl);
    send_hdr(t->fd, &e, send_fds, nsend);
    t->waiting = 0;
    memcpy(t->out, keep, kl);
    t->out_len = kl;
    memcpy(t->out_fds, keep_fds, nkeep * sizeof(int));
    t->out_nfds = nkeep;
    if (kl > 0 && t->proc && t->proc->ctl_fd >= 0) {
        pc_bw_hdr_t w;
        memset(&w, 0, sizeof w);
        w.magic = PC_BW_MAGIC;
        w.version = PC_PROTO_VERSION;
        w.type = PC_BW_WORK;
        w.proc_id = t->proc->id;
        send_hdr(t->proc->ctl_fd, &w, 0, 0);
    }
}

static void reply_status(int fd, const pc_bw_hdr_t *req, int32_t status, uint16_t type) {
    pc_bw_hdr_t h = *req;
    h.type = type;
    h.status = status;
    h.read_len = 0;
    send_hdr(fd, &h, 0, 0);
}

static void lookup_vpid(int32_t host_pid, int32_t *vpid, uint32_t *vuid) {
    *vpid = host_pid;
    *vuid = 2000;
    if (!g_vpid) return;
    int s = pc_vpid_find_host(g_vpid, host_pid);
    if (s >= 0) {
        *vpid = g_vpid->e[s].vpid;
        *vuid = g_vpid->e[s].vuid;
    }
}

static int create_mapfd(pc_binder_proc_t *p) {
    const char *how = 0;
    int fd = pc_shm_create("pc-binder-map", g_run, PC_BW_MAP_SIZE, 1, &how);
    if (fd < 0) return -1;
    void *m = mmap(0, PC_BW_MAP_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (m == MAP_FAILED) { close(fd); return -1; }
    p->map_fd = fd;
    p->srv_map = m;
    p->map_len = PC_BW_MAP_SIZE;
    return 0;
}

static void close_conn(bd_conn_t *c);

/* fds 中仍 >= 0 的项在本函数末尾统一关闭；接管方须把对应项置 -1 */
static void handle_frame(bd_conn_t *c, pc_bw_hdr_t *h, int *fds, uint32_t nfds) {
    switch (h->type) {
    case PC_BW_OPEN: {
        if (c->kind != CK_UNKNOWN) break;
        int32_t vpid;
        uint32_t vuid;
        lookup_vpid(c->peer_pid, &vpid, &vuid);
        pc_binder_proc_t *p = bd_proc_create(c->fd, c->peer_pid, vuid, vpid);
        if (!p || create_mapfd(p) != 0) {
            if (p) { p->used = 0; if (g_bd_stats.procs) g_bd_stats.procs--; }
            reply_status(c->fd, h, -ENOMEM, PC_BW_ERROR);
            break;
        }
        c->kind = CK_PROC;
        c->proc = p;
        pc_bw_hdr_t r = *h;
        r.type = PC_BW_OPEN_OK;
        r.status = 0;
        r.proc_id = p->id;
        int mf = p->map_fd;
        send_hdr(c->fd, &r, &mf, 1);
        break;
    }
    case PC_BW_ATTACH: {
        pc_binder_proc_t *p = bd_proc_by_id(h->proc_id);
        struct stat st;
        /* arena memfd 尺寸不足会让后续访问触发 SIGBUS，必须先校验 */
        if (c->kind != CK_UNKNOWN || !p || nfds != 1 || p->nthreads >= BD_MAX_THREADS ||
            fstat(fds[0], &st) != 0 || st.st_size < (off_t)PC_BW_ARENA_SIZE) {
            reply_status(c->fd, h, -EINVAL, PC_BW_ERROR);
            break;
        }
        bd_thread_t *t = calloc(1, sizeof *t);
        if (!t) { reply_status(c->fd, h, -ENOMEM, PC_BW_ERROR); break; }
        t->used = 1;
        t->fd = c->fd;
        t->tid = (int32_t)h->tid;
        t->arena = mmap(0, PC_BW_ARENA_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fds[0], 0);
        t->proc = p;
        if (t->arena == MAP_FAILED) { free(t); reply_status(c->fd, h, -ENOMEM, PC_BW_ERROR); break; }
        t->arena_fd = fds[0];
        fds[0] = -1;
        p->threads[p->nthreads++] = t;
        c->kind = CK_THREAD;
        c->thr = t;
        c->proc = p;
        break;
    }
    case PC_BW_MMAP: {
        pc_binder_proc_t *p = c->proc ? c->proc : bd_proc_by_id(h->proc_id);
        if (p) {
            p->guest_map_base = h->arg0;
            if (h->arg1 && h->arg1 <= PC_BW_MAP_SIZE) p->map_len = (uint32_t)h->arg1;
        }
        break;
    }
    case PC_BW_SET_CTX_MGR: {
        bd_thread_t *t = c->thr;
        int32_t st = 0;
        if (!t) st = -EINVAL;
        else if (bd_ctxmgr && bd_ctxmgr != t->proc) st = -EBUSY;
        else {
            bd_ctxmgr = t->proc;
            bd_ctxmgr_node = bd_node_get(t->proc, 0, 0, (uint32_t)h->arg0, 1);
        }
        reply_status(c->fd, h, st, PC_BW_READ_DONE);
        break;
    }
    case PC_BW_SET_MAX_THREADS:
        if (c->thr) c->thr->proc->max_threads = (uint32_t)h->arg0;
        reply_status(c->fd, h, 0, PC_BW_READ_DONE);
        break;
    case PC_BW_FREEZE:
        reply_status(c->fd, h, bd_freeze(c->proc, &h->arg0, 12), PC_BW_READ_DONE);
        break;
    case PC_BW_FROZEN_INFO:
        reply_status(c->fd, h, 0, PC_BW_READ_DONE);
        break;
    case PC_BW_THREAD_EXIT:
        reply_status(c->fd, h, 0, PC_BW_READ_DONE);
        break;
    case PC_BW_STATS: {
        reply_status(c->fd, h, 0, PC_BW_STATS); /* 计数经 SIGUSR1 写出的 binderd.json 读取 */
        break;
    }
    case PC_BW_WRITE_READ: {
        bd_thread_t *t = c->thr;
        if (!t) { reply_status(c->fd, h, -EINVAL, PC_BW_ERROR); break; }
        uint64_t doff = h->arg1; /* 事务数据区在 arena 中的起点 */
        /* BC 流只能占 arena 前半（后半放 BR 流），数据区起点须在其后且不越界 */
        if (h->write_len > PC_BW_ARENA_SIZE / 2 ||
            (h->write_len && (doff < h->write_len || doff > PC_BW_ARENA_SIZE))) {
            reply_status(c->fd, h, -EINVAL, PC_BW_ERROR);
            break;
        }
        t->waiting = 1;
        t->req = *h;
        if (h->write_len) {
            int w = bd_handle_write(t, t->arena, h->write_len, t->arena + doff, PC_BW_ARENA_SIZE - doff, fds, nfds);
            if (w) {
                reply_status(c->fd, h, w, PC_BW_ERROR);
                t->waiting = 0;
                bd_deliver_pending(t->proc);
                break;
            }
        }
        /* 没有立即产生的输出时也要回复（空读），否则阻塞读的客户端可用 read_size=0 仅写 */
        if (t->out_len == 0 && h->read_cap == 0) {
            bd_reply_thread(t);
        } else if (t->out_len > 0) {
            bd_reply_thread(t);
        }
        /* 否则保持等待，直到有事务投递 */
        /* 本帧可能让某个 looper 变为空闲（回复完毕 / 进入读等待），派发排队事务 */
        bd_deliver_pending(t->proc);
        break;
    }
    default:
        break;
    }
    /* 未被事务或线程接管的 fd（含各类失败路径）在此关闭 */
    for (uint32_t i = 0; i < nfds; i++)
        if (fds[i] >= 0) close(fds[i]);
}

static void destroy_proc(pc_binder_proc_t *p) {
    if (!p || !p->used) return;
    bd_txn_proc_died(p);
    bd_death_proc_died(p);
    bd_death_cleanup_proc(p);
    for (int i = 0; i < p->nthreads; i++) {
        bd_thread_t *t = p->threads[i];
        if (!t) continue;
        for (uint32_t k = 0; k < t->out_nfds; k++) close(t->out_fds[k]);
        if (t->arena && t->arena != MAP_FAILED) munmap(t->arena, PC_BW_ARENA_SIZE);
        if (t->arena_fd >= 0) close(t->arena_fd);
        for (int j = 0; j < BD_MAX_CONN; j++)
            if (g_conns[j].thr == t) {
                epoll_ctl(g_ep, EPOLL_CTL_DEL, g_conns[j].fd, 0);
                close(g_conns[j].fd);
                memset(&g_conns[j], 0, sizeof g_conns[j]);
            }
        free(t);
    }
    bd_buf_t *b = p->bufs;
    while (b) { bd_buf_t *n = b->next; bd_buf_destroy(b); b = n; }
    p->bufs = 0;
    if (p->srv_map) munmap(p->srv_map, PC_BW_MAP_SIZE);
    if (p->map_fd >= 0) close(p->map_fd);
    p->used = 0;
    if (g_bd_stats.procs) g_bd_stats.procs--;
}

static void close_conn(bd_conn_t *c) {
    if (c->kind == CK_PROC && c->proc) destroy_proc(c->proc);
    else if (c->kind == CK_THREAD && c->thr && c->proc && c->proc->used) {
        /* 线程连接关闭：从进程线程表移除 */
        pc_binder_proc_t *p = c->proc;
        for (int i = 0; i < p->nthreads; i++)
            if (p->threads[i] == c->thr) {
                for (int j = i; j < p->nthreads - 1; j++) p->threads[j] = p->threads[j + 1];
                p->nthreads--;
                break;
            }
        bd_thread_t *t = c->thr;
        for (uint32_t k = 0; k < t->out_nfds; k++) close(t->out_fds[k]);
        if (t->arena && t->arena != MAP_FAILED) munmap(t->arena, PC_BW_ARENA_SIZE);
        if (t->arena_fd >= 0) close(t->arena_fd);
        free(t);
    }
    epoll_ctl(g_ep, EPOLL_CTL_DEL, c->fd, 0);
    close(c->fd);
    memset(c, 0, sizeof *c);
}

static void write_stats_file(void) {
    char path[512], tmp[520], js[512];
    snprintf(path, sizeof path, "%s/../diag/binderd.json", g_run);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    bd_stats_json(js, sizeof js);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return;
    (void)!write(fd, js, strlen(js));
    close(fd);
    rename(tmp, path);
}

static const char *opt(const char *a, const char *k) {
    size_t n = strlen(k);
    return strncmp(a, k, n) == 0 ? a + n : 0;
}

int main(int argc, char **argv) {
    const char *run = 0, *vfd = 0;
    int dbg = 0;
    for (int i = 1; i < argc; i++) {
        const char *v;
        if ((v = opt(argv[i], "--run="))) run = v;
        else if ((v = opt(argv[i], "--vpid-fd="))) vfd = v;
        else if (strcmp(argv[i], "--debuggable") == 0) dbg = 1;
    }
    if (!run) { fprintf(stderr, "usage: binderd --run=<dir> [--vpid-fd=N]\n"); return 2; }
    pc_common_page_init();
    pc_shm_set_debuggable(dbg);
    snprintf(g_run, sizeof g_run, "%s", run);
    if (vfd) {
        int fd = atoi(vfd);
        size_t ps = (size_t)sysconf(_SC_PAGESIZE);
        size_t sz = (sizeof(pc_vpid_table_t) + ps - 1) & ~(ps - 1);
        void *m = mmap(0, sz, PROT_READ, MAP_SHARED, fd, 0);
        if (m != MAP_FAILED) g_vpid = m;
    }
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sig;
    sigaction(SIGUSR1, &sa, 0);
    sigaction(SIGTERM, &sa, 0);
    sigaction(SIGINT, &sa, 0);
    /* App(ART) 线程屏蔽了 SIGUSR1，子进程会继承屏蔽字，导致 kill -USR1 一直挂起；装好处理函数后清空 */
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, 0);

    char path[512];
    snprintf(path, sizeof path, "%s/" PC_POLY_SOCK_BINDERD, g_run);
    unlink(path);
    int ls = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (ls < 0) return 1;
    struct sockaddr_un sa_un;
    memset(&sa_un, 0, sizeof sa_un);
    sa_un.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof sa_un.sun_path) { fprintf(stderr, "binderd: socket path too long"); return 1; } /* 防止宿主 gcc 误报截断 */
    memcpy(sa_un.sun_path, path, strlen(path) + 1);
    umask(0077);
    if (bind(ls, (struct sockaddr *)&sa_un, sizeof sa_un) != 0 || listen(ls, 64) != 0) {
        perror("binderd bind");
        return 1;
    }
    chmod(path, 0600);
    g_ep = epoll_create1(EPOLL_CLOEXEC);
    struct epoll_event ev = { .events = EPOLLIN, .data.fd = ls };
    epoll_ctl(g_ep, EPOLL_CTL_ADD, ls, &ev);
    bd_conn_t *lc = conn_add(ls, CK_LISTEN);
    (void)lc;

    while (!g_stop) {
        if (g_dump) { g_dump = 0; write_stats_file(); }
        struct epoll_event evs[32];
        int n = epoll_wait(g_ep, evs, 32, 500);
        for (int i = 0; i < n; i++) {
            int fd = evs[i].data.fd;
            if (fd == ls) {
                for (;;) {
                    struct sockaddr_un pa;
                    socklen_t pl = sizeof pa;
                    int c = accept4(ls, (struct sockaddr *)&pa, &pl, SOCK_CLOEXEC | SOCK_NONBLOCK);
                    if (c < 0) break;
                    struct ucred cr;
                    socklen_t cl = sizeof cr;
                    bd_conn_t *cc = conn_add(c, CK_UNKNOWN);
                    if (!cc) { close(c); continue; }
                    cc->kind = CK_UNKNOWN;
                    if (getsockopt(c, SOL_SOCKET, SO_PEERCRED, &cr, &cl) == 0) {
                        cc->peer_pid = cr.pid;
                        cc->peer_uid = cr.uid;
                        if (cr.uid != getuid()) { close(c); memset(cc, 0, sizeof *cc); continue; }
                    }
                    struct epoll_event ce = { .events = EPOLLIN | EPOLLRDHUP, .data.fd = c };
                    epoll_ctl(g_ep, EPOLL_CTL_ADD, c, &ce);
                }
                continue;
            }
            bd_conn_t *c = conn_of(fd);
            if (!c) continue;
            pc_bw_hdr_t h;
            int fds[BD_MAX_FDS];
            uint32_t nfds = 0;
            int r = recv_hdr(fd, &h, fds, &nfds);
            if (r <= 0) {
                /* -2 为坏帧：关闭连接让对端立即得到错误，而不是静默丢弃后一直等待 */
                if (r == -1 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
                close_conn(c);
                continue;
            }
            handle_frame(c, &h, fds, nfds);
        }
    }
    unlink(path);
    return 0;
}
