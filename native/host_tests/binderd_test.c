/* PhantomCore 宿主单测：binderd_test —— 启动宿主架构编译的真实 binderd，用两个假客户端走线上协议。
 * 覆盖：OPEN/ATTACH、设置 context manager、同步事务+回复、事务内传 fd、oneway、
 *       同一写缓冲内多个事务、死亡通知、进程退出清理。 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <poll.h>
#include <unistd.h>
#include <linux/android/binder.h>
#include "pc/pc_binder_wire.h"

static int g_fail = 0, g_cases = 0;
#define CHECK(cond, name) do { g_cases++; if (!(cond)) { g_fail++; printf("FAIL %s (line %d)\n", name, __LINE__); } else printf("ok   %s\n", name); } while (0)

typedef struct client {
    int ctl;
    int thr;
    uint32_t proc_id;
    uint8_t *map;
    uint8_t *arena;
    uint64_t base;
    int32_t tid;
} client_t;

static const char *g_sock;

static int send_frame(int fd, pc_bw_hdr_t *h, const int *fds, uint32_t nfds) {
    struct iovec iov = { h, sizeof *h };
    char cbuf[CMSG_SPACE(PC_BW_MAX_FDS * sizeof(int))];
    struct msghdr m;
    memset(&m, 0, sizeof m);
    m.msg_iov = &iov; m.msg_iovlen = 1;
    h->n_fds = nfds;
    if (nfds) {
        m.msg_control = cbuf;
        m.msg_controllen = CMSG_SPACE(nfds * sizeof(int));
        struct cmsghdr *c = CMSG_FIRSTHDR(&m);
        c->cmsg_level = SOL_SOCKET; c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(nfds * sizeof(int));
        memcpy(CMSG_DATA(c), fds, nfds * sizeof(int));
    }
    return (int)sendmsg(fd, &m, MSG_NOSIGNAL);
}

/* 接收一帧，超时返回 -1 */
static int recv_frame(int fd, pc_bw_hdr_t *h, int *fds, uint32_t *nfds, int timeout_ms) {
    struct pollfd p = { fd, POLLIN, 0 };
    if (poll(&p, 1, timeout_ms) <= 0) return -1;
    struct iovec iov = { h, sizeof *h };
    char cbuf[CMSG_SPACE(PC_BW_MAX_FDS * sizeof(int))];
    struct msghdr m;
    memset(&m, 0, sizeof m);
    m.msg_iov = &iov; m.msg_iovlen = 1;
    m.msg_control = cbuf; m.msg_controllen = sizeof cbuf;
    ssize_t r = recvmsg(fd, &m, MSG_CMSG_CLOEXEC);
    *nfds = 0;
    if (r <= 0) return -1;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
            uint32_t n = (uint32_t)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
            memcpy(fds, CMSG_DATA(c), n * sizeof(int));
            *nfds = n;
        }
    return 0;
}

static void hdr_init(pc_bw_hdr_t *h, uint16_t type) {
    memset(h, 0, sizeof *h);
    h->magic = PC_BW_MAGIC;
    h->version = PC_PROTO_VERSION;
    h->type = type;
}

static int connect_sock(void) {
    int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s", g_sock);
    if (connect(s, (struct sockaddr *)&sa, sizeof sa) != 0) { close(s); return -1; }
    return s;
}

static int memfd(const char *name, size_t sz) {
    int fd = memfd_create(name, MFD_CLOEXEC);
    if (fd >= 0 && ftruncate(fd, (off_t)sz) != 0) { close(fd); return -1; }
    return fd;
}

static int client_open(client_t *c, int32_t tid) {
    memset(c, 0, sizeof *c);
    c->tid = tid;
    c->ctl = connect_sock();
    if (c->ctl < 0) return -1;
    pc_bw_hdr_t h;
    hdr_init(&h, PC_BW_OPEN);
    send_frame(c->ctl, &h, 0, 0);
    int fds[PC_BW_MAX_FDS]; uint32_t nf = 0;
    if (recv_frame(c->ctl, &h, fds, &nf, 3000) < 0 || h.type != PC_BW_OPEN_OK || nf != 1) return -1;
    c->proc_id = h.proc_id;
    c->map = mmap(0, PC_BW_MAP_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fds[0], 0);
    close(fds[0]);
    c->base = 0x7000000000ull + (uint64_t)c->proc_id * 0x1000000ull;
    hdr_init(&h, PC_BW_MMAP);
    h.proc_id = c->proc_id;
    h.arg0 = c->base;
    h.arg1 = PC_BW_MAP_SIZE;
    send_frame(c->ctl, &h, 0, 0);

    c->thr = connect_sock();
    int afd = memfd("arena", PC_BW_ARENA_SIZE);
    c->arena = mmap(0, PC_BW_ARENA_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, afd, 0);
    hdr_init(&h, PC_BW_ATTACH);
    h.proc_id = c->proc_id;
    h.tid = (uint32_t)tid;
    send_frame(c->thr, &h, &afd, 1);
    close(afd);
    usleep(50000);
    return 0;
}

