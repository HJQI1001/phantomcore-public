/* PhantomCore M3: /proc 视图。
 *  - /proc/<vpid>/... 与 /proc/self/... 翻译成宿主 /proc/<host_pid>/...
 *  - stat/status/cmdline 合成：pid 字段换成 vpid，status 保留真实 Seccomp / TracerPid
 *  - exe 返回 Guest 路径；getdents64 过滤目录，只保留本 Guest 的进程并换成 vpid，隐藏 cloaked fd */
#include <asm/unistd.h>
#include <linux/fcntl.h>
#include <sys/stat.h>
#include "raw.h"
#include "pc/pc_proc_sanitize.h"

#define PC_MFD_CLOEXEC 1u

static _Atomic unsigned long g_eng_shm_seq = 0;

/* 仅 debuggable 构建读取 <run_dir>/test.force_no_memfd（0=正常，1=跳过 memfd，2=强制 unlink 回落） */
static int eng_shm_force_mode(void) {
    if (!g_pc.debuggable || !g_pc.run_dir[0]) return 0;
    char p[PC_ENGINE_STR + 32];
    pc_sb_t sb;
    pc_sb_init(&sb, p, sizeof p);
    pc_sb_str(&sb, g_pc.run_dir);
    pc_sb_str(&sb, "/test.force_no_memfd");
    if (sb.overflow) return 0;
    long fd = pc_sys4(__NR_openat, -100, p, O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0) return 0;
    char buf[32];
    long n = pc_sys3(__NR_read, fd, buf, sizeof buf - 1);
    pc_sys1(__NR_close, fd);
    if (n > 0) {
        buf[n] = 0;
        if (strncmp(buf, "unlink", 6) == 0) return 2;
    }
    return 1;
}

/* 引擎侧共享内存三级回落：memfd_create -> O_TMPFILE -> O_CREAT|O_EXCL + unlink（F-5 / §4.5） */
long pc_shm_engine(const char *name, long flags) {
    int mode = eng_shm_force_mode();
    long clo = (flags & O_CLOEXEC) ? O_CLOEXEC : 0;
    long fd = -1;
    if (mode == 0) {
        fd = pc_sys2(__NR_memfd_create, name ? name : "pc", clo ? PC_MFD_CLOEXEC : 0u);
        if (fd >= 0) return fd;
    }
    if (!g_pc.run_dir[0]) return fd;
    char dir[PC_ENGINE_STR + 16];
    pc_sb_t sb;
    pc_sb_init(&sb, dir, sizeof dir);
    pc_sb_str(&sb, g_pc.run_dir);
    pc_sb_str(&sb, "/tmp");
    if (sb.overflow) return -ENAMETOOLONG;
    (void)pc_sys3(__NR_mkdirat, -100, dir, 0700);
    if (mode <= 1) {
        fd = pc_sys4(__NR_openat, -100, dir, O_RDWR | O_TMPFILE | clo, 0600);
        if (fd >= 0) return fd;
    }
    long pid = pc_sys0(__NR_getpid);
    long tid = pc_sys0(__NR_gettid);
    for (int tries = 0; tries < 32; tries++) {
        unsigned long seq = atomic_fetch_add_explicit(&g_eng_shm_seq, 1ul, memory_order_relaxed);
        char fp[PC_ENGINE_STR + 80];
        pc_sb_t fsb;
        pc_sb_init(&fsb, fp, sizeof fp);
        pc_sb_str(&fsb, dir);
        pc_sb_str(&fsb, "/.shm-");
        pc_sb_i64(&fsb, pid);
        pc_sb_str(&fsb, "-");
        pc_sb_i64(&fsb, tid);
        pc_sb_str(&fsb, "-");
        pc_sb_u64(&fsb, seq);
        if (fsb.overflow) return -ENAMETOOLONG;
        fd = pc_sys4(__NR_openat, -100, fp, O_RDWR | O_CREAT | O_EXCL | clo, 0600);
        if (fd >= 0) {
            pc_sys3(__NR_unlinkat, -100, fp, 0);
            return fd;
        }
        if (fd != -EEXIST) return fd;
    }
    return fd;
}

/* 返回的 fd 交给 Guest 持有并由 Guest 自己 close()，所以留在普通低位，不放进 cloaked 区间
 * （否则过滤器会让 Guest 的 close() 得到 -EBADF 并泄漏）。CLOEXEC 跟随 Guest 的 open flags。 */
