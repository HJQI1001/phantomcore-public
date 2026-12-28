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
#include "pc/pc_ksu.h"
#include "pc/pc_overlay.h"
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
static uint64_t g_ksu_gen = 0;

/* 原子写入控制面配置文件（同目录临时文件 -> fsync -> 0600 -> rename） */
static int write_file_atomic(const char *path, const char *data, size_t len) {
    char tmp[640];
    int tn = snprintf(tmp, sizeof tmp, "%s.tmp.%d", path, (int)getpid());
    if (tn <= 0 || (size_t)tn >= sizeof tmp) return -ENAMETOOLONG;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return -errno;
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w <= 0) {
            int err = (w < 0) ? -errno : -EIO;
            close(fd);
            unlink(tmp);
            return err;
        }
        off += (size_t)w;
    }
    if (fsync(fd) != 0) {
        int err = -errno;
        close(fd);
        unlink(tmp);
        return err;
    }
    close(fd);
    chmod(tmp, 0600);
    if (rename(tmp, path) != 0) {
        int err = -errno;
        unlink(tmp);
        return err;
    }
    return 0;
}

static int read_file_bounded(const char *path, char *buf, size_t cap, size_t *out_len) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    size_t got = 0;
    while (got + 1 < cap) {
        ssize_t r = read(fd, buf + got, cap - 1 - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    char extra = 0;
    ssize_t over = read(fd, &extra, 1);
    close(fd);
    if (over > 0) {
        buf[0] = '\0';
        if (out_len) *out_len = 0;
        return -ENOSPC;
    }
    buf[got] = '\0';
    if (out_len) *out_len = got;
    return 0;
}

static int load_ksu_policy(pc_ksu_policy_t *pol) {
    char path[600];
    snprintf(path, sizeof path, "%s/ksu_policy.cfg", g_boot.run);
    static char raw[32768];
    size_t n = 0;
    if (read_file_bounded(path, raw, sizeof raw, &n) != 0) {
        memset(pol, 0, sizeof *pol);
        return 0;
    }
    return pc_ksu_parse_policy_text(raw, n, pol, 0);
}

/* 保留 overlay.cfg 中全部非 umount_uid 行，并按当前 KSU 策略原子同步 umount_uid 列表 */
static int sync_overlay_umount_uids(const pc_ksu_policy_t *pol, int force_touch) {
    char path[600];
    snprintf(path, sizeof path, "%s/overlay.cfg", g_boot.run);
    static char orig[32768];
    static char merged[32768];
    size_t orig_len = 0;
    int rerr = read_file_bounded(path, orig, sizeof orig, &orig_len);
    if (rerr == -ENOSPC) return -ENOSPC;
    int existed = (rerr == 0);
    size_t out = 0;
    if (existed) {
        size_t pos = 0;
        while (pos < orig_len) {
            size_t end = pos;
            while (end < orig_len && orig[end] != '\n') end++;
            size_t ll = end - pos;
            size_t trimmed = ll;
            while (trimmed > 0 && (orig[pos + trimmed - 1] == '\r' || orig[pos + trimmed - 1] == ' ' || orig[pos + trimmed - 1] == '\t')) {
                trimmed--;
            }
            int is_umnt = (trimmed >= 11 && strncmp(orig + pos, "umount_uid=", 11) == 0);
            if (!is_umnt) {
                if (out + trimmed + 2 >= sizeof merged) return -ENOSPC;
                if (trimmed > 0) {
                    memcpy(merged + out, orig + pos, trimmed);
                    out += trimmed;
                }
                merged[out++] = '\n';
            }
            pos = (end < orig_len) ? end + 1 : orig_len;
        }
    }
    int umnt_count = 0;
    if (pol) {
        for (uint32_t i = 0; i < pol->count && i < PC_KSU_MAX_PROFILES; i++) {
            if ((pol->profiles[i].flags & PC_KSU_FLAG_UMOUNT_MODULES) == 0u) continue;
            int w = snprintf(merged + out, sizeof merged - out, "umount_uid=%u\n", pol->profiles[i].uid);
            if (w <= 0 || out + (size_t)w >= sizeof merged) return -ENOSPC;
            out += (size_t)w;
            umnt_count++;
        }
    }
    if (!existed && umnt_count == 0 && !force_touch) return 0;
    if (!existed && umnt_count == 0 && force_touch) return 0;
    return write_file_atomic(path, merged, out);
}

static void handle_ksu_sync(int fd, const char *buf, uint32_t n) {
    static pc_ksu_policy_t pol;
    static char ser[32768];
    if (n > 7u && strncmp(buf, "upsert=", 7u) == 0) {
        pc_ksu_profile_t prof;
        if (pc_ksu_parse_profile_line(buf + 7u, n - 7u, &prof) != 0) {
            const char *msg = "invalid ksu profile";
            pc_ctl_send(fd, PC_CTL_KSU_SYNC, -EINVAL, msg, (uint32_t)strlen(msg), 0, 0);
            return;
        }
        (void)load_ksu_policy(&pol);
        if (pc_ksu_policy_upsert(&pol, &prof) != 0) {
            const char *msg = "ksu policy full or invalid";
            pc_ctl_send(fd, PC_CTL_KSU_SYNC, -EINVAL, msg, (uint32_t)strlen(msg), 0, 0);
            return;
        }
    } else {
        if (pc_ksu_parse_policy_text(buf, n, &pol, 1) != 0) {
            const char *msg = "invalid ksu policy syntax";
            pc_ctl_send(fd, PC_CTL_KSU_SYNC, -EINVAL, msg, (uint32_t)strlen(msg), 0, 0);
            return;
        }
    }
    int slen = pc_ksu_serialize_policy(&pol, ser, sizeof ser);
    if (slen < 0) {
        const char *msg = "ksu policy serialize overflow";
        pc_ctl_send(fd, PC_CTL_KSU_SYNC, -EINVAL, msg, (uint32_t)strlen(msg), 0, 0);
        return;
    }
    char path[600];
    snprintf(path, sizeof path, "%s/ksu_policy.cfg", g_boot.run);
    int wr = write_file_atomic(path, ser, (size_t)slen);
    if (wr != 0) {
        const char *msg = "ksu policy write failed";
        pc_ctl_send(fd, PC_CTL_KSU_SYNC, wr, msg, (uint32_t)strlen(msg), 0, 0);
        return;
    }
    int or_rc = sync_overlay_umount_uids(&pol, 0);
    if (or_rc != 0) {
        const char *msg = "overlay umount sync failed";
        pc_ctl_send(fd, PC_CTL_KSU_SYNC, or_rc, msg, (uint32_t)strlen(msg), 0, 0);
        return;
    }
    g_ksu_gen++;
    const char *ok = "ok";
    pc_ctl_send(fd, PC_CTL_KSU_SYNC, 0, ok, (uint32_t)strlen(ok), 0, 0);
}

static void handle_ksu_status(int fd) {
    static pc_ksu_policy_t pol;
    static char json[32768];
    (void)load_ksu_policy(&pol);
    size_t pos = 0;
    int w = snprintf(json + pos, sizeof json - pos,
                     "{\"api_version\":%u,\"legacy_prctl\":%u,\"generation\":%llu,\"profiles\":[",
                     PC_KSU_API_VERSION, pol.legacy_prctl, (unsigned long long)g_ksu_gen);
    if (w > 0) pos += (size_t)w;
    for (uint32_t i = 0; i < pol.count && i < PC_KSU_MAX_PROFILES && pos + 320 < sizeof json; i++) {
        const pc_ksu_profile_t *p = &pol.profiles[i];
        if (i > 0) json[pos++] = ',';
        w = snprintf(json + pos, sizeof json - pos,
                     "{\"uid\":%u,\"flags\":%u,\"target_uid\":%u,\"target_gid\":%u,"
                     "\"cap_effective\":\"0x%llx\",\"package_name\":\"%s\",\"selinux_domain\":\"%s\"}",
                     p->uid, p->flags, p->target_uid, p->target_gid,
                     (unsigned long long)p->cap_effective, p->package_name, p->selinux_domain);
        if (w > 0 && pos + (size_t)w < sizeof json) pos += (size_t)w;
        else break;
    }
    if (pos + 3 < sizeof json) {
        json[pos++] = ']';
        json[pos++] = '}';
        json[pos] = '\0';
    }
    pc_ctl_send(fd, PC_CTL_KSU_STATUS, 0, json, (uint32_t)pos, 0, 0);
}

/* M3-1c: 虚拟 resetprop 控制面（仅限 get/set，禁换行与控制字符） */
static void handle_resetprop(int fd, const char *buf, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        if (buf[i] == '\r' || buf[i] == '\n' || buf[i] == '\0') {
            const char *msg = "invalid resetprop payload";
            pc_ctl_send(fd, PC_CTL_RESETPROP, -EINVAL, msg, (uint32_t)strlen(msg), 0, 0);
            return;
        }
    }
    if (n > 4u && strncmp(buf, "get ", 4u) == 0) {
        char val[128];
        int rc = boot_prop_get(buf + 4u, val, sizeof val);
        if (rc == 0) pc_ctl_send(fd, PC_CTL_RESETPROP, 0, val, (uint32_t)strlen(val), 0, 0);
        else {
            const char *msg = "not found";
            pc_ctl_send(fd, PC_CTL_RESETPROP, rc, msg, (uint32_t)strlen(msg), 0, 0);
        }
        return;
    }
    if (n > 4u && strncmp(buf, "set ", 4u) == 0) {
        const char *kv = buf + 4u;
        const char *eq = strchr(kv, '=');
        if (!eq || eq == kv || (size_t)(eq - kv) >= 256u) {
            const char *msg = "invalid resetprop kv";
            pc_ctl_send(fd, PC_CTL_RESETPROP, -EINVAL, msg, (uint32_t)strlen(msg), 0, 0);
            return;
        }
        char name[256];
        size_t nlen = (size_t)(eq - kv);
        memcpy(name, kv, nlen);
        name[nlen] = '\0';
        int rc = boot_prop_reset(name, eq + 1);
        const char *msg = (rc == 0) ? "ok" : "resetprop failed";
        pc_ctl_send(fd, PC_CTL_RESETPROP, rc, msg, (uint32_t)strlen(msg), 0, 0);
        return;
    }
    const char *msg = "unknown resetprop op";
    pc_ctl_send(fd, PC_CTL_RESETPROP, -EINVAL, msg, (uint32_t)strlen(msg), 0, 0);
}