/* 发送 BC 流（数据区紧随其后），等待应答，返回 BR 流长度；br 指向 arena 中的 BR 流 */
static long write_read(client_t *c, const uint8_t *bc, uint32_t bclen, const uint8_t *data, uint32_t dlen,
                       uint32_t read_cap, const int *fds, uint32_t nfds, uint8_t **br, int *rfds, uint32_t *rnfds) {
    memcpy(c->arena, bc, bclen);
    uint32_t doff = (bclen + 7) & ~7u;
    if (dlen) memcpy(c->arena + doff, data, dlen);
    pc_bw_hdr_t h;
    hdr_init(&h, PC_BW_WRITE_READ);
    h.proc_id = c->proc_id;
    h.tid = (uint32_t)c->tid;
    h.write_len = bclen;
    h.arg1 = doff;
    h.read_cap = read_cap;
    send_frame(c->thr, &h, fds, nfds);
    int rf[PC_BW_MAX_FDS]; uint32_t n = 0;
    for (;;) {
        if (recv_frame(c->thr, &h, rf, &n, 3000) < 0) return -1;
        if (h.type == PC_BW_WORK) continue;
        break;
    }
    if (h.status < 0) return h.status;
    *br = c->arena + h.read_off;
    *rnfds = n;
    memcpy(rfds, rf, n * sizeof(int));
    return (long)h.read_len;
}

/* 等待线程上出现可读的 BR（先发一个只读请求） */
static long read_only(client_t *c, uint8_t **br, int *rfds, uint32_t *rnfds) {
    return write_read(c, 0, 0, 0, 0, 4096, 0, 0, br, rfds, rnfds); /* PC_ALLOW:读缓冲容量，与页大小无关 */
}

typedef struct br_item { uint32_t cmd; struct binder_transaction_data tr; uint64_t cookie; } br_item_t;

static int parse_br(const uint8_t *br, long n, br_item_t *out, int cap) {
    long p = 0; int k = 0;
    while (p + 4 <= n && k < cap) {
        uint32_t cmd;
        memcpy(&cmd, br + p, 4);
        p += 4;
        out[k].cmd = cmd;
        uint32_t sz = _IOC_SIZE(cmd);
        if (cmd == BR_TRANSACTION || cmd == BR_REPLY) memcpy(&out[k].tr, br + p, sizeof out[k].tr);
        else if (cmd == BR_TRANSACTION_SEC_CTX) {
            struct binder_transaction_data_secctx sx;
            memcpy(&sx, br + p, sizeof sx);
            out[k].tr = sx.transaction_data;
        } else if (sz == 8) memcpy(&out[k].cookie, br + p, 8);
        p += sz;
        k++;
    }
    return k;
}

static uint32_t put_cmd(uint8_t *bc, uint32_t p, uint32_t cmd, const void *arg, uint32_t sz) {
    memcpy(bc + p, &cmd, 4);
    if (sz) memcpy(bc + p + 4, arg, sz);
    return p + 4 + sz;
}

/* ---- addService 线路回归（真机 addService 返回 -129 的路径） ---- */
static int find_txn(br_item_t *items, int k, uint32_t want) {
    for (int i = 0; i < k; i++) if (items[i].cmd == want) return i;
    return -1;
}

static long read_items(client_t *c, br_item_t *items, int *k, uint8_t **br) {
    int rf[PC_BW_MAX_FDS]; uint32_t rn = 0;
    long n = read_only(c, br, rf, &rn);
    *k = n > 0 ? parse_br(*br, n, items, 16) : 0;
    return n;
}

static void send_txn(client_t *c, uint32_t cmd, uint32_t handle, uint32_t code, const void *data, uint32_t dlen,
                     int with_obj, const uint64_t *free_ptr) {
    uint8_t bc[256], buf[256], *br;
    int rf[PC_BW_MAX_FDS]; uint32_t rn = 0, p = 0;
    struct binder_transaction_data tr;
    memset(&tr, 0, sizeof tr);
    tr.target.handle = handle;
    tr.code = code;
    tr.data_size = dlen;
    tr.offsets_size = with_obj ? 8 : 0;
    memset(buf, 0, sizeof buf);
    memcpy(buf, data, dlen);
    uint32_t total = dlen + (with_obj ? 8 : 0); /* 单个对象放在偏移 0 */
    p = put_cmd(bc, 0, cmd, &tr, sizeof tr);
    if (free_ptr) p = put_cmd(bc, p, BC_FREE_BUFFER, free_ptr, 8);
    write_read(c, bc, p, buf, total, 0, 0, 0, &br, rf, &rn);
}

static int32_t peek32(const client_t *c, uint64_t ptr) {
    int32_t v = 0;
    if (ptr >= c->base) memcpy(&v, c->map + (ptr - c->base), 4);
    return v;
}

