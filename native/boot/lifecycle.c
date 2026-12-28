/* PhantomCore Phase 4 (M4-0b): 监督进程侧隐身后台生命周期与空闲 SIGSTOP/SIGCONT 控制器。
 * 安全约束：
 *  1. 发送 SIGSTOP/SIGCONT 前强制校验 vpid 处于 PC_VP_LIVE 且实时 /proc/<host_pid>/stat 第 22 字段匹配。
 *  2. 豁免清单（guest_init/servicemanager/pc_testservice/pc_codecd/binderd/sh 等）永久禁冻。
 *  3. 停机前无条件执行全量 SIGCONT 扫冻，防止冻结态子进程僵死残留。
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "boot_priv.h"
#include "pc/pc_lifecycle.h"

typedef struct lc_slot {
    int32_t  vpid;
    int32_t  host_pid;
    uint64_t host_starttime;
    uint64_t last_ticks;
    uint64_t last_active_ns;
    int      frozen;
} lc_slot_t;

typedef struct lc_ctx {
    int      in_bg;
    int      disable_auto_freeze;
    uint32_t idle_timeout_ms;
    uint64_t bg_since_ms;
    uint64_t freeze_ok;
    uint64_t resume_ok;
    uint64_t sweep_resumed;
    uint64_t auto_freeze_count;
    uint64_t freeze_rejected_protected;
    uint64_t freeze_rejected_starttime;
    uint64_t last_resume_us;
    uint64_t max_resume_us;
    lc_slot_t slots[PC_VPID_SLOTS];
} lc_ctx_t;

static lc_ctx_t g_lc;

static uint64_t now_mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int read_proc_stat_live(int32_t host_pid,
                               char *out_state,
                               uint64_t *out_ticks,
                               uint64_t *out_starttime) {
    if (host_pid <= 0) return -1;
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/stat", host_pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    char buf[1024];
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = '\0';
    return pc_lifecycle_parse_proc_stat(buf, out_state, out_ticks, out_starttime);
}

static int is_slot_protected(const pc_vpid_entry_t *e) {
    if (!e) return 1;
    if (e->host_pid <= 0 || e->host_pid == (int32_t)getpid()) return 1;
    if (g_binderd_pid > 0 && e->host_pid == g_binderd_pid) return 1;
    if (g_guest_pid > 0 && e->host_pid == g_guest_pid) return 1;
    return pc_lifecycle_is_protected_exe(e->vpid, e->guest_exe);
}

static int wait_proc_stopped(int32_t host_pid, uint64_t expect_st, uint32_t wait_ms) {
    uint64_t deadline = boot_now_ms() + wait_ms;
    for (;;) {
        char st = 0;
        uint64_t rt_st = 0u;
        if (read_proc_stat_live(host_pid, &st, NULL, &rt_st) != 0) return -1;
        if (rt_st != expect_st) return -3;
        if (st == 'T' || st == 't') return 0;
        if (boot_now_ms() >= deadline) return -1;
        usleep(1000);
    }
}

static int wait_proc_resumed(int32_t host_pid, uint64_t expect_st, uint32_t wait_ms) {
    uint64_t deadline = boot_now_ms() + wait_ms;
    for (;;) {
        char st = 0;
        uint64_t rt_st = 0u;
        if (read_proc_stat_live(host_pid, &st, NULL, &rt_st) != 0) return -1;
        if (rt_st != expect_st) return -3;
        if (st != 'T' && st != 't') return 0;
        if (boot_now_ms() >= deadline) return -1;
        usleep(1000);
    }
}

/* 核验 vpid 槽位实时存活且 /proc/<host_pid>/stat 第 22 字段与期望值严格一致 */
static int verify_vpid_live(int32_t vpid,
                            uint64_t req_starttime,
                            int require_req_st,
                            int *out_slot,
                            pc_vpid_entry_t *out_entry,
                            char *out_state,
                            uint64_t *out_ticks,
                            uint64_t *out_rt_st) {
    if (!g_vtab || vpid <= 0) return -ESRCH;
    int slot = pc_vpid_find_vpid(g_vtab, vpid);
    if (slot < 0) return -ESRCH;
    pc_vpid_entry_t *e = &g_vtab->e[slot];
    if (atomic_load(&e->state) != PC_VP_LIVE || e->host_pid <= 0) return -ESRCH;

    char st = 0;
    uint64_t ticks = 0u, rt_st = 0u;
    if (read_proc_stat_live(e->host_pid, &st, &ticks, &rt_st) != 0) return -ESRCH;

    if (e->host_starttime != 0u && rt_st != e->host_starttime) {
        g_lc.freeze_rejected_starttime++;
        return -ESRCH;
    }
    if (require_req_st && req_starttime == 0u) {
        g_lc.freeze_rejected_starttime++;
        return -ESRCH;
    }
    if (req_starttime != 0u && rt_st != req_starttime) {
        g_lc.freeze_rejected_starttime++;
        return -ESRCH;
    }
    if (out_slot) *out_slot = slot;
    if (out_entry) *out_entry = *e;
    if (out_state) *out_state = st;
    if (out_ticks) *out_ticks = ticks;
    if (out_rt_st) *out_rt_st = rt_st;
    return 0;
}

