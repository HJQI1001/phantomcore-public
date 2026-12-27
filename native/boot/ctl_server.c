/* PhantomCore M1: 控制 socket files/run/ctl.sock（SOCK_SEQPACKET，0600，校验 SO_PEERCRED uid==自身）。
 * 命令：START/STOP/STATUS/GET_FB/SH_STDIN/SH_STDOUT/VPID_DUMP/BINDERD_STATS/FDMAP_DUMP。
 * SH_STDIN 的 payload 是一整条 Guest 命令。监督进程把它写入脚本文件，再让 Guest sh 执行：
 *     . <脚本>; echo __PC_END_<id>__ $?
 * 并收集输出直到结束标记，然后以 [payload=输出][status=Guest 退出码] 应答。 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include "boot_priv.h"
#include "pc/pc_ctl.h"
#include "pc_common.h"

#define MAX_CLIENTS 16
#define OUT_CAP (1 << 20)

typedef struct client {
    int fd;
    int pending;            /* 正在等待 Guest 命令完成 */
    uint32_t id;
    size_t start;           /* 本命令输出在环形缓冲中的起点（用累计计数） */
    uint64_t deadline;
} client_t;

static int g_ls = -1;
static client_t g_cl[MAX_CLIENTS];
static uint32_t g_next_id = 1;

/* Guest 输出累计缓冲 */
static char g_out[OUT_CAP];
static size_t g_out_len;       /* 当前有效长度（满后丢弃前半） */
static uint64_t g_out_total;   /* 累计字节数 */
static char g_scan[OUT_CAP];

int boot_ctl_fd(void) { return g_ls; }

int boot_ctl_init(void) {
    char path[512];
    snprintf(path, sizeof path, "%s/ctl.sock", g_boot.run);
    unlink(path);
    g_ls = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (g_ls < 0) return -1;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path);
    umask(0077);
    if (bind(g_ls, (struct sockaddr *)&sa, sizeof sa) != 0 || listen(g_ls, 16) != 0) return -1;
    chmod(path, 0600);
    for (int i = 0; i < MAX_CLIENTS; i++) g_cl[i].fd = -1;
    return 0;
}

/* 供 poll 使用：把客户端 fd 暴露给主循环 */
int boot_ctl_client_fd(int i) { return i < MAX_CLIENTS ? g_cl[i].fd : -1; }
int boot_ctl_max_clients(void) { return MAX_CLIENTS; }

void boot_ctl_accept(void) {
    for (;;) {
        int c = accept4(g_ls, 0, 0, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (c < 0) return;
        struct ucred cr;
        socklen_t cl = sizeof cr;
        if (getsockopt(c, SOL_SOCKET, SO_PEERCRED, &cr, &cl) != 0 || cr.uid != getuid()) { close(c); continue; }
        int placed = 0;
        for (int i = 0; i < MAX_CLIENTS; i++) if (g_cl[i].fd < 0) { g_cl[i].fd = c; g_cl[i].pending = 0; placed = 1; break; }
        if (!placed) close(c);
    }
}

static client_t *find_client(int fd) {
    for (int i = 0; i < MAX_CLIENTS; i++) if (g_cl[i].fd == fd) return &g_cl[i];
    return 0;
}

/* 删除 Guest 命令脚本 /data/local/tmp/.pc_cmd_<id> */
static void remove_cmd_file(uint32_t id) {
    char path[600];
    snprintf(path, sizeof path, "%s/data/local/tmp/.pc_cmd_%u", g_boot.root, id);
    unlink(path);
}

static void drop_client(client_t *c) {
    if (c->fd >= 0 && c->pending) remove_cmd_file(c->id);
    if (c->fd >= 0) close(c->fd);
    c->fd = -1;
    c->pending = 0;
}

/* 记录 Guest 输出（stdout/stderr 汇总） */
void boot_ctl_guest_output(const char *buf, size_t n) {
    if (n >= OUT_CAP / 2) { buf += n - OUT_CAP / 2; n = OUT_CAP / 2; }
    if (g_out_len + n > OUT_CAP) {
        size_t drop = OUT_CAP / 2;
        memmove(g_out, g_out + drop, g_out_len - drop);
        g_out_len -= drop;
    }
    memcpy(g_out + g_out_len, buf, n);
    g_out_len += n;
    g_out_total += n;
}

/* 在累计输出中查找结束标记，返回 Guest 命令输出（去掉标记行）与退出码 */
static int finish_pending(client_t *c) {
    char marker[64];
    snprintf(marker, sizeof marker, "__PC_END_%u__", c->id);
    /* 缓冲可能已丢弃旧数据：起点换算 */
    uint64_t base_total = g_out_total - g_out_len;
    size_t start = c->start > base_total ? (size_t)(c->start - base_total) : 0;
    if (start > g_out_len) start = g_out_len;
    size_t avail = g_out_len - start;
    memcpy(g_scan, g_out + start, avail);
    g_scan[avail] = 0;
    char *m = strstr(g_scan, marker);
    if (!m) return 0;
    char *nl = strchr(m, '\n');
    if (!nl) return 0; /* 退出码行尚未完整 */
    int rc = atoi(m + strlen(marker));
    size_t outlen = (size_t)(m - g_scan);
    /* 去掉命令回显：若输出以 ". /data/..." 开头的回显行，保留原样（sh 非交互模式不回显） */
    pc_ctl_send(c->fd, PC_CTL_SH_STDIN, rc, g_scan, (uint32_t)outlen, 0, 0);
    remove_cmd_file(c->id);
    c->pending = 0;
    return 1;
}

void boot_ctl_poll_pending(void) {
    for (int i = 0; i < MAX_CLIENTS; i++) {
        client_t *c = &g_cl[i];
        if (c->fd < 0 || !c->pending) continue;
        if (finish_pending(c)) continue;
        if (boot_now_ms() > c->deadline) {
            const char *msg = "GSH_ERROR: timeout waiting guest command\n";
            pc_ctl_send(c->fd, PC_CTL_SH_STDIN, -110, msg, (uint32_t)strlen(msg), 0, 0);
            remove_cmd_file(c->id);
            c->pending = 0;
        }
    }
}

static int any_pending(void) {
    for (int i = 0; i < MAX_CLIENTS; i++) if (g_cl[i].fd >= 0 && g_cl[i].pending) return 1;
    return 0;
}

static void run_guest_cmd(client_t *c, const char *cmd, uint32_t len) {
    if (g_sh_in < 0 || !g_guest_ready) {
        const char *msg = "GSH_ERROR: guest shell not ready\n";
        pc_ctl_send(c->fd, PC_CTL_SH_STDIN, -111, msg, (uint32_t)strlen(msg), 0, 0);
        return;
    }
    if (any_pending()) {
        const char *msg = "GSH_ERROR: another command is running\n";
        pc_ctl_send(c->fd, PC_CTL_SH_STDIN, -112, msg, (uint32_t)strlen(msg), 0, 0);
        return;
    }
    uint32_t id = g_next_id++;
    char path[600], gpath[64];
    snprintf(gpath, sizeof gpath, "/data/local/tmp/.pc_cmd_%u", id);
    snprintf(path, sizeof path, "%s%s", g_boot.root, gpath);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        const char *msg = "GSH_ERROR: cannot write command file\n";
        pc_ctl_send(c->fd, PC_CTL_SH_STDIN, -113, msg, (uint32_t)strlen(msg), 0, 0);
        return;
    }
    (void)!write(fd, cmd, len);
    (void)!write(fd, "\n", 1);
    close(fd);
    c->id = id;
    c->start = g_out_total;
    c->pending = 1;
    c->deadline = boot_now_ms() + 4ull * 3600 * 1000; /* 单条命令最长 4 小时（AC-08 30 分钟负载） */
    char line[160];
    int n = snprintf(line, sizeof line, "/system/bin/sh %s; echo __PC_END_%u__ $?\n", gpath, id);
    (void)!write(g_sh_in, line, (size_t)n);
}

