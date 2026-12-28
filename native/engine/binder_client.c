/* PhantomCore M4 客户端：把 Guest 的 /dev/binder 访问转成 binderd 帧。
 *  - openat("/dev/binder")：连接 files/run/binderd.sock，发 PC_BW_OPEN，保存 map memfd，
 *    把进程控制 socket 作为 binder fd 返回（servicemanager 要对它 epoll）。
 *  - mmap(binder_fd, ..., MAP_PRIVATE|MAP_NORESERVE)：映射 map memfd。
 *  - 每个线程首次 ioctl 时建立线程连接与 arena（PC_BW_ATTACH）。
 *  - BINDER_WRITE_READ = 一帧请求 + 阻塞收一帧应答。 */
#include <asm/unistd.h>
#include <linux/fcntl.h>
#include <linux/android/binder.h>
#include <linux/net.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include "raw.h"
#include "pc/pc_binder_wire.h"
#include "pc/pc_ctl.h"
#include "pc/pc_gfx.h"

#define PC_MAX_BPROC 4
#define PC_MAX_BTHR 32

typedef struct bproc {
    int used;
    int sock;          /* 进程控制 socket（cloaked） */
    int map_fd;        /* map memfd（cloaked） */
    uint32_t proc_id;
    uint64_t guest_base;
    uint32_t map_len;
    void *eng_map;     /* 引擎 RW 映射 */
    void *guest_map;   /* Guest 只读映射 */
} bproc_t;

typedef struct bthr {
    int used;
    int tid;
    int sock;
    void *arena;
    uint32_t proc_id;
} bthr_t;

static bproc_t g_bp[PC_MAX_BPROC];
static bthr_t g_bt[PC_MAX_BTHR];
static _Atomic int g_bt_claim[PC_MAX_BTHR]; /* 槽位占用：多个线程同时建连时用 CAS 抢占 */

static long unix_connect(const char *path) {
    long fd = pc_sys3(__NR_socket, AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0) return fd;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    pc_strlcpy(sa.sun_path, path, sizeof sa.sun_path);
    long r = pc_sys3(__NR_connect, fd, &sa, sizeof sa);
    if (r < 0) { pc_sys1(__NR_close, fd); return r; }
    return pc_cloak_fd(fd);
}

/* 发送一帧，可附带 fd */
static long send_frame(int sock, pc_bw_hdr_t *h, const int *fds, uint32_t nfds) {
    /* n_fds 必须等于实际附带的 fd 数，否则 binderd 整帧丢弃（带 fd 的事务会一直等不到应答） */
    h->n_fds = nfds;
    struct iovec iov = { h, sizeof *h };
    char cbuf[CMSG_SPACE(PC_BW_MAX_FDS * sizeof(int))];
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    if (nfds) {
        if (nfds > PC_BW_MAX_FDS) return -EINVAL;
        msg.msg_control = cbuf;
        msg.msg_controllen = CMSG_SPACE(nfds * sizeof(int));
        struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(nfds * sizeof(int));
        memcpy(CMSG_DATA(c), fds, nfds * sizeof(int));
    }
    return pc_sys3(__NR_sendmsg, sock, &msg, MSG_NOSIGNAL);
}

static void close_fds(const int *fds, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) pc_sys1(__NR_close, fds[i]);
}

/* 取出全部 SCM_RIGHTS fd，最多 cap 个；超出部分直接关闭并返回 1 */
static int collect_fds(struct msghdr *msg, int *fds, uint32_t *nfds, uint32_t cap) {
    int excess = 0;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(msg); c; c = CMSG_NXTHDR(msg, c)) {
        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) continue;
        uint32_t n = (uint32_t)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
        for (uint32_t i = 0; i < n; i++) {
            int fd;
            memcpy(&fd, CMSG_DATA(c) + i * sizeof(int), sizeof fd);
            if (*nfds < cap) fds[(*nfds)++] = fd;
            else { pc_sys1(__NR_close, fd); excess = 1; }
        }
    }
    return excess;
}