static void sync_slot_active(int slot, const pc_vpid_entry_t *e, uint64_t rt_st, uint64_t ticks) {
    lc_slot_t *ls = &g_lc.slots[slot];
    if (ls->vpid != e->vpid || ls->host_pid != e->host_pid || ls->host_starttime != rt_st) {
        ls->vpid = e->vpid;
        ls->host_pid = e->host_pid;
        ls->host_starttime = rt_st;
        ls->last_ticks = ticks;
        ls->last_active_ns = now_mono_ns();
        ls->frozen = 0;
        return;
    }
    if (ticks > ls->last_ticks) {
        ls->last_ticks = ticks;
        ls->last_active_ns = now_mono_ns();
    }
}

static int parse_host_caps_disable_freeze(void) {
    char path[600];
    snprintf(path, sizeof path, "%s/host_caps.json", g_boot.diag);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    char buf[4096]; /* PC_ALLOW: 诊断 JSON 读取缓冲，与页大小无关 */
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = '\0';
    const char *p = strstr(buf, "\"disable_auto_freeze\"");
    if (!p) return 0;
    p = strchr(p, ':');
    if (!p) return 0;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    if (strncmp(p, "true", 4) == 0 || *p == '1') return 1;
    return 0;
}

void boot_lifecycle_init(void) {
    memset(&g_lc, 0, sizeof g_lc);
    g_lc.idle_timeout_ms = PC_LIFECYCLE_IDLE_DEFAULT_MS;
    g_lc.disable_auto_freeze = parse_host_caps_disable_freeze();
}

static int stop_one_verified(int slot, const pc_vpid_entry_t *e, uint64_t rt_st, uint64_t ticks) {
    if (is_slot_protected(e)) {
        g_lc.freeze_rejected_protected++;
        return -1;
    }
    sync_slot_active(slot, e, rt_st, ticks);
    if (kill((pid_t)e->host_pid, SIGSTOP) != 0) {
        return -errno;
    }
    int wr = wait_proc_stopped(e->host_pid, rt_st, PC_LIFECYCLE_STOP_WAIT_MS);
    if (wr != 0) {
        /* 未能在限定时间内确认进入停止态，立即尝试恢复以防半冻状态 */
        (void)kill((pid_t)e->host_pid, SIGCONT);
        return wr == -3 ? -ESRCH : -ETIMEDOUT;
    }
    g_lc.slots[slot].frozen = 1;
    g_lc.freeze_ok++;
    return 0;
}

static int resume_one_verified(int slot, const pc_vpid_entry_t *e, uint64_t rt_st, uint64_t ticks, int is_sweep) {
    uint64_t t0 = now_mono_ns();
    sync_slot_active(slot, e, rt_st, ticks);
    if (kill((pid_t)e->host_pid, SIGCONT) != 0) {
        return -errno;
    }
    int wr = wait_proc_resumed(e->host_pid, rt_st, PC_LIFECYCLE_RESUME_WAIT_MS);
    if (wr != 0) {
        return wr == -3 ? -ESRCH : -ETIMEDOUT;
    }
    uint64_t dur_us = (now_mono_ns() - t0) / 1000u;
    g_lc.last_resume_us = dur_us;
    if (dur_us > g_lc.max_resume_us) g_lc.max_resume_us = dur_us;
    g_lc.slots[slot].frozen = 0;
    g_lc.resume_ok++;
    if (is_sweep) g_lc.sweep_resumed++;
    return 0;
}