long pc_memfd_from(const void *data, size_t n, long flags) {
    long fd = pc_shm_engine("pc", flags);
    if (fd < 0) return fd;
    size_t off = 0;
    while (off < n) {
        long w = pc_sys4(__NR_pwrite64, fd, (const char *)data + off, n - off, off);
        if (w <= 0) { pc_sys1(__NR_close, fd); return w < 0 ? w : -EIO; }
        off += (size_t)w;
    }
    return fd;
}

/* 读取宿主小文件 */
static long read_host_file(const char *path, char *buf, size_t cap) {
    long fd = pc_sys4(__NR_openat, -100, path, O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0) return fd;
    size_t n = 0;
    while (n < cap - 1) {
        long r = pc_sys3(__NR_read, fd, buf + n, cap - 1 - n);
        if (r < 0) { pc_sys1(__NR_close, fd); return r; }
        if (r == 0) break;
        n += (size_t)r;
    }
    pc_sys1(__NR_close, fd);
    buf[n] = 0;
    return (long)n;
}

/* 解析 /proc 路径：返回 0 非进程项；1 进程项（*slot 为条目，-1 表示不存在）；
 * rest 指向 vpid 之后的部分（含前导 /，可能为空） */
static int proc_split(const char *g, int *slot, const char **rest, int *is_self) {
    *slot = -1;
    *is_self = 0;
    if (!pc_has_prefix_dir(g, "/proc")) return 0;
    const char *p = g + 5;
    if (*p == '/') p++;
    if (strncmp(p, "self", 4) == 0 && (p[4] == 0 || p[4] == '/')) {
        *is_self = 1;
        *slot = g_pc.self_slot;
        *rest = p + 4;
        return 1;
    }
    if (strncmp(p, "thread-self", 11) == 0 && (p[11] == 0 || p[11] == '/')) {
        *is_self = 1;
        *slot = g_pc.self_slot;
        *rest = p + 11;
        return 1;
    }
    uint64_t v;
    const char *end;
    if (!pc_parse_u64(p, &v, &end) || (*end && *end != '/')) return 0;
    *slot = g_pc.vpid ? pc_vpid_find_vpid(g_pc.vpid, (int32_t)v) : -1;
    *rest = end;
    return 1;
}

int pc_proc_map_path(const char *guest, char *out, size_t cap) {
    int slot, self;
    const char *rest;
    pc_sb_t sb;
    if (!proc_split(guest, &slot, &rest, &self)) {
        pc_strlcpy(out, guest, cap); /* /proc/meminfo 等直通宿主 */
        return 0;
    }
    if (slot < 0 || !g_pc.vpid) return -ENOENT;
    pc_sb_init(&sb, out, cap);
    pc_sb_str(&sb, "/proc/");
    pc_sb_i64(&sb, g_pc.vpid->e[slot].host_pid);
    pc_sb_str(&sb, rest);
    return sb.overflow ? -ENAMETOOLONG : 0;
}

/* stat 前：合成文件不存在于宿主映射路径时不需处理 */
void pc_proc_open_stat_prepare(pc_pathbuf_t *pb);

void pc_proc_fix_stat(const char *guest, uint32_t *uid, uint32_t *gid) {
    /* /proc/<vpid>/... 的属主报该进程的虚拟 uid/gid（ps 的 USER 列取自这里） */
    int slot, self;
    const char *rest;
    *uid = 0;
    *gid = 0;
    if (proc_split(guest, &slot, &rest, &self) && slot >= 0 && g_pc.vpid) {
        *uid = g_pc.vpid->e[slot].vuid;
        *gid = g_pc.vpid->e[slot].vgid;
    }
}

/* attr/current 或 task/<tid>/attr/current */
static int is_attr_current(const char *rest) {
    if (strcmp(rest, "/attr/current") == 0) return 1;
    if (strncmp(rest, "/task/", 6) != 0) return 0;
    const char *p = strchr(rest + 6, '/');
    return p && strcmp(p, "/attr/current") == 0;
}