static long recv_frame(int sock, pc_bw_hdr_t *h, int *fds, uint32_t *nfds) {
    struct iovec iov = { h, sizeof *h };
    char cbuf[CMSG_SPACE(PC_BW_MAX_FDS * sizeof(int))];
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = cbuf;
    msg.msg_controllen = sizeof cbuf;
    *nfds = 0;
    long r = pc_sys3(__NR_recvmsg, sock, &msg, MSG_CMSG_CLOEXEC);
    if (r <= 0) return r == 0 ? -ECONNRESET : r;
    int excess = collect_fds(&msg, fds, nfds, PC_BW_MAX_FDS);
    if (excess || (msg.msg_flags & MSG_CTRUNC) || (size_t)r < sizeof *h || h->magic != PC_BW_MAGIC ||
        h->version != PC_PROTO_VERSION || h->n_fds != *nfds) {
        close_fds(fds, *nfds);
        *nfds = 0;
        return -EPROTO;
    }
    return 0;
}

static void hdr_init(pc_bw_hdr_t *h, uint16_t type) {
    memset(h, 0, sizeof *h);
    h->magic = PC_BW_MAGIC;
    h->version = PC_PROTO_VERSION;
    h->type = type;
}

static bproc_t *find_bproc(long fd) {
    for (int i = 0; i < PC_MAX_BPROC; i++)
        if (g_bp[i].used && g_bp[i].sock == fd) return &g_bp[i];
    return 0;
}
int pc_binder_is_fd(long fd) { return find_bproc(fd) != 0; }

long pc_binder_open(long flags) {
    (void)flags;
    bproc_t *bp = 0;
    for (int i = 0; i < PC_MAX_BPROC; i++) if (!g_bp[i].used) { bp = &g_bp[i]; break; }
    if (!bp) return -EMFILE;
    char path[PC_ENGINE_STR + 32];
    pc_sb_t sb;
    pc_sb_init(&sb, path, sizeof path);
    pc_sb_str(&sb, g_pc.run_dir);
    pc_sb_str(&sb, "/" PC_POLY_SOCK_BINDERD);
    long s = unix_connect(path);
    if (s < 0) return s;
    pc_bw_hdr_t h;
    hdr_init(&h, PC_BW_OPEN);
    h.proc_id = 0;
    h.tid = (uint32_t)pc_sys0(__NR_gettid);
    long r = send_frame((int)s, &h, 0, 0);
    int fds[PC_BW_MAX_FDS];
    uint32_t nf = 0;
    if (r >= 0) r = recv_frame((int)s, &h, fds, &nf);
    if (r < 0 || h.type != PC_BW_OPEN_OK || h.status != 0 || nf != 1) {
        for (uint32_t i = 0; i < nf; i++) pc_sys1(__NR_close, fds[i]);
        pc_sys1(__NR_close, s);
        return r < 0 ? r : -EPROTO;
    }
    memset(bp, 0, sizeof *bp);
    bp->used = 1;
    bp->sock = (int)s;
    bp->map_fd = (int)pc_cloak_fd(fds[0]);
    bp->proc_id = h.proc_id;
    /* Guest 看到的 binder fd 不能是 cloaked 区间，否则 Guest close 会被拒；
     * 这里把 socket 复制到普通低位 fd 返回，cloaked 副本保留给引擎。 */
    long low = pc_sys3(__NR_fcntl, s, F_DUPFD, 0);
    if (low < 0) { bp->used = 0; return low; }
    /* 记录：find_bproc 按 sock 匹配；Guest 持有 low，引擎持有 s。两者指向同一 socket。 */
    bp->guest_base = (uint64_t)low; /* 暂存 Guest fd 号 */
    return low;
}

/* Guest fd -> bproc：Guest 拿到的是 low fd，需要按"同一文件描述"匹配。
 * 简化：用 kcmp 不可用时，比较 /proc/self/fd 链接目标。 */
static bproc_t *find_bproc_guest(long fd) {
    fd = (int32_t)fd; /* fd 是 int，高 32 位不可信 */
    bproc_t *bp = find_bproc(fd);
    if (bp) return bp;
    char a[64], b[64], la[128], lb[128];
    pc_sb_t sb;
    pc_sb_init(&sb, a, sizeof a);
    pc_sb_str(&sb, "/proc/self/fd/");
    pc_sb_i64(&sb, fd);
    long na = pc_sys4(__NR_readlinkat, -100, a, la, sizeof la - 1);
    if (na <= 0) return 0;
    la[na] = 0;
    for (int i = 0; i < PC_MAX_BPROC; i++) {
        if (!g_bp[i].used) continue;
        pc_sb_init(&sb, b, sizeof b);
        pc_sb_str(&sb, "/proc/self/fd/");
        pc_sb_i64(&sb, g_bp[i].sock);
        long nb = pc_sys4(__NR_readlinkat, -100, b, lb, sizeof lb - 1);
        if (nb <= 0) continue;
        lb[nb] = 0;
        if (strcmp(la, lb) == 0) return &g_bp[i];
    }
    return 0;
}