uint32_t boot_lifecycle_sweep_resume(void) {
    if (!g_vtab) return 0u;
    uint32_t resumed = 0u;
    for (uint32_t i = 0; i < PC_VPID_SLOTS; i++) {
        pc_vpid_entry_t *e = &g_vtab->e[i];
        if (atomic_load(&e->state) != PC_VP_LIVE || e->host_pid <= 0) {
            g_lc.slots[i].frozen = 0;
            continue;
        }
        if (e->host_pid == (int32_t)getpid() || (g_binderd_pid > 0 && e->host_pid == g_binderd_pid)) {
            continue;
        }
        char st = 0;
        uint64_t ticks = 0u, rt_st = 0u;
        if (read_proc_stat_live(e->host_pid, &st, &ticks, &rt_st) != 0) {
            g_lc.slots[i].frozen = 0;
            continue;
        }
        if (e->host_starttime != 0u && rt_st != e->host_starttime) {
            g_lc.slots[i].frozen = 0;
            continue;
        }
        if (st == 'T' || st == 't' || g_lc.slots[i].frozen) {
            if (resume_one_verified((int)i, e, rt_st, ticks, 1) == 0) {
                resumed++;
            }
        }
    }
    return resumed;
}

void boot_lifecycle_tick(void) {
    if (!g_vtab || !g_lc.in_bg || g_lc.disable_auto_freeze) return;
    uint64_t now_ms = boot_now_ms();
    if (now_ms < g_lc.bg_since_ms) return;
    uint64_t elapsed = now_ms - g_lc.bg_since_ms;
    for (uint32_t i = 0; i < PC_VPID_SLOTS; i++) {
        pc_vpid_entry_t *e = &g_vtab->e[i];
        if (atomic_load(&e->state) != PC_VP_LIVE || e->host_pid <= 0) continue;
        int prot = is_slot_protected(e);
        char st = 0;
        uint64_t ticks = 0u, rt_st = 0u;
        if (read_proc_stat_live(e->host_pid, &st, &ticks, &rt_st) != 0) continue;
        if (e->host_starttime != 0u && rt_st != e->host_starttime) continue;
        sync_slot_active((int)i, e, rt_st, ticks);
        int is_stopped = (st == 'T' || st == 't' || g_lc.slots[i].frozen);
        if (pc_lifecycle_should_auto_freeze(g_lc.in_bg, g_lc.disable_auto_freeze,
                                            prot, is_stopped, elapsed, g_lc.idle_timeout_ms)) {
            if (stop_one_verified((int)i, e, rt_st, ticks) == 0) {
                g_lc.auto_freeze_count++;
            }
        }
    }
}

/* 解析文本键值参数，拒绝换行与控制字符 */
static int text_has_bad_char(const char *buf, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)buf[i];
        if (ch == '\0' || ch == '\r' || ch == '\n') return 1;
    }
    return 0;
}

static int parse_u64_exact(const char *s, uint64_t *out) {
    if (!s || *s == '\0') return -1;
    uint64_t val = 0u;
    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '9') return -1;
        uint64_t d = (uint64_t)(*p - '0');
        if (val > (UINT64_MAX - d) / 10u) return -1;
        val = val * 10u + d;
    }
    *out = val;
    return 0;
}

static int parse_freeze_text(const char *buf, uint32_t n, pc_freeze_req_t *out) {
    memset(out, 0, sizeof *out);
    if (text_has_bad_char(buf, n)) return -EINVAL;
    char copy[512];
    if (n == 0u || n >= sizeof copy) return -EINVAL;
    memcpy(copy, buf, n);
    copy[n] = '\0';

    int has_action = 0;
    char *save = NULL;
    for (char *tok = strtok_r(copy, " \t", &save); tok; tok = strtok_r(NULL, " \t", &save)) {
        char *eq = strchr(tok, '=');
        if (!eq) return -EINVAL;
        *eq = '\0';
        const char *k = tok;
        const char *v = eq + 1;
        if (strcmp(k, "action") == 0) {
            if (strcmp(v, "stop") == 0) out->action = PC_FREEZE_STOP;
            else if (strcmp(v, "resume") == 0) out->action = PC_FREEZE_RESUME;
            else if (strcmp(v, "sweep") == 0) out->action = PC_FREEZE_SWEEP;
            else return -EINVAL;
            has_action = 1;
        } else if (strcmp(k, "vpid") == 0) {
            uint64_t uv = 0u;
            if (parse_u64_exact(v, &uv) != 0 || uv == 0u || uv > (uint64_t)INT32_MAX) return -EINVAL;
            out->vpid = (int32_t)uv;
        } else if (strcmp(k, "host_starttime") == 0) {
            uint64_t uv = 0u;
            if (parse_u64_exact(v, &uv) != 0) return -EINVAL;
            out->host_starttime = uv;
        } else {
            return -EINVAL;
        }
    }
    if (!has_action) return -EINVAL;
    return 0;
}