/* M3-1c: 虚拟 bind 规则维护（原子更新 overlay.cfg 中 bind= 行，保留其余配置行） */
static void handle_vmount(int fd, const char *buf, uint32_t n) {
    char path[600];
    snprintf(path, sizeof path, "%s/overlay.cfg", g_boot.run);
    static char orig[32768];
    static char merged[32768];
    static pc_ovl_cfg_t cur;
    size_t orig_len = 0;
    int rerr = read_file_bounded(path, orig, sizeof orig, &orig_len);
    if (rerr == -ENOSPC) {
        const char *msg = "overlay.cfg overflow";
        pc_ctl_send(fd, PC_CTL_VMOUNT, -ENOSPC, msg, (uint32_t)strlen(msg), 0, 0);
        return;
    }
    int existed = (rerr == 0);
    memset(&cur, 0, sizeof cur);
    if (existed) (void)pc_ovl_parse_cfg_text(orig, orig_len, g_boot.root, &cur);

    if (n == 4u && strncmp(buf, "list", 4u) == 0) {
        size_t out = 0;
        for (uint32_t i = 0; i < cur.n_binds; i++) {
            int w = snprintf(merged + out, sizeof merged - out, "bind=%s=%s\n",
                             cur.binds[i].dst, cur.binds[i].src);
            if (w <= 0 || out + (size_t)w >= sizeof merged) {
                const char *msg = "bind list overflow";
                pc_ctl_send(fd, PC_CTL_VMOUNT, -ENOSPC, msg, (uint32_t)strlen(msg), 0, 0);
                return;
            }
            out += (size_t)w;
        }
        pc_ctl_send(fd, PC_CTL_VMOUNT, 0, merged, (uint32_t)out, 0, 0);
        return;
    }

    int is_bind = (n > 5u && strncmp(buf, "bind ", 5u) == 0);
    int is_unbind = (n > 7u && strncmp(buf, "unbind ", 7u) == 0);
    if (!is_bind && !is_unbind) {
        const char *msg = "unknown vmount op";
        pc_ctl_send(fd, PC_CTL_VMOUNT, -EINVAL, msg, (uint32_t)strlen(msg), 0, 0);
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (buf[i] == '\r' || buf[i] == '\n' || buf[i] == '\0') {
            const char *msg = "invalid vmount payload";
            pc_ctl_send(fd, PC_CTL_VMOUNT, -EINVAL, msg, (uint32_t)strlen(msg), 0, 0);
            return;
        }
    }

    char dst_c[PC_OVL_STR_MAX], src_c[PC_OVL_STR_MAX];
    uint32_t dlen = 0u, slen = 0u;
    if (is_bind) {
        const char *kv = buf + 5u;
        const char *eq = strchr(kv, '=');
        if (!eq || eq == kv || eq[1] == '\0') {
            const char *msg = "invalid bind args";
            pc_ctl_send(fd, PC_CTL_VMOUNT, -EINVAL, msg, (uint32_t)strlen(msg), 0, 0);
            return;
        }
        char dst_raw[PC_OVL_STR_MAX];
        size_t raw_dl = (size_t)(eq - kv);
        if (raw_dl >= sizeof dst_raw) {
            const char *msg = "bind dst too long";
            pc_ctl_send(fd, PC_CTL_VMOUNT, -ENAMETOOLONG, msg, (uint32_t)strlen(msg), 0, 0);
            return;
        }
        memcpy(dst_raw, kv, raw_dl);
        dst_raw[raw_dl] = '\0';
        if (pc_ovl_copy_root(dst_raw, dst_c, sizeof dst_c, &dlen) != 0 ||
            pc_ovl_copy_root(eq + 1, src_c, sizeof src_c, &slen) != 0 ||
            !pc_ovl_bind_path_ok(dst_c) || !pc_ovl_bind_path_ok(src_c)) {
            const char *msg = "bind path rejected";
            pc_ctl_send(fd, PC_CTL_VMOUNT, -EINVAL, msg, (uint32_t)strlen(msg), 0, 0);
            return;
        }
        int updated = 0;
        for (uint32_t i = 0; i < cur.n_binds; i++) {
            if (strcmp(cur.binds[i].dst, dst_c) == 0) {
                memcpy(cur.binds[i].src, src_c, slen + 1u);
                cur.binds[i].src_len = slen;
                updated = 1;
                break;
            }
        }
        if (!updated) {
            if (cur.n_binds >= PC_OVL_MAX_BINDS) {
                const char *msg = "bind table full";
                pc_ctl_send(fd, PC_CTL_VMOUNT, -ENOSPC, msg, (uint32_t)strlen(msg), 0, 0);
                return;
            }
            pc_ovl_bind_t *nb = &cur.binds[cur.n_binds++];
            memcpy(nb->dst, dst_c, dlen + 1u);
            nb->dst_len = dlen;
            memcpy(nb->src, src_c, slen + 1u);
            nb->src_len = slen;
        }
    } else {
        if (pc_ovl_copy_root(buf + 7u, dst_c, sizeof dst_c, &dlen) != 0 || !pc_ovl_bind_path_ok(dst_c)) {
            const char *msg = "unbind path rejected";
            pc_ctl_send(fd, PC_CTL_VMOUNT, -EINVAL, msg, (uint32_t)strlen(msg), 0, 0);
            return;
        }
        int removed = 0;
        uint32_t widx = 0;
        for (uint32_t i = 0; i < cur.n_binds; i++) {
            if (strcmp(cur.binds[i].dst, dst_c) == 0) {
                removed = 1;
                continue;
            }
            if (widx != i) cur.binds[widx] = cur.binds[i];
            widx++;
        }
        cur.n_binds = widx;
        if (!removed) {
            const char *msg = "bind not found";
            pc_ctl_send(fd, PC_CTL_VMOUNT, -ENOENT, msg, (uint32_t)strlen(msg), 0, 0);
            return;
        }
    }

    size_t out = 0;
    if (existed) {
        size_t pos = 0;
        while (pos < orig_len) {
            size_t end = pos;
            while (end < orig_len && orig[end] != '\n') end++;
            size_t trimmed = end - pos;
            while (trimmed > 0 && (orig[pos + trimmed - 1] == '\r' || orig[pos + trimmed - 1] == ' ' || orig[pos + trimmed - 1] == '\t')) {
                trimmed--;
            }
            if (!(trimmed >= 5 && strncmp(orig + pos, "bind=", 5) == 0)) {
                if (out + trimmed + 2 >= sizeof merged) {
                    const char *msg = "overlay.cfg overflow";
                    pc_ctl_send(fd, PC_CTL_VMOUNT, -ENOSPC, msg, (uint32_t)strlen(msg), 0, 0);
                    return;
                }
                if (trimmed > 0) {
                    memcpy(merged + out, orig + pos, trimmed);
                    out += trimmed;
                }
                merged[out++] = '\n';
            }
            pos = (end < orig_len) ? end + 1 : orig_len;
        }
    }
    for (uint32_t i = 0; i < cur.n_binds; i++) {
        int w = snprintf(merged + out, sizeof merged - out, "bind=%s=%s\n",
                         cur.binds[i].dst, cur.binds[i].src);
        if (w <= 0 || out + (size_t)w >= sizeof merged) {
            const char *msg = "overlay.cfg overflow";
            pc_ctl_send(fd, PC_CTL_VMOUNT, -ENOSPC, msg, (uint32_t)strlen(msg), 0, 0);
            return;
        }
        out += (size_t)w;
    }
    int wr = write_file_atomic(path, merged, out);
    const char *msg = (wr == 0) ? "ok" : "overlay.cfg write failed";
    pc_ctl_send(fd, PC_CTL_VMOUNT, wr, msg, (uint32_t)strlen(msg), 0, 0);
}

