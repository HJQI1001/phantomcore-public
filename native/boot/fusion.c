/* PhantomCore Phase 4 (M4-1a): 监督进程侧融合模式会话注册表与虚拟 displayId=0 同步。
 * 通过 ctl.sock 的 PC_CTL_FUSION_SESSION (17) 管理最多 4 个并发会话（q4-2 = A），
 * 维护单一前台 DISPLAY 租约并原子持久化 files/run/fusion_sessions.json，
 * 同时向 Guest 共享属性区同步 pc.fusion.* 只读视图。
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "boot_priv.h"
#include "pc/pc_fusion.h"

static pc_fusion_registry_t g_fus;

static int write_atomic_0600(const char *path, const char *data, size_t len) {
    char tmp[640];
    int tn = snprintf(tmp, sizeof tmp, "%s.tmp.%d", path, (int)getpid());
    if (tn <= 0 || (size_t)tn >= sizeof tmp) return -ENAMETOOLONG;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return -errno;
    size_t off = 0u;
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
    if (rename(tmp, path) != 0) {
        int err = -errno;
        unlink(tmp);
        return err;
    }
    return 0;
}

static size_t format_fusion_json(char *out, size_t cap) {
    if (cap < 64u) return 0u;
    int inv_ok = (pc_fusion_reg_check_invariants(&g_fus) == 0) ? 1 : 0;
    size_t pos = 0u;
    int w = snprintf(out + pos, cap - pos,
                     "{\"ok\":1,\"max_sessions\":%u,\"count\":%u,\"active_session_id\":%u,"
                     "\"lease_gen\":%llu,\"reported_display_id\":0,"
                     "\"reject_cap\":%llu,\"reject_invalid\":%llu,\"invariant_ok\":%d,"
                     "\"sessions\":[",
                     PC_FUSION_MAX_SESSIONS,
                     g_fus.count,
                     g_fus.active_session_id,
                     (unsigned long long)g_fus.lease_gen,
                     (unsigned long long)g_fus.reject_cap,
                     (unsigned long long)g_fus.reject_invalid,
                     inv_ok);
    if (w > 0 && (size_t)w < cap) pos += (size_t)w;

    int first = 1;
    for (uint32_t i = 0u; i < PC_FUSION_MAX_SESSIONS && pos + 320u < cap; i++) {
        const pc_fusion_session_t *s = &g_fus.slots[i];
        if (s->session_id == 0u) continue;
        w = snprintf(out + pos, cap - pos,
                     "%s{\"session_id\":%u,\"vuid\":%u,\"host_task_id\":%d,"
                     "\"virtual_display_id\":%u,\"reported_display_id\":%u,"
                     "\"flags\":%u,\"state\":%u,\"sink_mode\":\"%s\",\"label\":\"%s\"}",
                     first ? "" : ",",
                     s->session_id,
                     s->vuid,
                     s->host_task_id,
                     s->virtual_display_id,
                     s->reported_display_id,
                     s->flags,
                     s->state,
                     pc_fusion_sink_name(s->state),
                     s->label);
        if (w > 0 && pos + (size_t)w < cap) {
            pos += (size_t)w;
            first = 0;
        } else {
            break;
        }
    }
    if (pos + 3u < cap) {
        out[pos++] = ']';
        out[pos++] = '}';
        out[pos] = '\0';
    }
    return pos;
}

void boot_fusion_sync_props(void) {
    static char snap[8192];
    size_t n = format_fusion_json(snap, sizeof snap);
    if (n > 0u && g_boot.run[0] != '\0') {
        char path[600];
        snprintf(path, sizeof path, "%s/fusion_sessions.json", g_boot.run);
        (void)write_atomic_0600(path, snap, n);
    }

    char val[32];
    (void)boot_prop_reset("pc.fusion.reported_display_id", "0");
    snprintf(val, sizeof val, "%u", g_fus.active_session_id);
    (void)boot_prop_reset("pc.fusion.active_session", val);
    snprintf(val, sizeof val, "%u", g_fus.count);
    (void)boot_prop_reset("pc.fusion.session_count", val);
    snprintf(val, sizeof val, "%u", PC_FUSION_MAX_SESSIONS);
    (void)boot_prop_reset("pc.fusion.max_sessions", val);
    snprintf(val, sizeof val, "%llu", (unsigned long long)g_fus.lease_gen);
    (void)boot_prop_reset("pc.fusion.lease_gen", val);
}

void boot_fusion_init(void) {
    pc_fusion_reg_init(&g_fus);
}

static int parse_u32_exact(const char *s, uint32_t *out) {
    if (!s || *s == '\0') return -1;
    uint64_t val = 0u;
    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '9') return -1;
        val = val * 10u + (uint64_t)(*p - '0');
        if (val > UINT32_MAX) return -1;
    }
    *out = (uint32_t)val;
    return 0;
}

static int parse_i32_exact(const char *s, int32_t *out) {
    if (!s || *s == '\0') return -1;
    int neg = 0;
    const char *p = s;
    if (*p == '-') {
        neg = 1;
        p++;
    }
    if (*p == '\0') return -1;
    uint64_t val = 0u;
    uint64_t limit = neg ? ((uint64_t)INT32_MAX + 1u) : (uint64_t)INT32_MAX;
    for (; *p; p++) {
        if (*p < '0' || *p > '9') return -1;
        val = val * 10u + (uint64_t)(*p - '0');
        if (val > limit) return -1;
    }
    if (neg) {
        *out = (val == (uint64_t)INT32_MAX + 1u) ? INT32_MIN : -(int32_t)val;
    } else {
        *out = (int32_t)val;
    }
    return 0;
}

static int reject_cmd(char *resp, size_t cap, size_t *out_len, int rc, const char *err_code) {
    *out_len = (size_t)snprintf(resp, cap,
                                "{\"ok\":0,\"err\":\"%s\",\"reject_cap\":%llu,\"reject_invalid\":%llu}",
                                err_code,
                                (unsigned long long)g_fus.reject_cap,
                                (unsigned long long)g_fus.reject_invalid);
    return rc;
}

int boot_fusion_cmd(const char *buf, uint32_t n, char *resp, size_t cap, size_t *out_len) {
    if (n == 0u) {
        *out_len = format_fusion_json(resp, cap);
        return 0;
    }
    for (uint32_t i = 0u; i < n; i++) {
        unsigned char c = (unsigned char)buf[i];
        if (c == '\0' || c == '\r' || c == '\n') {
            g_fus.reject_invalid++;
            return reject_cmd(resp, cap, out_len, -EINVAL, "invalid_payload");
        }
    }
    char copy[512];
    if (n >= sizeof copy) {
        g_fus.reject_invalid++;
        return reject_cmd(resp, cap, out_len, -EINVAL, "payload_too_long");
    }
    memcpy(copy, buf, n);
    copy[n] = '\0';

    if (strcmp(copy, "list") == 0 || strcmp(copy, "status") == 0) {
        *out_len = format_fusion_json(resp, cap);
        return 0;
    }

    const char *op = NULL;
    uint32_t id = 0u, vuid = 0u, flags = 0u, req_display_id = 0u;
    int32_t task_id = 0;
    int has_id = 0, has_vuid = 0, has_task = 0, has_flags = 0, has_display = 0;
    const char *label = NULL;

    /* 逐项解析空格分隔的 key=value；label 保留 UTF-8 且禁控制字符 */
    char *p = copy;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0') break;
        char *eq = strchr(p, '=');
        if (!eq) {
            g_fus.reject_invalid++;
            return reject_cmd(resp, cap, out_len, -EINVAL, "invalid_kv");
        }
        *eq = '\0';
        char *k = p;
        char *v = eq + 1;
        /* 若为 label= 且位于参数末尾，允许后续包含 UTF-8 字符；遇到空格则截断到下个参数 */
        char *end = v;
        while (*end && *end != ' ' && *end != '\t') end++;
        if (*end) {
            *end = '\0';
            p = end + 1;
        } else {
            p = end;
        }

        if (strcmp(k, "op") == 0) {
            op = v;
        } else if (strcmp(k, "id") == 0) {
            if (parse_u32_exact(v, &id) != 0) {
                g_fus.reject_invalid++;
                return reject_cmd(resp, cap, out_len, -EINVAL, "invalid_id");
            }
            has_id = 1;
        } else if (strcmp(k, "vuid") == 0) {
            if (parse_u32_exact(v, &vuid) != 0) {
                g_fus.reject_invalid++;
                return reject_cmd(resp, cap, out_len, -EINVAL, "invalid_vuid");
            }
            has_vuid = 1;
        } else if (strcmp(k, "task_id") == 0) {
            if (parse_i32_exact(v, &task_id) != 0) {
                g_fus.reject_invalid++;
                return reject_cmd(resp, cap, out_len, -EINVAL, "invalid_task_id");
            }
            has_task = 1;
        } else if (strcmp(k, "flags") == 0) {
            if (parse_u32_exact(v, &flags) != 0) {
                g_fus.reject_invalid++;
                return reject_cmd(resp, cap, out_len, -EINVAL, "invalid_flags");
            }
            has_flags = 1;
        } else if (strcmp(k, "reported_display_id") == 0) {
            if (parse_u32_exact(v, &req_display_id) != 0) {
                g_fus.reject_invalid++;
                return reject_cmd(resp, cap, out_len, -EINVAL, "invalid_display_id");
            }
            has_display = 1;
        } else if (strcmp(k, "label") == 0) {
            label = v;
        } else {
            g_fus.reject_invalid++;
            return reject_cmd(resp, cap, out_len, -EINVAL, "unknown_key");
        }
    }

    if (has_display && req_display_id != 0u) {
        g_fus.reject_invalid++;
        return reject_cmd(resp, cap, out_len, -EINVAL, "display_id_must_be_zero");
    }
    if (!op) {
        g_fus.reject_invalid++;
        return reject_cmd(resp, cap, out_len, -EINVAL, "missing_op");
    }
    if (strcmp(op, "list") == 0 || strcmp(op, "status") == 0) {
        *out_len = format_fusion_json(resp, cap);
        return 0;
    }

    int rc = 0;
    if (strcmp(op, "create") == 0) {
        if (!has_vuid || !label) {
            g_fus.reject_invalid++;
            return reject_cmd(resp, cap, out_len, -EINVAL, "missing_create_args");
        }
        uint32_t new_id = 0u;
        rc = pc_fusion_reg_create(&g_fus, vuid, task_id, flags, label, &new_id);
        if (rc != 0) {
            return reject_cmd(resp, cap, out_len, rc, rc == -ENOSPC ? "session_cap_full" : "invalid_create_args");
        }
    } else if (strcmp(op, "focus") == 0) {
        if (!has_id) {
            g_fus.reject_invalid++;
            return reject_cmd(resp, cap, out_len, -EINVAL, "missing_id");
        }
        rc = pc_fusion_reg_focus(&g_fus, id);
        if (rc != 0) return reject_cmd(resp, cap, out_len, rc, "session_not_found");
    } else if (strcmp(op, "background") == 0) {
        if (!has_id) {
            g_fus.reject_invalid++;
            return reject_cmd(resp, cap, out_len, -EINVAL, "missing_id");
        }
        rc = pc_fusion_reg_background(&g_fus, id);
        if (rc != 0) return reject_cmd(resp, cap, out_len, rc, "session_not_found");
    } else if (strcmp(op, "freeze") == 0) {
        if (!has_id) {
            g_fus.reject_invalid++;
            return reject_cmd(resp, cap, out_len, -EINVAL, "missing_id");
        }
        rc = pc_fusion_reg_set_frozen(&g_fus, id, 1);
        if (rc != 0) return reject_cmd(resp, cap, out_len, rc, "session_not_found");
    } else if (strcmp(op, "resume") == 0) {
        if (!has_id) {
            g_fus.reject_invalid++;
            return reject_cmd(resp, cap, out_len, -EINVAL, "missing_id");
        }
        rc = pc_fusion_reg_set_frozen(&g_fus, id, 0);
        if (rc != 0) return reject_cmd(resp, cap, out_len, rc, "session_not_found");
    } else if (strcmp(op, "update") == 0) {
        if (!has_id) {
            g_fus.reject_invalid++;
            return reject_cmd(resp, cap, out_len, -EINVAL, "missing_id");
        }
        rc = pc_fusion_reg_update(&g_fus, id, has_task, task_id, has_flags, flags, label);
        if (rc != 0) {
            return reject_cmd(resp, cap, out_len, rc, rc == -ENOENT ? "session_not_found" : "invalid_update_args");
        }
    } else if (strcmp(op, "destroy") == 0) {
        if (!has_id) {
            g_fus.reject_invalid++;
            return reject_cmd(resp, cap, out_len, -EINVAL, "missing_id");
        }
        rc = pc_fusion_reg_destroy(&g_fus, id);
        if (rc != 0) return reject_cmd(resp, cap, out_len, rc, "session_not_found");
    } else if (strcmp(op, "clear") == 0) {
        pc_fusion_reg_clear(&g_fus);
    } else {
        g_fus.reject_invalid++;
        return reject_cmd(resp, cap, out_len, -EINVAL, "unknown_op");
    }

    boot_fusion_sync_props();
    *out_len = format_fusion_json(resp, cap);
    return 0;
}