static void test_add_service(client_t *sm, client_t *cli) {
    client_t app, cli2;
    br_item_t it[16]; int k, i; uint8_t bc[64], *br; int rf[PC_BW_MAX_FDS]; uint32_t rn, p;
    CHECK(client_open(&app, 300) == 0 && client_open(&cli2, 400) == 0, "addService: app/client2 OPEN+ATTACH");
    p = put_cmd(bc, 0, BC_ENTER_LOOPER, 0, 0);
    write_read(&app, bc, p, 0, 0, 0, 0, 0, &br, rf, &rn);

    struct flat_binder_object obj;
    memset(&obj, 0, sizeof obj);
    obj.hdr.type = BINDER_TYPE_BINDER;
    obj.flags = 0x13;
    obj.binder = 0x5550001000ull;
    obj.cookie = 0x5550002000ull;
    send_txn(&app, BC_TRANSACTION, 0, 3, &obj, sizeof obj, 1, 0);

    uint8_t *rb;
    read_items(sm, it, &k, &rb);
    i = find_txn(it, k, BR_TRANSACTION_SEC_CTX);
    CHECK(i >= 0, "addService: context manager gets BR_TRANSACTION_SEC_CTX");
    if (i < 0) return;
    /* secctx 指针紧跟在 transaction_data 之后 */
    struct binder_transaction_data_secctx sx;
    memset(&sx, 0, sizeof sx);
    for (const uint8_t *q = rb; q < rb + 256; q += 4) {
        uint32_t cmd; memcpy(&cmd, q, 4);
        if (cmd == BR_TRANSACTION_SEC_CTX) { memcpy(&sx, q + 4, sizeof sx); break; }
    }
    CHECK(sx.secctx >= sm->base && !strcmp((const char *)sm->map + (sx.secctx - sm->base), "u:r:shell:s0"),
          "addService: secctx string present");
    struct flat_binder_object got;
    uint64_t bp = it[i].tr.data.ptr.buffer;
    memcpy(&got, sm->map + (bp - sm->base), sizeof got);
    CHECK(got.hdr.type == BINDER_TYPE_HANDLE && got.handle != 0, "addService: binder object translated to handle != 0");
    uint32_t h = got.handle;
    p = put_cmd(bc, 0, BC_ACQUIRE, &h, 4);
    write_read(sm, bc, p, 0, 0, 0, 0, 0, &br, rf, &rn);
    int32_t ok = 0;
    send_txn(sm, BC_REPLY, 0, 0, &ok, 4, 0, &bp);
    read_items(&app, it, &k, &rb);
    CHECK(find_txn(it, k, BR_REPLY) >= 0, "addService: app gets BR_REPLY");

    /* getService：客户端问 context manager，拿到 handle */
    int32_t q = 1;
    send_txn(cli, BC_TRANSACTION, 0, 1, &q, 4, 0, 0);
    read_items(sm, it, &k, &rb);
    i = find_txn(it, k, BR_TRANSACTION_SEC_CTX);
    if (i < 0) { CHECK(0, "getService: request delivered"); return; }
    bp = it[i].tr.data.ptr.buffer;
    struct flat_binder_object ho;
    memset(&ho, 0, sizeof ho);
    ho.hdr.type = BINDER_TYPE_HANDLE;
    ho.handle = h;
    send_txn(sm, BC_REPLY, 0, 0, &ho, sizeof ho, 1, &bp);
    read_items(cli, it, &k, &rb);
    i = find_txn(it, k, BR_REPLY);
    uint32_t ch = 0;
    if (i >= 0) {
        memcpy(&got, cli->map + (it[i].tr.data.ptr.buffer - cli->base), sizeof got);
        if (got.hdr.type == BINDER_TYPE_HANDLE) ch = got.handle;
    }
    CHECK(ch != 0, "getService: client receives handle != 0");
    p = put_cmd(bc, 0, BC_ACQUIRE, &ch, 4);
    write_read(cli, bc, p, 0, 0, 0, 0, 0, &br, rf, &rn);

    /* cli2 同样取得引用 */
    send_txn(&cli2, BC_TRANSACTION, 0, 1, &q, 4, 0, 0);
    read_items(sm, it, &k, &rb);
    i = find_txn(it, k, BR_TRANSACTION_SEC_CTX);
    uint32_t ch2 = 0;
    if (i >= 0) {
        bp = it[i].tr.data.ptr.buffer;
        send_txn(sm, BC_REPLY, 0, 0, &ho, sizeof ho, 1, &bp);
        read_items(&cli2, it, &k, &rb);
        i = find_txn(it, k, BR_REPLY);
        if (i >= 0) {
            memcpy(&got, cli2.map + (it[i].tr.data.ptr.buffer - cli2.base), sizeof got);
            ch2 = got.handle;
        }
    }

    /* 单个 looper、两个并发调用：第二个必须排队，回复不能串台 */
    int32_t a = 101, b = 202;
    send_txn(cli, BC_TRANSACTION, ch, 5, &a, 4, 0, 0);
    send_txn(&cli2, BC_TRANSACTION, ch2, 5, &b, 4, 0, 0);
    int order_ok = 1;
    for (int n = 0; n < 2; n++) {
        read_items(&app, it, &k, &rb);
        i = find_txn(it, k, BR_TRANSACTION);
        int ntx = 0;
        for (int j = 0; j < k; j++) if (it[j].cmd == BR_TRANSACTION) ntx++;
        if (i < 0 || ntx != 1) { order_ok = 0; break; }
        bp = it[i].tr.data.ptr.buffer;
        int32_t v = peek32(&app, bp);
        if (v != (n ? b : a) || it[i].tr.target.ptr != obj.binder || it[i].tr.cookie != obj.cookie) order_ok = 0;
        int32_t rv = v + 1;
        send_txn(&app, BC_REPLY, 0, 0, &rv, 4, 0, &bp);
    }
    CHECK(order_ok, "busy looper: second call queued and delivered after first reply");
    int replies_ok = 1;
    client_t *cs[2] = { cli, &cli2 };
    for (int n = 0; n < 2; n++) {
        read_items(cs[n], it, &k, &rb);
        i = find_txn(it, k, BR_REPLY);
        if (i < 0 || peek32(cs[n], it[i].tr.data.ptr.buffer) != (n ? b : a) + 1) replies_ok = 0;
    }
    CHECK(replies_ok, "busy looper: each caller receives its own reply");
    close(app.thr); close(app.ctl);
    close(cli2.thr); close(cli2.ctl);
    usleep(100000);
}