/* 把文本中的宿主 pid 数字替换：仅替换独立出现的 host pid -> vpid（用于 stat 第 1 列等） */
static void translate_numbers_stat(const char *in, size_t n, pc_sb_t *out, int slot) {
    /* /proc/<pid>/stat: "pid (comm) state ppid pgrp session ..." 前几个数字字段 */
    pc_vpid_entry_t *e = &g_pc.vpid->e[slot];
    const char *p = in;
    uint64_t v;
    const char *end;
    pc_parse_u64(p, &v, &end);
    pc_sb_i64(out, e->vpid);
    /* comm 可能含空格，取最后一个 ')' */
    const char *rp = 0;
    for (const char *q = end; q < in + n; q++) if (*q == ')') rp = q;
    if (!rp) { pc_sb_mem(out, end, n - (size_t)(end - in)); return; }
    pc_sb_mem(out, end, (size_t)(rp - end) + 1);
    p = rp + 1;
    /* state */
    while (*p == ' ') pc_sb_mem(out, p++, 1);
    pc_sb_mem(out, p++, 1);
    /* ppid pgrp session */
    int32_t vals[3] = { e->vppid, e->vpgid, e->vsid };
    for (int i = 0; i < 3; i++) {
        while (*p == ' ') pc_sb_mem(out, p++, 1);
        pc_parse_u64(p, &v, &end);
        pc_sb_mem(out, " ", 0);
        pc_sb_i64(out, vals[i]);
        p = end;
    }
    pc_sb_mem(out, p, n - (size_t)(p - in));
}

static void rewrite_status(const char *in, size_t n, pc_sb_t *out, int slot) {
    pc_vpid_entry_t *e = &g_pc.vpid->e[slot];
    size_t i = 0;
    while (i < n) {
        size_t j = i;
        while (j < n && in[j] != '\n') j++;
        size_t ll = j - i;
        const char *line = in + i;
        if (strncmp(line, "Pid:\t", 5) == 0) { pc_sb_str(out, "Pid:\t"); pc_sb_i64(out, e->vpid); }
        else if (strncmp(line, "Tgid:\t", 6) == 0) { pc_sb_str(out, "Tgid:\t"); pc_sb_i64(out, e->vpid); }
        else if (strncmp(line, "PPid:\t", 6) == 0) { pc_sb_str(out, "PPid:\t"); pc_sb_i64(out, e->vppid); }
        else if (strncmp(line, "Uid:\t", 5) == 0 || strncmp(line, "Gid:\t", 5) == 0) {
            uint32_t id = line[0] == 'U' ? e->vuid : e->vgid;
            pc_sb_mem(out, line, 5);
            for (int k = 0; k < 4; k++) { pc_sb_u64(out, id); pc_sb_str(out, "\t"); }
        } else if (strncmp(line, "TracerPid:\t", 11) == 0) { pc_sb_str(out, "TracerPid:\t0"); }
        else pc_sb_mem(out, line, ll); /* Seccomp 等原样保留 */
        if (j < n) pc_sb_str(out, "\n");
        i = j + 1;
    }
}

typedef struct synth_scratch { char in[16384], outb[20480]; } synth_scratch_t;

static long synth_proc_file(const char *g, const char *rest, int slot, long flags) {
    char host[PC_PATH_MAX];
    pc_sb_t sb;
    pc_sb_t o;
    if (strcmp(rest, "/exe") == 0) return PC_PASS_DEFAULT; /* 由 readlink 处理 */
    int kind = 0;
    if (strcmp(rest, "/stat") == 0) kind = 1;
    else if (strcmp(rest, "/status") == 0) kind = 2;
    else if (strcmp(rest, "/cmdline") == 0) kind = 3;
    else if (strcmp(rest, "/mounts") == 0) return pc_proc_open_mounts(0, flags);
    else if (strcmp(rest, "/mountinfo") == 0) return pc_proc_open_mounts(1, flags);
    else if (strcmp(rest, "/maps") == 0) {
        pc_sb_init(&sb, host, sizeof host);
        pc_sb_str(&sb, "/proc/");
        pc_sb_i64(&sb, g_pc.vpid->e[slot].host_pid);
        pc_sb_str(&sb, "/maps");
        const size_t maps_cap = 262144u;
        char *min = pc_scratch_alloc(maps_cap);
        char *mout = pc_scratch_alloc(maps_cap);
        if (!min || !mout) {
            if (min) pc_scratch_free(min, maps_cap);
            if (mout) pc_scratch_free(mout, maps_cap);
            return -ENOMEM;
        }
        long mn = read_host_file(host, min, maps_cap);
        if (mn < 0) {
            pc_scratch_free(min, maps_cap);
            pc_scratch_free(mout, maps_cap);
            return mn;
        }
        int (*extra_hide)(const char *, size_t) =
            pc_overlay_should_filter_maps() ? pc_overlay_hide_maps_line : 0;
        size_t o_len = pc_proc_sanitize_maps(min, (size_t)mn, g_pc.root, g_pc.run_dir,
                                             extra_hide, mout, maps_cap);
        long mfd = pc_memfd_from(mout, o_len, flags);
        pc_scratch_free(min, maps_cap);
        pc_scratch_free(mout, maps_cap);
        return mfd;
    }
    else return PC_PASS_DEFAULT;
    pc_sb_init(&sb, host, sizeof host);
    pc_sb_str(&sb, "/proc/");
    pc_sb_i64(&sb, g_pc.vpid->e[slot].host_pid);
    pc_sb_str(&sb, rest);
    synth_scratch_t *sc = pc_scratch_alloc(sizeof *sc);
    if (!sc) return -ENOMEM;
    long n = read_host_file(host, sc->in, sizeof sc->in);
    if (n < 0) { pc_scratch_free(sc, sizeof *sc); return n; }
    pc_sb_init(&o, sc->outb, sizeof sc->outb);
    if (kind == 1) translate_numbers_stat(sc->in, (size_t)n, &o, slot);
    else if (kind == 2) rewrite_status(sc->in, (size_t)n, &o, slot);
    else {
        /* cmdline：优先用表里记录的 argv */
        const char *blob = g_pc.vpid->e[slot].guest_exe;
        size_t l = strlen(blob);
        const char *args = blob + l + 1;
        size_t room = sizeof g_pc.vpid->e[slot].guest_exe - l - 1;
        size_t m = 0;
        while (m < room && !(args[m] == 0 && (m + 1 >= room || args[m + 1] == 0))) m++;
        if (m) pc_sb_mem(&o, args, m + 1);
        else pc_sb_mem(&o, sc->in, (size_t)n);
    }
    (void)g;
    long fd = pc_memfd_from(sc->outb, o.len, flags);
    pc_scratch_free(sc, sizeof *sc);
    return fd;
}