long pc_binder_mmap(const uint64_t a[6]) {
    long fd = (int32_t)a[4]; /* 匿名映射的 fd=-1 可能是 0x00000000ffffffff */
    bproc_t *bp = fd >= 0 ? find_bproc_guest(fd) : 0;
    if (!bp) {
        /* 非 binder 的 MAP_PRIVATE|MAP_NORESERVE 映射：直通 */
        return pc_sys6(__NR_mmap, a[0], a[1], a[2], a[3], a[4], a[5]);
    }
    size_t len = (size_t)a[1];
    if (len > PC_BW_MAP_SIZE) len = PC_BW_MAP_SIZE;
    long m = pc_sys6(__NR_mmap, a[0], len, PROT_READ, MAP_SHARED | (a[3] & MAP_FIXED), bp->map_fd, 0);
    if (pc_is_err(m)) return m;
    long e = pc_sys6(__NR_mmap, 0, PC_BW_MAP_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, bp->map_fd, 0);
    if (pc_is_err(e)) return e;
    bp->guest_map = (void *)m;
    bp->eng_map = (void *)e;
    bp->guest_base = (uint64_t)m;
    bp->map_len = (uint32_t)len;
    pc_bw_hdr_t h;
    hdr_init(&h, PC_BW_MMAP);
    h.proc_id = bp->proc_id;
    h.arg0 = (uint64_t)m;
    h.arg1 = len;
    send_frame(bp->sock, &h, 0, 0);
    return m;
}

static bthr_t *thread_conn(bproc_t *bp) {
    int tid = (int)pc_sys0(__NR_gettid);
    for (int i = 0; i < PC_MAX_BTHR; i++)
        if (g_bt[i].used && g_bt[i].tid == tid && g_bt[i].proc_id == bp->proc_id) return &g_bt[i];
    bthr_t *t = 0;
    for (int i = 0; i < PC_MAX_BTHR; i++) {
        int expect = 0;
        if (atomic_compare_exchange_strong(&g_bt_claim[i], &expect, 1)) { t = &g_bt[i]; break; }
    }
    if (!t) return 0;
    char path[PC_ENGINE_STR + 32];
    pc_sb_t sb;
    pc_sb_init(&sb, path, sizeof path);
    pc_sb_str(&sb, g_pc.run_dir);
    pc_sb_str(&sb, "/" PC_POLY_SOCK_BINDERD);
    long s = unix_connect(path);
    if (s < 0) goto fail;
    long arena = pc_shm_engine("pc-arena", O_CLOEXEC);
    if (arena < 0) { pc_sys1(__NR_close, s); goto fail; }
    pc_sys2(__NR_ftruncate, arena, PC_BW_ARENA_SIZE);
    long am = pc_sys6(__NR_mmap, 0, PC_BW_ARENA_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, arena, 0);
    if (pc_is_err(am)) { pc_sys1(__NR_close, arena); pc_sys1(__NR_close, s); goto fail; }
    pc_bw_hdr_t h;
    hdr_init(&h, PC_BW_ATTACH);
    h.proc_id = bp->proc_id;
    h.tid = (uint32_t)tid;
    h.n_fds = 1;
    int afd = (int)arena;
    long r = send_frame((int)s, &h, &afd, 1);
    pc_sys1(__NR_close, arena);
    if (r < 0) { pc_sys1(__NR_close, s); goto fail; }
    t->used = 1;
    t->tid = tid;
    t->sock = (int)s;
    t->arena = (void *)am;
    t->proc_id = bp->proc_id;
    return t;
fail:
    atomic_store(&g_bt_claim[t - g_bt], 0);
    return 0;
}