/* ---- 引用计数 / fd 所有权 / 越界检查回归 ---- */
static const char *g_dir;
static pid_t g_bd;

/* 让 binderd 写出 binderd.json 并读取一个计数 */
static long stat_of(const char *key) {
    char path[300], js[512] = { 0 }, pat[32];
    snprintf(path, sizeof path, "%s/diag/binderd.json", g_dir);
    unlink(path);
    usleep(30000);
    kill(g_bd, SIGUSR1);
    for (int i = 0; i < 100 && access(path, F_OK) != 0; i++) usleep(20000);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = read(fd, js, sizeof js - 1);
    close(fd);
    snprintf(pat, sizeof pat, "\"%s\":", key);
    const char *m = n > 0 ? strstr(js, pat) : 0;
    return m ? atol(m + strlen(pat)) : -1;
}

static int bd_fd_count(void) {
    char path[64];
    usleep(50000);
    snprintf(path, sizeof path, "/proc/%d/fd", (int)g_bd);
    DIR *d = opendir(path);
    if (!d) return -1;
    int n = 0;
    for (struct dirent *e; (e = readdir(d)) != 0;) if (e->d_name[0] != '.') n++;
    closedir(d);
    return n;
}

/* 发一个事务（可带一个位于偏移 0 的对象和随帧 fd），返回 write_read 结果，BR 解析进 it */
static long xact(client_t *c, uint32_t handle, uint32_t flags, const void *obj, uint32_t len, int with_obj,
                 const int *fds, uint32_t nfds, br_item_t *it, int *k) {
    uint8_t bc[128], data[128], *br;
    int rf[PC_BW_MAX_FDS]; uint32_t rn = 0;
    struct binder_transaction_data tr;
    memset(&tr, 0, sizeof tr);
    memset(data, 0, sizeof data);
    memcpy(data, obj, len);
    tr.target.handle = handle;
    tr.code = 9;
    tr.flags = flags;
    tr.data_size = len;
    tr.offsets_size = with_obj ? 8 : 0;
    uint32_t p = put_cmd(bc, 0, BC_TRANSACTION, &tr, sizeof tr);
    long n = write_read(c, bc, p, data, len + (with_obj ? 8 : 0), 0, fds, nfds, &br, rf, &rn);
    *k = n > 0 ? parse_br(br, n, it, 16) : 0;
    return n;
}

static long write_only(client_t *c, const uint8_t *bc, uint32_t p) {
    uint8_t *br; int rf[PC_BW_MAX_FDS]; uint32_t rn = 0;
    return write_read(c, bc, p, 0, 0, 0, 0, 0, &br, rf, &rn);
}

/* 读到一个事务：返回缓冲地址，收到的 fd 写入 *fd */
static uint64_t recv_txn(client_t *c, int *fd) {
    br_item_t it[16]; uint8_t *br; int rf[PC_BW_MAX_FDS]; uint32_t rn = 0;
    long n = read_only(c, &br, rf, &rn);
    int k = n > 0 ? parse_br(br, n, it, 16) : 0;
    int i = find_txn(it, k, BR_TRANSACTION);
    if (fd) *fd = rn ? rf[0] : -1;
    for (uint32_t j = fd ? 1 : 0; j < rn; j++) close(rf[j]);
    return i < 0 ? 0 : it[i].tr.data.ptr.buffer;
}

/* app 把一个新 binder 节点 oneway 发给 context manager，返回 sm 侧缓冲地址与 handle */
static uint64_t pass_node(client_t *app, client_t *sm, uint64_t ptr, uint32_t *handle) {
    br_item_t it[16]; int k;
    struct flat_binder_object obj, got;
    memset(&obj, 0, sizeof obj);
    obj.hdr.type = BINDER_TYPE_BINDER;
    obj.binder = ptr;
    xact(app, 0, TF_ONE_WAY, &obj, sizeof obj, 1, 0, 0, it, &k);
    uint64_t bp = recv_txn(sm, 0);
    if (!bp) return 0;
    memcpy(&got, sm->map + (bp - sm->base), sizeof got);
    *handle = got.handle;
    return bp;
}