void boot_ctl_client_read(int fd) {
    client_t *c = find_client(fd);
    if (!c) return;
    static char buf[65536];
    pc_ctl_hdr_t h;
    int fds[8];
    uint32_t nfds = 0;
    int n = pc_ctl_recv(fd, &h, buf, sizeof buf - 1, fds, &nfds);
    for (uint32_t i = 0; i < nfds; i++) close(fds[i]);
    if (n < 0) { drop_client(c); return; }
    buf[n] = 0;
    char resp[4096]; /* PC_ALLOW:应答缓冲区大小，与页大小无关 */
    switch (h.cmd) {
    case PC_CTL_START:
        pc_ctl_send(fd, h.cmd, boot_start_guest(), 0, 0, 0, 0);
        break;
    case PC_CTL_STOP:
        boot_stop_guest();
        pc_ctl_send(fd, h.cmd, 0, 0, 0, 0, 0);
        break;
    case PC_CTL_STATUS: {
        char gerr[320];
        size_t o = 0;
        for (const char *s = g_gate_error; *s && o + 2 < sizeof gerr; s++) {
            if (*s == '"' || *s == '\\') gerr[o++] = '\\';
            if ((unsigned char)*s >= 0x20) gerr[o++] = *s;
        }
        gerr[o] = 0;
        int m = snprintf(resp, sizeof resp,
                         "{\"ready\":%d,\"nonce\":\"%s\",\"init_pid\":%d,\"binderd_pid\":%d,\"guest_pid\":%d,\"gate\":\"%s\"}",
                         g_guest_ready, g_nonce, getpid(), g_binderd_pid, g_guest_pid, gerr);
        pc_ctl_send(fd, h.cmd, 0, resp, (uint32_t)m, 0, 0);
        break;
    }
    case PC_CTL_GET_FB:
        if (g_fb_fd >= 0) pc_ctl_send(fd, h.cmd, 0, 0, 0, &g_fb_fd, 1);
        else pc_ctl_send(fd, h.cmd, -19, 0, 0, 0, 0);
        break;
    case PC_CTL_SH_STDIN:
        run_guest_cmd(c, buf, (uint32_t)n);
        break;
    case PC_CTL_SH_STDOUT:
        pc_ctl_send(fd, h.cmd, 0, g_out, (uint32_t)(g_out_len > 60000 ? 60000 : g_out_len), 0, 0);
        break;
    case PC_CTL_VPID_DUMP:
    case PC_CTL_BINDERD_STATS: {
        boot_diag_dump();
        const char *file = h.cmd == PC_CTL_VPID_DUMP ? "vpid.json" : "binderd.json";
        char path[600];
        snprintf(path, sizeof path, "%s/%s", g_boot.diag, file);
        int f = open(path, O_RDONLY | O_CLOEXEC);
        int m = f >= 0 ? (int)read(f, resp, sizeof resp) : 0;
        if (f >= 0) close(f);
        pc_ctl_send(fd, h.cmd, 0, resp, (uint32_t)(m > 0 ? m : 0), 0, 0);
        break;
    }
    case PC_CTL_FDMAP_DUMP: {
        static char map[60000]; /* 应答上限小于 JNI 端 64KB 接收缓冲 */
        size_t m = boot_fdmap_json(map, sizeof map);
        pc_ctl_send(fd, h.cmd, 0, map, (uint32_t)m, 0, 0);
        break;
    }
    default:
        pc_ctl_send(fd, h.cmd, -22, 0, 0, 0, 0);
    }
}