/* 把 BC 流里事务的数据从 Guest 映射复制进 arena（紧随 BC 流之后） */
static long pack_writes(const uint8_t *wbuf, size_t wlen, uint8_t *arena, size_t *out_len,
                        int *sfds, uint32_t *nsfds) {
    *nsfds = 0;
    if (wlen > PC_BW_ARENA_SIZE / 2) return -EINVAL;
    memcpy(arena, wbuf, wlen);
    size_t tail = (wlen + 7) & ~(size_t)7;
    size_t p = 0;
    while (p + 4 <= wlen) {
        uint32_t cmd;
        memcpy(&cmd, wbuf + p, 4);
        p += 4;
        size_t sz = _IOC_SIZE(cmd);
        if (sz > wlen - p) return -EINVAL;
        if (cmd == BC_TRANSACTION || cmd == BC_REPLY) {
            struct binder_transaction_data tr;
            if (sz < sizeof tr) return -EINVAL;
            memcpy(&tr, wbuf + p, sizeof tr);
            if (tr.data_size > PC_BW_MAP_SIZE || tr.offsets_size > PC_BW_MAP_SIZE) return -ENOSPC;
            if (tr.offsets_size & 7u) return -EINVAL;
            size_t need = (size_t)tr.data_size + (size_t)tr.offsets_size;
            if (tail + need + 16 > PC_BW_ARENA_SIZE) return -ENOSPC;
            /* 出向事务的数据在发送方自己的堆/栈上（libbinder Parcel 的 mData/mObjects），
             * 不在 binder 映射区里；引擎与 Guest 同一地址空间，直接按指针拷贝。 */
            if (tr.data_size)
                memcpy(arena + tail, (const void *)(uintptr_t)tr.data.ptr.buffer, (size_t)tr.data_size);
            if (tr.offsets_size)
                memcpy(arena + tail + tr.data_size, (const void *)(uintptr_t)tr.data.ptr.offsets,
                       (size_t)tr.offsets_size);
            /* 收集事务里的 fd 对象，按出现顺序随帧以 SCM_RIGHTS 发给 binderd */
            {
                const uint8_t *d = arena + tail;
                for (uint64_t k = 0; k + 8 <= tr.offsets_size; k += 8) {
                    uint64_t oo;
                    memcpy(&oo, d + tr.data_size + k, 8);
                    if (oo > tr.data_size || tr.data_size - oo < sizeof(struct binder_fd_object)) continue;
                    struct binder_object_header oh;
                    memcpy(&oh, d + oo, sizeof oh);
                    if (oh.type == BINDER_TYPE_FD) {
                        uint32_t v;
                        memcpy(&v, d + oo + 8, 4);
                        if (*nsfds >= PC_BW_MAX_FDS) return -EINVAL;
                        sfds[(*nsfds)++] = (int)v;
                    }
                }
            }
            tail += (need + 7) & ~(size_t)7;
        }
        p += sz;
    }
    *out_len = tail;
    return 0;
}

/* [addr, addr+len) 是否整个落在以 base 为起点的事务区内；是则给出偏移 */
static int in_map(uint64_t addr, uint64_t len, uint64_t base, uint64_t *off) {
    if (addr < base || addr - base > PC_BW_MAP_SIZE || len > PC_BW_MAP_SIZE - (addr - base)) return 0;
    *off = addr - base;
    return 1;
}

/* 应答：把 BR 流复制到 Guest 读缓冲；BR 中引用的缓冲已由 binderd 写入 map memfd。
 * 本函数返回前关闭收到的全部 fd（交给 Guest 的是副本）。 */