static void acquire_and_free(client_t *c, uint32_t h, uint64_t bp) {
    uint8_t bc[64];
    uint32_t p = put_cmd(bc, 0, BC_INCREFS, &h, 4);
    p = put_cmd(bc, p, BC_ACQUIRE, &h, 4);
    p = put_cmd(bc, p, BC_FREE_BUFFER, &bp, 8);
    write_only(c, bc, p);
}

static void release_handle(client_t *c, uint32_t h) {
    uint8_t bc[64];
    uint32_t p = put_cmd(bc, 0, BC_RELEASE, &h, 4);
    p = put_cmd(bc, p, BC_DECREFS, &h, 4);
    write_only(c, bc, p);
}

static void test_refs_fds_bounds(client_t *sm) {
    client_t app;
    br_item_t it[16]; int k; uint8_t bc[128];
    long refs0 = stat_of("refs"), nodes0 = stat_of("nodes");
    int fds_base = bd_fd_count();
    CHECK(client_open(&app, 500) == 0, "regress: app OPEN+ATTACH");

    uint32_t first = 0, h = 0;
    int reuse_ok = 1, count_ok = 1;
    for (int i = 0; i < 20; i++) {
        uint64_t bp = pass_node(&app, sm, 0x6660000000ull + (uint64_t)i * 16, &h);
        if (!bp || !h) { count_ok = 0; break; }
        if (!i) first = h; else if (h != first) reuse_ok = 0;
        acquire_and_free(sm, h, bp);
        if (stat_of("refs") != refs0 + 1) count_ok = 0;
        release_handle(sm, h);
        if (stat_of("refs") != refs0) count_ok = 0;
    }
    CHECK(count_ok, "refs: +1 while held, back to baseline after BC_RELEASE/BC_DECREFS (20 rounds)");
    CHECK(reuse_ok, "refs: freed slot is reused, no duplicate allocation");

    uint64_t bp = pass_node(&app, sm, 0x7770000000ull, &h);
    uint32_t p = put_cmd(bc, 0, BC_FREE_BUFFER, &bp, 8);
    write_only(sm, bc, p);
    CHECK(bp && stat_of("refs") == refs0, "refs: buffer-held ref returned on BC_FREE_BUFFER");

    /* sm 长期持有两个引用：其中一个在 app 退出后再释放 */
    bp = pass_node(&app, sm, 0x8880000000ull, &h);
    acquire_and_free(sm, h, bp);

    /* fd 所有权 */
    int pp[2];
    CHECK(pipe(pp) == 0, "regress: pipe");
    struct binder_fd_object fo;
    memset(&fo, 0, sizeof fo);
    fo.hdr.type = BINDER_TYPE_FD;
    fo.fd = (uint32_t)pp[0];
    int sf = pp[0];
    int before = bd_fd_count();
    xact(&app, 999, 0, &fo, sizeof fo, 1, &sf, 1, it, &k);
    CHECK(find_txn(it, k, BR_DEAD_REPLY) >= 0 && bd_fd_count() == before, "fd: closed when target is invalid");

    pc_bw_hdr_t hd;
    hdr_init(&hd, PC_BW_STATS);
    send_frame(app.thr, &hd, &sf, 1);
    int rf[PC_BW_MAX_FDS]; uint32_t rn = 0;
    recv_frame(app.thr, &hd, rf, &rn, 3000);
    CHECK(bd_fd_count() == before, "fd: closed on frames that do not consume fds");

    /* oneway 串行排队时 fd 由事务持有，轮到时送达 */
    xact(&app, 0, TF_ONE_WAY, "one", 4, 0, 0, 0, it, &k);
    xact(&app, 0, TF_ONE_WAY, &fo, sizeof fo, 1, &sf, 1, it, &k);
    CHECK(find_txn(it, k, BR_TRANSACTION_COMPLETE) >= 0, "oneway: queued transaction with fd accepted");
    bp = recv_txn(sm, 0);
    p = put_cmd(bc, 0, BC_FREE_BUFFER, &bp, 8);
    write_only(sm, bc, p);
    int got_fd = -1;
    bp = recv_txn(sm, &got_fd);
    uint32_t tok = 0x5eed0001u, seen = 0;
    CHECK(write(pp[1], &tok, sizeof tok) == (ssize_t)sizeof tok, "regress: pipe write");
    if (got_fd >= 0 && read(got_fd, &seen, sizeof seen) != (ssize_t)sizeof seen) seen = 0;
    CHECK(seen == tok, "oneway: queued fd delivered to receiver");
    if (got_fd >= 0) close(got_fd);
    p = put_cmd(bc, 0, BC_FREE_BUFFER, &bp, 8);
    write_only(sm, bc, p);
    CHECK(bd_fd_count() == before, "oneway: no fd left after delivery");

    /* 接收方不处理就退出：排队中的 fd 必须关闭 */
    for (int i = 0; i < 3; i++) xact(sm, h, TF_ONE_WAY, &fo, sizeof fo, 1, &sf, 1, it, &k);
    CHECK(bd_fd_count() == before + 3, "fd: held while queued for a busy receiver");

    /* 越界与溢出 */
    struct binder_transaction_data tr;
    memset(&tr, 0, sizeof tr);
    tr.data_size = 1ull << 40;
    p = put_cmd(bc, 0, BC_TRANSACTION, &tr, sizeof tr);
    CHECK(write_only(&app, bc, p) == -EINVAL, "bounds: oversized data_size rejected");
    tr.data_size = UINT64_MAX - 7;
    tr.offsets_size = 16;
    p = put_cmd(bc, 0, BC_TRANSACTION, &tr, sizeof tr);
    CHECK(write_only(&app, bc, p) == -EINVAL, "bounds: data_size+offsets_size wrap rejected");
    tr.data_size = 8;
    tr.offsets_size = 4;
    p = put_cmd(bc, 0, BC_TRANSACTION, &tr, sizeof tr);
    CHECK(write_only(&app, bc, p) == -EINVAL, "bounds: misaligned offsets_size rejected");
    uint64_t bad_off[4] = { UINT64_MAX - 3, 0, 0, 0 };
    tr.data_size = 0;
    tr.offsets_size = 8;
    tr.target.handle = 0;
    uint8_t *br;
    p = put_cmd(bc, 0, BC_TRANSACTION, &tr, sizeof tr);
    long n = write_read(&app, bc, p, (const uint8_t *)bad_off, 8, 0, 0, 0, &br, rf, &rn);
    k = n > 0 ? parse_br(br, n, it, 16) : 0;
    CHECK(find_txn(it, k, BR_FAILED_REPLY) >= 0, "bounds: wrapping object offset rejected");
    hdr_init(&hd, PC_BW_WRITE_READ);
    hd.write_len = PC_BW_ARENA_SIZE;
    send_frame(app.thr, &hd, 0, 0);
    CHECK(recv_frame(app.thr, &hd, rf, &rn, 3000) == 0 && hd.status == -EINVAL, "bounds: write_len beyond arena rejected");

    /* 超过 BD_MAX_FDS：内核置 MSG_CTRUNC，binderd 关闭已收到的 fd 并断开 */
    int before_over = bd_fd_count();
    int s = connect_sock();
    int many[PC_BW_MAX_FDS + 1];
    for (uint32_t i = 0; i <= PC_BW_MAX_FDS; i++) many[i] = sf;
    char cbuf[CMSG_SPACE(sizeof many)];
    hdr_init(&hd, PC_BW_STATS);
    hd.n_fds = PC_BW_MAX_FDS + 1;
    struct iovec iov = { &hd, sizeof hd };
    struct msghdr m;
    memset(&m, 0, sizeof m);
    memset(cbuf, 0, sizeof cbuf);
    m.msg_iov = &iov; m.msg_iovlen = 1;
    m.msg_control = cbuf; m.msg_controllen = sizeof cbuf;
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);
    c->cmsg_level = SOL_SOCKET; c->cmsg_type = SCM_RIGHTS; c->cmsg_len = CMSG_LEN(sizeof many);
    memcpy(CMSG_DATA(c), many, sizeof many);
    CHECK(sendmsg(s, &m, MSG_NOSIGNAL) == (ssize_t)sizeof hd && recv_frame(s, &hd, rf, &rn, 3000) < 0,
          "bounds: too many fds closes connection");
    close(s);
    CHECK(bd_fd_count() == before_over, "bounds: truncated SCM_RIGHTS leaves no fd behind");

    close(app.thr); close(app.ctl);
    usleep(100000);
    CHECK(stat_of("nodes") == nodes0 + 1 && stat_of("refs") == refs0 + 1, "refs: node kept while still referenced");
    release_handle(sm, h);
    CHECK(stat_of("refs") == refs0 && stat_of("nodes") == nodes0, "refs: counts back to baseline after last release");
    close(pp[0]);
    close(pp[1]);
    CHECK(bd_fd_count() == fds_base, "fd: binderd fd count back to baseline after peer death");
}