int boot_ctl_fd(void) { return g_ls; }

int boot_ctl_init(void) {
    char path[512];
    snprintf(path, sizeof path, "%s/" PC_POLY_SOCK_CTL, g_boot.run);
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
    case PC_CTL_KSU_SYNC:
        handle_ksu_sync(fd, buf, (uint32_t)n);
        break;
    case PC_CTL_KSU_STATUS:
        handle_ksu_status(fd);
        break;
    case PC_CTL_OVL_RELOAD: {
        static pc_ksu_policy_t pol;
        (void)load_ksu_policy(&pol);
        int rc = sync_overlay_umount_uids(&pol, 1);
        const char *msg = rc == 0 ? "reloaded" : "reload_failed";
        pc_ctl_send(fd, h.cmd, rc, msg, (uint32_t)strlen(msg), 0, 0);
        break;
    }
    case PC_CTL_RESETPROP:
        handle_resetprop(fd, buf, (uint32_t)n);
        break;
    case PC_CTL_VMOUNT:
        handle_vmount(fd, buf, (uint32_t)n);
        break;
    case PC_CTL_APP_FREEZE: {
        size_t m = 0;
        int rc = boot_lifecycle_cmd_freeze(buf, (uint32_t)n, resp, sizeof resp, &m);
        pc_ctl_send(fd, h.cmd, rc, resp, (uint32_t)m, 0, 0);
        break;
    }
    case PC_CTL_APP_LIFECYCLE: {
        static char lc_json[16384]; /* 应答上限小于 JNI 端 64KB 接收缓冲 */
        size_t m = 0;
        int rc = boot_lifecycle_cmd_lifecycle(buf, (uint32_t)n, lc_json, sizeof lc_json, &m);
        pc_ctl_send(fd, h.cmd, rc, lc_json, (uint32_t)m, 0, 0);
        break;
    }
    case PC_CTL_FUSION_SESSION: {
        static char fus_json[16384]; /* 应答上限小于 JNI 端 64KB 接收缓冲 */
        size_t m = 0;
        int rc = boot_fusion_cmd(buf, (uint32_t)n, fus_json, sizeof fus_json, &m);
        pc_ctl_send(fd, h.cmd, rc, fus_json, (uint32_t)m, 0, 0);
        break;
    }
    default:
        pc_ctl_send(fd, h.cmd, -22, 0, 0, 0, 0);
    }
}