static long unpack_reads(bproc_t *bp, bthr_t *t, const pc_bw_hdr_t *h, uint8_t *rbuf, size_t rcap,
                         const int *fds, uint32_t nfds) {
    if (h->read_off > PC_BW_ARENA_SIZE || h->read_len > PC_BW_ARENA_SIZE - h->read_off) {
        close_fds(fds, nfds);
        return -EPROTO;
    }
    size_t n = h->read_len;
    if (n > rcap) n = rcap;
    memcpy(rbuf, (char *)t->arena + h->read_off, n);
    /* 回填 fd：BR 流中的 BINDER_TYPE_FD 对象，其 fd 字段替换为本进程新 fd */
    uint32_t fi = 0;
    size_t p = 0;
    while (p + 4 <= n) {
        uint32_t cmd;
        memcpy(&cmd, rbuf + p, 4);
        p += 4;
        size_t sz = _IOC_SIZE(cmd);
        if (sz > n - p) break;
        if (cmd == BR_TRANSACTION || cmd == BR_REPLY || cmd == BR_TRANSACTION_SEC_CTX) {
            struct binder_transaction_data tr;
            if (sz < sizeof tr) break;
            memcpy(&tr, rbuf + p, sizeof tr); /* secctx 变体以 transaction_data 开头 */
            uint64_t ooff, doff;
            if (bp->eng_map && in_map(tr.data.ptr.offsets, tr.offsets_size, bp->guest_base, &ooff) &&
                in_map(tr.data.ptr.buffer, tr.data_size, bp->guest_base, &doff)) {
                for (uint64_t k = 0; k + 8 <= tr.offsets_size; k += 8) {
                    uint64_t oo;
                    memcpy(&oo, (char *)bp->eng_map + ooff + k, 8);
                    if (oo > tr.data_size || tr.data_size - oo < sizeof(struct binder_fd_object)) continue;
                    struct binder_object_header oh;
                    memcpy(&oh, (char *)bp->eng_map + doff + oo, sizeof oh);
                    if (oh.type == BINDER_TYPE_FD && fi < nfds) {
                        long nfd = pc_sys3(__NR_fcntl, fds[fi], F_DUPFD_CLOEXEC, 0);
                        uint32_t v = nfd < 0 ? (uint32_t)-1 : (uint32_t)nfd;
                        /* binder_fd_object.fd 位于偏移 8 */
                        memcpy((char *)bp->eng_map + doff + oo + 8, &v, 4);
                        fi++;
                    }
                }
            }
        }
        p += sz;
    }
    close_fds(fds, nfds);
    return (long)n;
}

static long simple_cmd(bproc_t *bp, uint16_t type, void *arg, uint64_t a0) {
    bthr_t *t = thread_conn(bp);
    if (!t) return -ENOMEM;
    pc_bw_hdr_t h;
    hdr_init(&h, type);
    h.proc_id = bp->proc_id;
    h.tid = (uint32_t)t->tid;
    h.arg0 = a0;
    long r = send_frame(t->sock, &h, 0, 0);
    if (r < 0) return r;
    int fds[PC_BW_MAX_FDS];
    uint32_t nf = 0;
    r = recv_frame(t->sock, &h, fds, &nf);
    for (uint32_t i = 0; i < nf; i++) pc_sys1(__NR_close, fds[i]);
    if (r < 0) return r;
    (void)arg;
    return h.status;
}