int main(void) {
    char dir[] = "/tmp/pc-binderd-test-XXXXXX";
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }
    char run[256], sock[300];
    snprintf(run, sizeof run, "%s/run", dir);
    mkdir(run, 0700);
    snprintf(sock, sizeof sock, "%s/" PC_POLY_SOCK_BINDERD, run);
    g_sock = sock;
    char arg[300];
    snprintf(arg, sizeof arg, "--run=%s", run);
    pid_t bd = fork();
    if (bd == 0) { execl(PC_BINDERD_HOST_PATH, "binderd_host", arg, (char *)0); _exit(127); }
    for (int i = 0; i < 100 && access(sock, F_OK) != 0; i++) usleep(20000);

    client_t svc, cli;
    CHECK(client_open(&svc, 100) == 0, "service OPEN+ATTACH");
    CHECK(client_open(&cli, 200) == 0, "client OPEN+ATTACH");
    CHECK(svc.proc_id != cli.proc_id && svc.proc_id != 0, "distinct proc ids");

    uint8_t bc[512], data[512];
    uint8_t *br; int rfds[PC_BW_MAX_FDS]; uint32_t rnf;
    br_item_t items[16];

    /* 服务端成为 context manager 并进入 looper */
    pc_bw_hdr_t h;
    hdr_init(&h, PC_BW_SET_CTX_MGR);
    h.proc_id = svc.proc_id;
    h.arg0 = FLAT_BINDER_FLAG_TXN_SECURITY_CTX; /* 与 Android servicemanager 一致 */
    send_frame(svc.thr, &h, 0, 0);
    int f0[PC_BW_MAX_FDS]; uint32_t n0 = 0;
    int rr = recv_frame(svc.thr, &h, f0, &n0, 3000);
    CHECK(rr == 0 && h.status == 0, "SET_CONTEXT_MGR ok");
    uint32_t p = put_cmd(bc, 0, BC_ENTER_LOOPER, 0, 0);
    long n = write_read(&svc, bc, p, 0, 0, 0, 0, 0, &br, rfds, &rnf);
    CHECK(n >= 0, "service ENTER_LOOPER");

    /* 客户端向 handle 0 发同步事务：code=1，数据 int32 42 */
    int32_t val = 42;
    struct binder_transaction_data tr;
    memset(&tr, 0, sizeof tr);
    tr.target.handle = 0;
    tr.code = 1;
    tr.data_size = sizeof val;
    memcpy(data, &val, sizeof val);
    p = put_cmd(bc, 0, BC_TRANSACTION, &tr, sizeof tr);
    n = write_read(&cli, bc, p, data, sizeof val, 0, 0, 0, &br, rfds, &rnf);
    int k = n >= 0 ? parse_br(br, n, items, 16) : 0;
    CHECK(k >= 1 && items[0].cmd == BR_TRANSACTION_COMPLETE, "client gets BR_TRANSACTION_COMPLETE");

    n = read_only(&svc, &br, rfds, &rnf);
    k = n > 0 ? parse_br(br, n, items, 16) : 0;
    int got_txn = -1;
    for (int i = 0; i < k; i++) if (items[i].cmd == BR_TRANSACTION || items[i].cmd == BR_TRANSACTION_SEC_CTX) got_txn = i;
    CHECK(got_txn >= 0, "service receives BR_TRANSACTION");
    int payload_ok = 0;
    uint64_t bufptr = 0;
    if (got_txn >= 0) {
        bufptr = items[got_txn].tr.data.ptr.buffer;
        int32_t got = 0;
        if (bufptr >= svc.base) memcpy(&got, svc.map + (bufptr - svc.base), sizeof got);
        payload_ok = got == 42 && items[got_txn].tr.code == 1;
    }
    CHECK(payload_ok, "transaction payload and code delivered");

    /* 服务端回复 43，并释放缓冲 */
    int32_t rep = 43;
    memset(&tr, 0, sizeof tr);
    tr.data_size = sizeof rep;
    memcpy(data, &rep, sizeof rep);
    p = put_cmd(bc, 0, BC_REPLY, &tr, sizeof tr);
    p = put_cmd(bc, p, BC_FREE_BUFFER, &bufptr, 8);
    n = write_read(&svc, bc, p, data, sizeof rep, 0, 0, 0, &br, rfds, &rnf);
    CHECK(n >= 0, "service BC_REPLY sent");
    n = read_only(&cli, &br, rfds, &rnf);
    k = n > 0 ? parse_br(br, n, items, 16) : 0;
    int got_rep = -1;
    for (int i = 0; i < k; i++) if (items[i].cmd == BR_REPLY) got_rep = i;
    int reply_ok = 0;
    if (got_rep >= 0) {
        uint64_t bp = items[got_rep].tr.data.ptr.buffer;
        int32_t got = 0;
        if (bp >= cli.base) memcpy(&got, cli.map + (bp - cli.base), sizeof got);
        reply_ok = got == 43;
        p = put_cmd(bc, 0, BC_FREE_BUFFER, &bp, 8);
        write_read(&cli, bc, p, 0, 0, 0, 0, 0, &br, rfds, &rnf);
    }
    CHECK(reply_ok, "client receives BR_REPLY with payload 43");

    /* 传 fd */
    int pp[2];
    pipe(pp);
    uint32_t tok = 0xabcd1234u;
    write(pp[1], &tok, sizeof tok);
    close(pp[1]);
    struct {
        struct binder_transaction_data tr;
    } dummy;
    (void)dummy;
    struct binder_fd_object fo;
    memset(&fo, 0, sizeof fo);
    fo.hdr.type = BINDER_TYPE_FD;
    fo.fd = pp[0];
    memset(data, 0, sizeof data);
    memcpy(data, &fo, sizeof fo);
    uint64_t off0 = 0;
    memcpy(data + sizeof fo, &off0, 8);
    memset(&tr, 0, sizeof tr);
    tr.target.handle = 0;
    tr.code = 2;
    tr.data_size = sizeof fo;
    tr.offsets_size = 8;
    p = put_cmd(bc, 0, BC_TRANSACTION, &tr, sizeof tr);
    int sf = pp[0];
    n = write_read(&cli, bc, p, data, sizeof fo + 8, 0, &sf, 1, &br, rfds, &rnf);
    CHECK(n >= 0, "client sends transaction with fd");
    n = read_only(&svc, &br, rfds, &rnf);
    k = n > 0 ? parse_br(br, n, items, 16) : 0;
    got_txn = -1;
    for (int i = 0; i < k; i++) if (items[i].cmd == BR_TRANSACTION || items[i].cmd == BR_TRANSACTION_SEC_CTX) got_txn = i;
    int fd_ok = 0;
    if (got_txn >= 0 && rnf >= 1) {
        uint32_t got = 0;
        if (read(rfds[0], &got, sizeof got) == (ssize_t)sizeof got) fd_ok = got == tok; /* 管道不可 seek，用 read */
        bufptr = items[got_txn].tr.data.ptr.buffer;
        p = put_cmd(bc, 0, BC_FREE_BUFFER, &bufptr, 8);
        memset(&tr, 0, sizeof tr);
        p = put_cmd(bc, p, BC_REPLY, &tr, sizeof tr);
        write_read(&svc, bc, p, 0, 0, 0, 0, 0, &br, rfds, &rnf);
        read_only(&cli, &br, rfds, &rnf);
    }
    for (uint32_t i = 0; i < rnf; i++) close(rfds[i]);
    close(pp[0]);
    CHECK(fd_ok, "fd passed through binderd and readable by receiver");

    /* 同一写缓冲中两个事务 */
    int32_t v1 = 11, v2 = 22;
    memset(&tr, 0, sizeof tr);
    tr.target.handle = 0;
    tr.code = 7;
    tr.flags = TF_ONE_WAY;
    tr.data_size = 4;
    p = put_cmd(bc, 0, BC_TRANSACTION, &tr, sizeof tr);
    p = put_cmd(bc, p, BC_TRANSACTION, &tr, sizeof tr);
    memcpy(data, &v1, 4);
    memcpy(data + 8, &v2, 4);
    n = write_read(&cli, bc, p, data, 16, 0, 0, 0, &br, rfds, &rnf);
    k = n >= 0 ? parse_br(br, n, items, 16) : 0;
    int completes = 0;
    for (int i = 0; i < k; i++) if (items[i].cmd == BR_TRANSACTION_COMPLETE) completes++;
    CHECK(completes == 2, "two transactions in one write both completed");
    int32_t seen[2] = { 0, 0 };
    for (int j = 0; j < 2; j++) {
        n = read_only(&svc, &br, rfds, &rnf);
        k = n > 0 ? parse_br(br, n, items, 16) : 0;
        for (int i = 0; i < k; i++) if (items[i].cmd == BR_TRANSACTION || items[i].cmd == BR_TRANSACTION_SEC_CTX) {
            uint64_t bp = items[i].tr.data.ptr.buffer;
            if (bp >= svc.base) memcpy(&seen[j], svc.map + (bp - svc.base), 4);
            p = put_cmd(bc, 0, BC_FREE_BUFFER, &bp, 8);
            write_read(&svc, bc, p, 0, 0, 0, 0, 0, &br, rfds, &rnf);
        }
    }
    CHECK(seen[0] == 11 && seen[1] == 22, "oneway payloads delivered in order (11, 22)");

    test_add_service(&svc, &cli);
    g_dir = dir;
    g_bd = bd;
    char diag[256];
    snprintf(diag, sizeof diag, "%s/diag", dir);
    mkdir(diag, 0700);
    test_refs_fds_bounds(&svc);

    /* 死亡通知：客户端注册 handle 0 的死亡通知，然后服务端进程断开 */
    struct binder_handle_cookie hc = { 0, 0x1234 };
    p = put_cmd(bc, 0, BC_REQUEST_DEATH_NOTIFICATION, &hc, sizeof hc);
    n = write_read(&cli, bc, p, 0, 0, 0, 0, 0, &br, rfds, &rnf);
    CHECK(n >= 0, "client requests death notification");
    close(svc.thr);
    close(svc.ctl);
    usleep(100000);
    n = read_only(&cli, &br, rfds, &rnf);
    k = n > 0 ? parse_br(br, n, items, 16) : 0;
    int dead = 0;
    for (int i = 0; i < k; i++) if (items[i].cmd == BR_DEAD_BINDER && items[i].cookie == 0x1234) dead = 1;
    CHECK(dead, "client receives BR_DEAD_BINDER after service dies");

    close(cli.thr);
    close(cli.ctl);
    kill(bd, SIGTERM);
    waitpid(bd, 0, 0);
    printf("binderd_test: cases=%d fail=%d\n", g_cases, g_fail);
    return g_fail != 0;
}
