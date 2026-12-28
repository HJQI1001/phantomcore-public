/* PhantomCore M1: SIGUSR1 -> files/diag/vpid.json / binderd.json / pids.json
 * binderd.json 由 binderd 自己在收到 SIGUSR1 后写出，这里只负责转发信号并写 vpid/pids。 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "boot_priv.h"
#include "pc/pc_poly.h"

static void write_atomic(const char *path, const char *data, size_t n) {
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return;
    (void)!write(fd, data, n);
    close(fd);
    rename(tmp, path);
}

void boot_write_pids(void) {
    char path[600], js[512];
    snprintf(path, sizeof path, "%s/pids.json", g_boot.run);
    int n = snprintf(js, sizeof js,
                     "{\"init_pid\":%d,\"binderd_pid\":%d,\"guest_pid\":%d,\"ready\":%d,\"nonce\":\"%s\"}\n",
                     getpid(), g_binderd_pid, g_guest_pid, g_guest_ready, g_nonce);
    write_atomic(path, js, (size_t)n);
    /* 同时放一份到 diag，便于查找 */
    snprintf(path, sizeof path, "%s/pids.json", g_boot.diag);
    write_atomic(path, js, (size_t)n);
}

/* 追加格式化文本；放不下则整段丢弃，返回 0 */
__attribute__((format(printf, 4, 5)))
static int append(char *out, size_t cap, size_t *len, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out + *len, cap - *len, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap - *len) { out[*len] = 0; return 0; }
    *len += (size_t)n;
    return 1;
}

size_t boot_fdmap_json(char *out, size_t cap) {
    const size_t tail = 32; /* 预留收尾括号 */
    size_t len = 0;
    if (cap <= tail) return 0;
    size_t room = cap - tail;
    int truncated = 0;
    append(out, room, &len, "{\"cloak_base\":%d,\"cloak_dyn\":%d,\"poly_fp\":\"%s\",\"procs\":[",
           g_cloak_base, PC_POLY_CLOAK_DYNAMIC, PC_POLY_FINGERPRINT);
    int first_proc = 1;
    for (uint32_t i = 0; g_vtab && !truncated && i < PC_VPID_SLOTS; i++) {
        pc_vpid_entry_t *e = &g_vtab->e[i];
        uint32_t s = atomic_load(&e->state);
        if (s == PC_VP_FREE || s == PC_VP_ZOMBIE || e->host_pid <= 0) continue;
        char dir[64];
        snprintf(dir, sizeof dir, "/proc/%d/fd", e->host_pid);
        DIR *d = opendir(dir);
        if (!d) continue;
        if (!append(out, room, &len, "%s{\"vpid\":%d,\"host_pid\":%d,\"fds\":[", first_proc ? "" : ",",
                    e->vpid, e->host_pid)) { closedir(d); truncated = 1; break; }
        first_proc = 0;
        int first_fd = 1;
        for (struct dirent *de; (de = readdir(d)) != 0;) {
            char *end;
            long n = strtol(de->d_name, &end, 10);
            if (end == de->d_name || *end || n < g_cloak_base) continue;
            char tgt[256];
            ssize_t l = readlinkat(dirfd(d), de->d_name, tgt, sizeof tgt - 1);
            if (l < 0) continue;
            tgt[l] = 0;
            for (ssize_t k = 0; k < l; k++)
                if (tgt[k] == '"' || tgt[k] == '\\' || (unsigned char)tgt[k] < 0x20) tgt[k] = '?';
            if (!append(out, room, &len, "%s{\"fd\":%ld,\"target\":\"%s\"}", first_fd ? "" : ",", n, tgt)) {
                truncated = 1;
                break;
            }
            first_fd = 0;
        }
        closedir(d);
        append(out, cap, &len, "]}");
    }
    append(out, cap, &len, "],\"truncated\":%d}\n", truncated);
    return len;
}

void boot_diag_dump(void) {
    if (g_binderd_pid > 0) kill(g_binderd_pid, SIGUSR1);
    if (!g_vtab) return;
    static char js[262144];
    uint32_t live = 0, zombie = 0;
    size_t o = 0;
    char entries[240000];
    size_t eo = 0;
    int first = 1;
    for (uint32_t i = 0; i < PC_VPID_SLOTS; i++) {
        pc_vpid_entry_t *e = &g_vtab->e[i];
        uint32_t s = atomic_load(&e->state);
        if (s == PC_VP_FREE) continue;
        if (s == PC_VP_ZOMBIE) zombie++; else live++;
        int n = snprintf(entries + eo, sizeof entries - eo,
                         "%s{\"vpid\":%d,\"host_pid\":%d,\"vppid\":%d,\"vuid\":%u,\"state\":%u,\"exe\":\"%s\"}",
                         first ? "" : ",", e->vpid, e->host_pid, e->vppid, e->vuid, s, e->guest_exe);
        if (n < 0 || eo + (size_t)n >= sizeof entries) break;
        eo += (size_t)n;
        first = 0;
    }
    int n = snprintf(js, sizeof js,
                     "{\"live\":%u,\"zombie\":%u,\"total_alloc\":%llu,\"total_release\":%llu,\"entries\":[%.*s]}\n",
                     live, zombie, (unsigned long long)atomic_load(&g_vtab->total_alloc),
                     (unsigned long long)atomic_load(&g_vtab->total_release), (int)eo, entries);
    o = (size_t)n;
    char path[600];
    snprintf(path, sizeof path, "%s/vpid.json", g_boot.diag);
    write_atomic(path, js, o);
    boot_write_pids();
}