long pc_proc_open(const char *guest, long flags, long mode) {
    int slot, self;
    const char *rest;
    /* Android 10+ SELinux Enforcing 语义：禁止直接读取 /proc/net/{unix,arp} */
    if (pc_proc_is_net_restricted(guest)) return -EACCES;
    if (!proc_split(guest, &slot, &rest, &self)) {
        if (strcmp(guest, "/proc/mounts") == 0) return pc_proc_open_mounts(0, flags);
        if (strcmp(guest, "/proc/cmdline") == 0) return pc_proc_open_cmdline(flags);
        if (strcmp(guest, "/proc/version") == 0) return pc_proc_open_version(flags);
        /* /proc 根目录必须开宿主的：rootfs/proc 是空目录，开它会让 ps 一个进程都列不出 */
        if (strcmp(guest, "/proc") == 0) return pc_sys4(__NR_openat, -100, "/proc", flags, mode);
        /* 非进程项：映射到 rootfs/proc 若存在，否则直通宿主 /proc */
        char hp[PC_PATH_MAX];
        pc_sb_t sb;
        pc_sb_init(&sb, hp, sizeof hp);
        pc_sb_str(&sb, g_pc.root);
        pc_sb_str(&sb, guest);
        long fd = pc_sys4(__NR_openat, -100, hp, flags, mode);
        if (fd != -ENOENT) return fd;
        return pc_sys4(__NR_openat, -100, guest, flags, mode);
    }
    if (slot < 0 || !g_pc.vpid) return -ENOENT;
    if (rest[0] == 0) rest = "/";
    /* 不把宿主的 SELinux 上下文透给 Guest，返回虚拟上下文 */
    if (is_attr_current(rest)) return pc_selinux_attr_current(g_pc.vpid->e[slot].vpid, flags);
    long s = synth_proc_file(guest, rest, slot, flags);
    if (s != PC_PASS_DEFAULT) return s;
    char host[PC_PATH_MAX];
    if (pc_proc_map_path(guest, host, sizeof host) != 0) return -ENOENT;
    if (flags & O_DIRECTORY || rest[0] == 0 || strcmp(rest, "/") == 0)
        return pc_sys4(__NR_openat, -100, host, flags, mode);
    return pc_sys4(__NR_openat, -100, host, flags, mode);
}

void pc_proc_open_stat_prepare(pc_pathbuf_t *pb) { (void)pb; }

