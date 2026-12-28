/* PhantomCore M3: 虚拟 uid/gid。只改引擎记账，从不调用宿主的 set*id。
 * 语义仿 Linux：euid==0 可任意设置，否则只能在 real/effective/saved 之间切换。 */
#include <asm/unistd.h>
#include "raw.h"

#define PC_KEEP 0xffffffffu

static void sync_slot(void) {
    if (g_pc.vpid && g_pc.self_slot >= 0) {
        pc_vpid_entry_t *e = &g_pc.vpid->e[g_pc.self_slot];
        e->vuid = g_pc.euid;
        e->vgid = g_pc.egid;
    }
}

void pc_cred_from_slot(void) {
    uint32_t u = 2000, gid = 2000; /* 默认 shell */
    if (g_pc.vpid && g_pc.self_slot >= 0) {
        u = g_pc.vpid->e[g_pc.self_slot].vuid;
        gid = g_pc.vpid->e[g_pc.self_slot].vgid;
    }
    g_pc.ruid = g_pc.euid = g_pc.suid = g_pc.fsuid = u;
    g_pc.rgid = g_pc.egid = g_pc.sgid = g_pc.fsgid = gid;
    g_pc.ngroups = 0;
}

/* M3-1b: KSU GRANT_ROOT 原地更新虚拟凭据（不触碰宿主真实 Uid/Gid） */
void pc_cred_grant_ksu(uint32_t target_uid, uint32_t target_gid) {
    g_pc.ruid = g_pc.euid = g_pc.suid = g_pc.fsuid = target_uid;
    g_pc.rgid = g_pc.egid = g_pc.sgid = g_pc.fsgid = target_gid;
    sync_slot();
}

static int uid_ok(uint32_t v) { return v == g_pc.ruid || v == g_pc.euid || v == g_pc.suid; }
static int gid_ok(uint32_t v) { return v == g_pc.rgid || v == g_pc.egid || v == g_pc.sgid; }

static long set_res(int is_gid, uint32_t r, uint32_t e, uint32_t s) {
    uint32_t v[3] = { r, e, s };
    if (g_pc.euid != 0) {
        for (int i = 0; i < 3; i++)
            if (v[i] != PC_KEEP && !(is_gid ? gid_ok(v[i]) : uid_ok(v[i]))) return -EPERM;
    }
    uint32_t *pr = is_gid ? &g_pc.rgid : &g_pc.ruid;
    uint32_t *pe = is_gid ? &g_pc.egid : &g_pc.euid;
    uint32_t *ps = is_gid ? &g_pc.sgid : &g_pc.suid;
    uint32_t *pf = is_gid ? &g_pc.fsgid : &g_pc.fsuid;
    if (r != PC_KEEP) *pr = r;
    if (e != PC_KEEP) *pe = *pf = e;
    if (s != PC_KEEP) *ps = s;
    sync_slot();
    return 0;
}

long pc_cred_syscall(long nr, const uint64_t a[6]) {
    switch (nr) {
    case __NR_getuid: return g_pc.ruid;
    case __NR_geteuid: return g_pc.euid;
    case __NR_getgid: return g_pc.rgid;
    case __NR_getegid: return g_pc.egid;
    case __NR_setuid:
    case __NR_setgid: {
        int is_gid = nr == __NR_setgid;
        uint32_t v = (uint32_t)a[0];
        if (g_pc.euid == 0) return set_res(is_gid, v, v, v);
        return set_res(is_gid, PC_KEEP, v, PC_KEEP);
    }
    case __NR_setreuid:
    case __NR_setregid: {
        int is_gid = nr == __NR_setregid;
        uint32_t r = (uint32_t)a[0], e = (uint32_t)a[1];
        return set_res(is_gid, r, e, (r != PC_KEEP || e != PC_KEEP) ? e : PC_KEEP);
    }
    case __NR_setresuid: return set_res(0, (uint32_t)a[0], (uint32_t)a[1], (uint32_t)a[2]);
    case __NR_setresgid: return set_res(1, (uint32_t)a[0], (uint32_t)a[1], (uint32_t)a[2]);
    case __NR_getresuid:
    case __NR_getresgid: {
        uint32_t *r = (uint32_t *)a[0], *e = (uint32_t *)a[1], *s = (uint32_t *)a[2];
        if (!r || !e || !s) return -EFAULT;
        int is_gid = nr == __NR_getresgid;
        *r = is_gid ? g_pc.rgid : g_pc.ruid;
        *e = is_gid ? g_pc.egid : g_pc.euid;
        *s = is_gid ? g_pc.sgid : g_pc.suid;
        return 0;
    }
    case __NR_setfsuid: {
        uint32_t old = g_pc.fsuid, v = (uint32_t)a[0];
        if (g_pc.euid == 0 || uid_ok(v)) g_pc.fsuid = v;
        return old;
    }
    case __NR_setfsgid: {
        uint32_t old = g_pc.fsgid, v = (uint32_t)a[0];
        if (g_pc.euid == 0 || gid_ok(v)) g_pc.fsgid = v;
        return old;
    }
    case __NR_getgroups: {
        int size = (int)a[0];
        uint32_t *list = (uint32_t *)a[1];
        /* 没有附加组时报告一个组：有效 gid（shell 即 2000） */
        uint32_t n = g_pc.ngroups ? g_pc.ngroups : 1;
        if (size < 0) return -EINVAL;
        if (size == 0) return n;
        if ((uint32_t)size < n) return -EINVAL;
        if (!list) return -EFAULT;
        if (!g_pc.ngroups) list[0] = g_pc.egid;
        else for (uint32_t i = 0; i < n; i++) list[i] = g_pc.groups[i];
        return n;
    }
    case __NR_setgroups: {
        if (g_pc.euid != 0) return -EPERM;
        uint32_t n = (uint32_t)a[0];
        const uint32_t *list = (const uint32_t *)a[1];
        if (n > PC_NGROUPS) n = PC_NGROUPS;
        for (uint32_t i = 0; i < n; i++) g_pc.groups[i] = list[i];
        g_pc.ngroups = n;
        return 0;
    }
    default: return -ENOSYS;
    }
}