long pc_binder_ioctl(long fd, unsigned long cmd, void *arg) {
    fd = (int32_t)fd;
    /* 内核按 unsigned int 取 cmd；bionic ioctl() 的 request 是 int，bit31 置位的命令可能被符号扩展 */
    cmd = (uint32_t)cmd;
    bproc_t *bp = find_bproc_guest(fd);
    if (!bp) return pc_sys3(__NR_ioctl, fd, cmd, arg);
    switch (cmd) {
    case BINDER_VERSION: {
        struct binder_version *v = arg;
        if (!v) return -EFAULT;
        v->protocol_version = 8;
        return 0;
    }
    case BINDER_SET_MAX_THREADS:
        return simple_cmd(bp, PC_BW_SET_MAX_THREADS, arg, arg ? *(uint32_t *)arg : 0);
    case BINDER_SET_CONTEXT_MGR:
        return simple_cmd(bp, PC_BW_SET_CTX_MGR, arg, 0);
    case BINDER_SET_CONTEXT_MGR_EXT:
        return simple_cmd(bp, PC_BW_SET_CTX_MGR, arg, arg ? ((struct flat_binder_object *)arg)->flags : 0);
    case BINDER_THREAD_EXIT:
        return simple_cmd(bp, PC_BW_THREAD_EXIT, arg, 0);
    case BINDER_ENABLE_ONEWAY_SPAM_DETECTION:
        return 0;
    case BINDER_FREEZE:
        return simple_cmd(bp, PC_BW_FREEZE, arg, 0);
    case BINDER_GET_FROZEN_INFO:
        return simple_cmd(bp, PC_BW_FROZEN_INFO, arg, 0);
    case BINDER_WRITE_READ: {
        struct binder_write_read *bwr = arg;
        if (!bwr) return -EFAULT;
        bthr_t *t = thread_conn(bp);
        if (!t) return -ENOMEM;
        size_t wl = 0;
        int sfds[PC_BW_MAX_FDS];
        uint32_t nsfds = 0;
        long r = pack_writes((const uint8_t *)(uintptr_t)bwr->write_buffer, (size_t)bwr->write_size,
                             t->arena, &wl, sfds, &nsfds);
        if (r) return r;
        pc_bw_hdr_t h;
        hdr_init(&h, PC_BW_WRITE_READ);
        h.proc_id = bp->proc_id;
        h.tid = (uint32_t)t->tid;
        h.write_len = (uint32_t)bwr->write_size;
        h.arg0 = wl; /* arena 中有效长度 */
        h.read_cap = (uint32_t)bwr->read_size;
        /* BC 流之后的数据起点 */
        h.arg1 = (bwr->write_size + 7) & ~(uint64_t)7;
        r = send_frame(t->sock, &h, sfds, nsfds);
        if (r < 0) return r;
        int fds[PC_BW_MAX_FDS];
        uint32_t nf = 0;
        for (;;) {
            r = recv_frame(t->sock, &h, fds, &nf);
            if (r < 0) return r;
            if (h.type == PC_BW_WORK) { for (uint32_t i = 0; i < nf; i++) pc_sys1(__NR_close, fds[i]); continue; }
            break;
        }
        if (h.status < 0) {
            for (uint32_t i = 0; i < nf; i++) pc_sys1(__NR_close, fds[i]);
            return h.status;
        }
        long n = unpack_reads(bp, t, &h, (uint8_t *)(uintptr_t)bwr->read_buffer, (size_t)bwr->read_size, fds, nf);
        if (n < 0) return n;
        bwr->write_consumed = bwr->write_size;
        bwr->read_consumed = (binder_size_t)n;
        return 0;
    }
    default:
        return -EINVAL;
    }
}

void pc_binder_after_fork(void) {
    for (int i = 0; i < PC_MAX_BPROC; i++) {
        if (!g_bp[i].used) continue;
        pc_sys1(__NR_close, g_bp[i].sock);
        pc_sys1(__NR_close, g_bp[i].map_fd);
        g_bp[i].used = 0;
    }
    for (int i = 0; i < PC_MAX_BTHR; i++) {
        if (!g_bt[i].used) continue;
        pc_sys1(__NR_close, g_bt[i].sock);
        g_bt[i].used = 0;
    }
    for (int i = 0; i < PC_MAX_BTHR; i++) atomic_store(&g_bt_claim[i], 0);
}

/* /dev/pc_fb0：向监督进程要 fb memfd */
long pc_fb_open(long flags) {
    (void)flags;
    char path[PC_ENGINE_STR + 32];
    pc_sb_t sb;
    pc_sb_init(&sb, path, sizeof path);
    pc_sb_str(&sb, g_pc.run_dir);
    pc_sb_str(&sb, "/" PC_POLY_SOCK_CTL);
    long s = unix_connect(path);
    if (s < 0) return s;
    struct { uint32_t magic; uint16_t version, cmd; uint32_t len; int32_t status; } h;
    memset(&h, 0, sizeof h);
    h.magic = PC_CTL_MAGIC;
    h.version = PC_PROTO_VERSION;
    h.cmd = 4; /* PC_CTL_GET_FB */
    struct iovec iov = { &h, sizeof h };
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    long r = pc_sys3(__NR_sendmsg, s, &msg, MSG_NOSIGNAL);
    int fbfd = -1;
    if (r >= 0) {
        char cbuf[CMSG_SPACE(sizeof(int))];
        memset(&msg, 0, sizeof msg);
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = cbuf;
        msg.msg_controllen = sizeof cbuf;
        r = pc_sys3(__NR_recvmsg, s, &msg, MSG_CMSG_CLOEXEC);
        if (r > 0) {
            int got[1];
            uint32_t ngot = 0;
            int excess = collect_fds(&msg, got, &ngot, 1);
            if (ngot && (excess || (msg.msg_flags & MSG_CTRUNC))) { close_fds(got, ngot); r = -EPROTO; }
            else if (ngot) fbfd = got[0];
        }
    }
    pc_sys1(__NR_close, s);
    if (fbfd < 0) return r < 0 ? r : -ENODEV;
    return fbfd;
}