int boot_lifecycle_cmd_freeze(const char *buf, uint32_t n, char *resp, size_t cap, size_t *out_len) {
    pc_freeze_req_t req;
    int looks_text = (n >= 7u && strncmp(buf, "action=", 7u) == 0) ||
                     (n >= 5u && strncmp(buf, "vpid=", 5u) == 0) ||
                     (n >= 15u && strncmp(buf, "host_starttime=", 15u) == 0);
    int is_bin = (n == sizeof(pc_freeze_req_t) && !looks_text);
    if (is_bin) {
        memcpy(&req, buf, sizeof req);
    } else {
        int pr = parse_freeze_text(buf, n, &req);
        if (pr != 0) {
            *out_len = (size_t)snprintf(resp, cap, "{\"ok\":0,\"err\":\"invalid_args\"}");
            return pr;
        }
    }

    if (req.idle_timeout_ms != 0u &&
        (req.idle_timeout_ms < PC_LIFECYCLE_IDLE_MIN_MS ||
         req.idle_timeout_ms > PC_LIFECYCLE_IDLE_MAX_MS)) {
        *out_len = (size_t)snprintf(resp, cap, "{\"ok\":0,\"err\":\"idle_ms_out_of_range\"}");
        return -EINVAL;
    }

    if (req.action == PC_FREEZE_SWEEP) {
        if (req.flags != 0u) {
            *out_len = (size_t)snprintf(resp, cap, "{\"ok\":0,\"err\":\"invalid_flags\"}");
            return -EINVAL;
        }
        uint32_t count = boot_lifecycle_sweep_resume();
        *out_len = (size_t)snprintf(resp, cap, "{\"ok\":1,\"action\":\"sweep\",\"resumed\":%u}", count);
        return 0;
    }

    if (req.flags != 0u || req.action > PC_FREEZE_SWEEP || req.vpid <= 0) {
        *out_len = (size_t)snprintf(resp, cap, "{\"ok\":0,\"err\":\"invalid_req\"}");
        return -EINVAL;
    }

    int slot = -1;
    pc_vpid_entry_t ent;
    char st = 0;
    uint64_t ticks = 0u, rt_st = 0u;
    int vr = verify_vpid_live(req.vpid, req.host_starttime,
                              req.action == PC_FREEZE_STOP ? 1 : 0,
                              &slot, &ent, &st, &ticks, &rt_st);
    if (vr != 0) {
        *out_len = (size_t)snprintf(resp, cap,
                                    "{\"ok\":0,\"err\":\"starttime_or_vpid_mismatch\",\"vpid\":%d}",
                                    req.vpid);
        return -ESRCH;
    }

    if (req.action == PC_FREEZE_STOP) {
        int rc = stop_one_verified(slot, &ent, rt_st, ticks);
        if (rc == -1) {
            *out_len = (size_t)snprintf(resp, cap,
                                        "{\"ok\":0,\"err\":\"protected\",\"vpid\":%d}",
                                        req.vpid);
            return -1;
        }
        if (rc != 0) {
            *out_len = (size_t)snprintf(resp, cap,
                                        "{\"ok\":0,\"err\":\"stop_failed\",\"rc\":%d,\"vpid\":%d}",
                                        rc, req.vpid);
            return rc;
        }
        *out_len = (size_t)snprintf(resp, cap,
                                    "{\"ok\":1,\"action\":\"stop\",\"vpid\":%d,\"host_pid\":%d,\"host_starttime\":%llu}",
                                    req.vpid, ent.host_pid, (unsigned long long)rt_st);
        return 0;
    }

    int rc = resume_one_verified(slot, &ent, rt_st, ticks, 0);
    if (rc != 0) {
        *out_len = (size_t)snprintf(resp, cap,
                                    "{\"ok\":0,\"err\":\"resume_failed\",\"rc\":%d,\"vpid\":%d}",
                                    rc, req.vpid);
        return rc;
    }
    *out_len = (size_t)snprintf(resp, cap,
                                "{\"ok\":1,\"action\":\"resume\",\"vpid\":%d,\"host_pid\":%d,\"last_resume_us\":%llu}",
                                req.vpid, ent.host_pid, (unsigned long long)g_lc.last_resume_us);
    return 0;
}