/* readlink：/proc/<vpid>/exe 返回 Guest 路径；/proc/self/fd/N */
long pc_proc_readlink(const char *guest, char *out, size_t cap) {
    int slot, self;
    const char *rest;
    if (!proc_split(guest, &slot, &rest, &self)) {
        if (strcmp(guest, "/proc/self") == 0) return PC_PASS_DEFAULT;
        return PC_PASS_DEFAULT;
    }
    if (slot < 0 || !g_pc.vpid) return -ENOENT;
    if (strcmp(rest, "/exe") == 0) {
        const char *exe = g_pc.vpid->e[slot].guest_exe;
        if (!exe[0] && slot == g_pc.self_slot) exe = g_pc.exe;
        pc_strlcpy(out, exe[0] ? exe : "/", cap);
        return (long)strlen(out);
    }
    if (strncmp(rest, "/fd/", 4) == 0) {
        uint64_t fdn;
        const char *end;
        if (pc_parse_u64(rest + 4, &fdn, &end) && *end == 0 && (int)fdn >= g_pc.cloak_base) return -ENOENT;
        char host[PC_PATH_MAX], tgt[PC_PATH_MAX];
        if (pc_proc_map_path(guest, host, sizeof host)) return -ENOENT;
        long n = pc_sys4(__NR_readlinkat, -100, host, tgt, sizeof tgt - 1);
        if (n < 0) return n;
        tgt[n] = 0;
        pc_path_to_guest(tgt, out, cap);
        return (long)strlen(out);
    }
    return PC_PASS_DEFAULT;
}

/* ---------------- getdents64 过滤 ---------------- */
struct pc_dirent64 { uint64_t d_ino; int64_t d_off; unsigned short d_reclen; unsigned char d_type; char d_name[]; };

static int name_is_num(const char *s, uint64_t *v) {
    const char *end;
    if (!s[0]) return 0;
    if (!pc_parse_u64(s, v, &end)) return 0;
    return *end == 0;
}

long pc_proc_getdents(long fd, void *ubuf, size_t count) {
    char hp[PC_PATH_MAX], gp[PC_PATH_MAX];
    long n = ({
        char link[64];
        pc_sb_t sb;
        pc_sb_init(&sb, link, sizeof link);
        pc_sb_str(&sb, "/proc/self/fd/");
        pc_sb_i64(&sb, fd);
        pc_sys4(__NR_readlinkat, -100, link, hp, sizeof hp - 1);
    });
    if (n <= 0) return PC_PASS_DEFAULT;
    hp[n] = 0;
    int mode = 0; /* 1=/proc 根 2=/proc/<pid>/fd 或 task */
    if (strcmp(hp, "/proc") == 0) mode = 1;
    else if (strncmp(hp, "/proc/", 6) == 0) {
        pc_path_to_guest(hp, gp, sizeof gp);
        size_t l = strlen(gp);
        if ((l >= 3 && strcmp(gp + l - 3, "/fd") == 0) ) mode = 2;
        else if (l >= 5 && strcmp(gp + l - 5, "/task") == 0) mode = 3;
    }
    if (!mode) return PC_PASS_DEFAULT;

    const size_t tmp_cap = 32768; /* PC_ALLOW:目录项缓冲容量，与页大小无关 */
    char *tmp = pc_scratch_alloc(tmp_cap);
    if (!tmp) return -ENOMEM;
    if (count > tmp_cap) count = tmp_cap;
    char *dst = ubuf;
    size_t out = 0;
    /* 一整批都被过滤掉时不能返回 0（调用者会当成目录结束），继续读下一批 */
    while (out == 0) {
    long r = pc_sys3(__NR_getdents64, fd, tmp, count);
    if (r <= 0) { pc_scratch_free(tmp, tmp_cap); return r; }
    size_t in = 0;
    while (in < (size_t)r) {
        struct pc_dirent64 *d = (struct pc_dirent64 *)(tmp + in);
        unsigned short rl = d->d_reclen;
        if (rl == 0) break;
        int keep = 1;
        uint64_t v;
        if (name_is_num(d->d_name, &v)) {
            if (mode == 1) {
                int slot = pc_vpid_find_host(g_pc.vpid, (int32_t)v);
                if (slot < 0) keep = 0;
                else {
                    pc_sb_t sb;
                    char nm[24];
                    pc_sb_init(&sb, nm, sizeof nm);
                    pc_sb_i64(&sb, g_pc.vpid->e[slot].vpid);
                    pc_strlcpy(d->d_name, nm, rl - offsetof(struct pc_dirent64, d_name));
                }
            } else if (mode == 2 && (int)v >= g_pc.cloak_base) keep = 0;
        }
        if (keep) {
            memcpy(dst + out, d, rl);
            out += rl;
        }
        in += rl;
    }
    }
    pc_scratch_free(tmp, tmp_cap);
    return (long)out;
}