static void json_escape_exe(const char *src, char *dst, size_t cap) {
    size_t o = 0;
    for (const char *p = src; p && *p && o + 2 < cap; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '"' || c == '\\') {
            dst[o++] = '\\';
            dst[o++] = (char)c;
        } else if (c >= 0x20u && c < 0x7fu) {
            dst[o++] = (char)c;
        }
    }
    dst[o] = '\0';
}

static size_t format_lifecycle_json(char *out, size_t cap) {
    size_t pos = 0;
    int w = snprintf(out + pos, cap - pos,
                     "{\"in_bg\":%d,\"disable_auto_freeze\":%d,\"idle_timeout_ms\":%u,"
                     "\"bg_elapsed_ms\":%llu,"
                     "\"freeze_ok\":%llu,\"resume_ok\":%llu,\"sweep_resumed\":%llu,"
                     "\"auto_freeze_count\":%llu,"
                     "\"freeze_rejected_protected\":%llu,\"freeze_rejected_starttime\":%llu,"
                     "\"last_resume_us\":%llu,\"max_resume_us\":%llu,\"procs\":[",
                     g_lc.in_bg,
                     g_lc.disable_auto_freeze,
                     g_lc.idle_timeout_ms,
                     (unsigned long long)(g_lc.in_bg ? (boot_now_ms() >= g_lc.bg_since_ms ? boot_now_ms() - g_lc.bg_since_ms : 0u) : 0u),
                     (unsigned long long)g_lc.freeze_ok,
                     (unsigned long long)g_lc.resume_ok,
                     (unsigned long long)g_lc.sweep_resumed,
                     (unsigned long long)g_lc.auto_freeze_count,
                     (unsigned long long)g_lc.freeze_rejected_protected,
                     (unsigned long long)g_lc.freeze_rejected_starttime,
                     (unsigned long long)g_lc.last_resume_us,
                     (unsigned long long)g_lc.max_resume_us);
    if (w > 0 && (size_t)w < cap) pos += (size_t)w;

    int first = 1;
    for (uint32_t i = 0; g_vtab && i < PC_VPID_SLOTS && pos + 360 < cap; i++) {
        pc_vpid_entry_t *e = &g_vtab->e[i];
        uint32_t vs = atomic_load(&e->state);
        if (vs == PC_VP_FREE) continue;

        uint32_t lstate = PC_LC_EXITED;
        int prot = is_slot_protected(e);
        uint64_t rt_st = e->host_starttime;
        uint64_t ticks = g_lc.slots[i].last_ticks;
        char proc_ch = '?';
        if (vs == PC_VP_LIVE && e->host_pid > 0) {
            char st = 0;
            uint64_t cur_st = 0u, cur_ticks = 0u;
            if (read_proc_stat_live(e->host_pid, &st, &cur_ticks, &cur_st) == 0 &&
                (e->host_starttime == 0u || cur_st == e->host_starttime)) {
                rt_st = cur_st;
                ticks = cur_ticks;
                proc_ch = st;
                sync_slot_active((int)i, e, cur_st, cur_ticks);
                if (prot) lstate = PC_LC_PROTECTED;
                else if (st == 'T' || st == 't') lstate = PC_LC_STOPPED;
                else if (st == 'Z') lstate = PC_LC_EXITED;
                else lstate = PC_LC_RUNNING;
            }
        } else if (vs == PC_VP_RESERVED && prot) {
            lstate = PC_LC_PROTECTED;
        }
        char esc_exe[200];
        json_escape_exe(e->guest_exe, esc_exe, sizeof esc_exe);
        w = snprintf(out + pos, cap - pos,
                     "%s{\"vpid\":%d,\"host_pid\":%d,\"host_starttime\":%llu,"
                     "\"state\":%u,\"proc_stat\":\"%c\",\"protected\":%d,"
                     "\"ticks\":%llu,\"exe\":\"%s\"}",
                     first ? "" : ",",
                     e->vpid, e->host_pid, (unsigned long long)rt_st,
                     lstate, proc_ch, prot,
                     (unsigned long long)ticks, esc_exe);
        if (w > 0 && pos + (size_t)w < cap) {
            pos += (size_t)w;
            first = 0;
        } else {
            break;
        }
    }
    if (pos + 3 < cap) {
        out[pos++] = ']';
        out[pos++] = '}';
        out[pos] = '\0';
    }
    return pos;
}

int boot_lifecycle_cmd_lifecycle(const char *buf, uint32_t n, char *resp, size_t cap, size_t *out_len) {
    if (n > 0u) {
        if (text_has_bad_char(buf, n)) {
            *out_len = (size_t)snprintf(resp, cap, "{\"ok\":0,\"err\":\"invalid_payload\"}");
            return -EINVAL;
        }
        char copy[512];
        if (n >= sizeof copy) {
            *out_len = (size_t)snprintf(resp, cap, "{\"ok\":0,\"err\":\"payload_too_long\"}");
            return -EINVAL;
        }
        memcpy(copy, buf, n);
        copy[n] = '\0';

        if (!(n == 6u && strcmp(copy, "status") == 0)) {
            int new_bg = g_lc.in_bg;
            int bg_set = 0;
            uint32_t new_idle = g_lc.idle_timeout_ms;
            int new_disable = g_lc.disable_auto_freeze;

            char *save = NULL;
            for (char *tok = strtok_r(copy, " \t", &save); tok; tok = strtok_r(NULL, " \t", &save)) {
                if (strcmp(tok, "status") == 0) continue;
                char *eq = strchr(tok, '=');
                if (!eq) {
                    *out_len = (size_t)snprintf(resp, cap, "{\"ok\":0,\"err\":\"invalid_kv\"}");
                    return -EINVAL;
                }
                *eq = '\0';
                const char *k = tok;
                const char *v = eq + 1;
                if (strcmp(k, "bg") == 0) {
                    if (strcmp(v, "0") == 0) new_bg = 0;
                    else if (strcmp(v, "1") == 0) new_bg = 1;
                    else {
                        *out_len = (size_t)snprintf(resp, cap, "{\"ok\":0,\"err\":\"invalid_bg\"}");
                        return -EINVAL;
                    }
                    bg_set = 1;
                } else if (strcmp(k, "idle_ms") == 0) {
                    uint64_t uv = 0u;
                    if (parse_u64_exact(v, &uv) != 0 ||
                        uv < PC_LIFECYCLE_IDLE_MIN_MS ||
                        uv > PC_LIFECYCLE_IDLE_MAX_MS) {
                        *out_len = (size_t)snprintf(resp, cap, "{\"ok\":0,\"err\":\"idle_ms_out_of_range\"}");
                        return -EINVAL;
                    }
                    new_idle = (uint32_t)uv;
                } else if (strcmp(k, "disable_auto_freeze") == 0) {
                    if (strcmp(v, "0") == 0) new_disable = 0;
                    else if (strcmp(v, "1") == 0) new_disable = 1;
                    else {
                        *out_len = (size_t)snprintf(resp, cap, "{\"ok\":0,\"err\":\"invalid_disable_flag\"}");
                        return -EINVAL;
                    }
                } else {
                    *out_len = (size_t)snprintf(resp, cap, "{\"ok\":0,\"err\":\"unknown_key\"}");
                    return -EINVAL;
                }
            }
            g_lc.idle_timeout_ms = new_idle;
            g_lc.disable_auto_freeze = new_disable;
            if (bg_set) {
                if (new_bg && !g_lc.in_bg) {
                    g_lc.in_bg = 1;
                    g_lc.bg_since_ms = boot_now_ms();
                } else if (!new_bg) {
                    g_lc.in_bg = 0;
                    g_lc.bg_since_ms = 0u;
                    (void)boot_lifecycle_sweep_resume();
                }
            }
        }
    }
    *out_len = format_lifecycle_json(resp, cap);
    return 0;
}
