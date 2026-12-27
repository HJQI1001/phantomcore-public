/* PhantomCore M3: 虚拟路径解析与路径类系统调用改写。
 * 规则（架构 2.3 M3 路径规则）：
 *  - dirfd + 相对路径先归一成 Guest 绝对路径；符号链接在 Guest 根内逐级解析；".." 不越过根。
 * - 其余路径映射到 <rootfs>/...；stat/fstat 报 uid=gid=0。
 *  - 其余路径映射到 <rootfs>/...；stat/fstat 报 uid=gid=0。
 *  - 出参（getcwd、readlinkat）去掉宿主前缀。 */
#include <asm/unistd.h>
#include <linux/fcntl.h>
#include <sys/stat.h>
#include <linux/fs.h>
#include <linux/xattr.h>
#include <linux/magic.h>
#include <asm/statfs.h>  /* 内核 ABI 的 struct statfs */
#include "raw.h"

#define PC_AT_FDCWD (-100)
#define PC_AT_SYMLINK_NOFOLLOW 0x100
#define PC_AT_EMPTY_PATH 0x1000 /* PC_ALLOW:Linux AT_EMPTY_PATH 标志值，与页大小无关 */
#define PC_AT_SYMLINK_FOLLOW 0x400
#define PC_MAX_LINKS 40
#ifndef AT_STATX_SYNC_TYPE
#define AT_STATX_SYNC_TYPE 0x6000
#endif

/* ---------------- 字符串拼接 ---------------- */
static int join(char *dst, const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    if (la + lb + 2 > PC_PATH_MAX) return -ENAMETOOLONG;
    memcpy(dst, a, la);
    size_t n = la;
    if (n == 0 || dst[n - 1] != '/') dst[n++] = '/';
    memcpy(dst + n, b, lb);
    dst[n + lb] = 0;
    return 0;
}

/* 把 s[0..n) 逐段追加到已规范化的绝对路径 out（长度 *po），处理 . 和 ..；不解析符号链接。
 * 直接写 out，不需要临时缓冲（SIGSYS 处理路径上不能堆叠 PATH_MAX 级局部数组）。 */
static int norm_feed(char *out, size_t *po, const char *s, size_t n) {
    size_t o = *po;
    const char *p = s, *end = s + n;
    while (p < end) {
        while (p < end && *p == '/') p++;
        if (p >= end) break;
        const char *c = p;
        while (p < end && *p != '/') p++;
        size_t l = (size_t)(p - c);
        if (l == 1 && c[0] == '.') continue;
        if (l == 2 && c[0] == '.' && c[1] == '.') {
            while (o > 1 && out[o - 1] != '/') o--;
            if (o > 1) o--;
            out[o] = 0;
            continue;
        }
        if (o + l + 2 > PC_PATH_MAX) return -ENAMETOOLONG;
        if (o > 1) out[o++] = '/';
        memcpy(out + o, c, l);
        o += l;
        out[o] = 0;
    }
    *po = o;
    return 0;
}

/* 把 base + path 规范合并到 out（base 为绝对路径，path 为绝对路径时忽略 base）。out 不得与输入重叠 */
static int norm_path(const char *base, const char *path, char *out) {
    size_t lp = strlen(path), lb = 0;
    if (path[0] == '/') {
        if (lp >= PC_PATH_MAX) return -ENAMETOOLONG;
    } else {
        lb = strlen(base);
        if (lb + lp + 2 > PC_PATH_MAX) return -ENAMETOOLONG;
    }
    size_t o = 0;
    out[o++] = '/';
    out[o] = 0;
    int r = norm_feed(out, &o, base, lb);
    if (r) return r;
    return norm_feed(out, &o, path, lp);
}

/* fd -> 宿主路径 */
static long fd_host_path(long fd, char *out, size_t cap) {
    fd = (int32_t)fd; /* fd 是 int，高 32 位不可信 */
    char link[64];
    pc_sb_t sb;
    pc_sb_init(&sb, link, sizeof link);
    pc_sb_str(&sb, "/proc/self/fd/");
    pc_sb_i64(&sb, fd);
    long n = pc_sys4(__NR_readlinkat, PC_AT_FDCWD, link, out, cap - 1);
    if (n < 0) return n;
    out[n] = 0;
    return n;
}

void pc_path_to_guest(const char *host, char *out, size_t cap) {
    if (pc_overlay_strip_host_prefix(host, out, cap)) return;
    if (g_pc.root_len && strncmp(host, g_pc.root, g_pc.root_len) == 0 &&
        (host[g_pc.root_len] == 0 || host[g_pc.root_len] == '/')) {
        const char *rest = host + g_pc.root_len;
        pc_strlcpy(out, rest[0] ? rest : "/", cap);
        return;
    }
    pc_sb_t sb;
    char tmp[PC_ENGINE_STR + 16];
    pc_sb_init(&sb, tmp, sizeof tmp);
    pc_sb_str(&sb, g_pc.run_dir);
    pc_sb_str(&sb, "/gs");
    size_t gl = sb.len;
    if (strncmp(host, tmp, gl) == 0 && (host[gl] == 0 || host[gl] == '/')) {
        pc_sb_t o;
        pc_sb_init(&o, out, cap);
        pc_sb_str(&o, "/dev/socket");
        pc_sb_str(&o, host + gl);
        return;
    }
    /* 其他宿主路径原样返回（例如匿名 fd、memfd） */
    pc_strlcpy(out, host, cap);
}

int pc_fd_guest_path(long fd, char *out, size_t cap) {
    char host[PC_PATH_MAX];
    long n = fd_host_path(fd, host, sizeof host);
    if (n < 0) return (int)n;
    pc_path_to_guest(host, out, cap);
    return 0;
}

/* 在 Guest 命名空间里读符号链接内容；host 为调用方提供的 PC_PATH_MAX 临时缓冲 */
static long guest_readlink(const char *gpath, char *out, size_t cap, char *host) {
    if (pc_has_prefix_dir(gpath, "/proc")) {
        long r = pc_proc_readlink(gpath, out, cap);
        if (r != PC_PASS_DEFAULT) return r;
    }
    int r = (pc_overlay_active() && pc_overlay_resolve_host(gpath, host, PC_PATH_MAX, 0) == 0)
        ? 0 : join(host, g_pc.root, gpath);
    if (r) return r;
    long n = pc_sys4(__NR_readlinkat, PC_AT_FDCWD, host, out, cap - 1);
    if (n >= 0) out[n] = 0;
    return n;
}

/* 判断 Guest 路径是否为符号链接（不跟随）；host 为调用方提供的 PC_PATH_MAX 临时缓冲 */
static int guest_is_link(const char *gpath, char *host) {
    struct stat st;
    if (pc_has_prefix_dir(gpath, "/proc")) {
        if (pc_proc_map_path(gpath, host, PC_PATH_MAX) != 0) return 0;
    } else if (pc_overlay_active()) {
        if (pc_overlay_resolve_host(gpath, host, PC_PATH_MAX, 0) != 0) return 0;
    } else {
        if (join(host, g_pc.root, gpath)) return 0;
    }
    long r = pc_sys4(__NR_newfstatat, PC_AT_FDCWD, host, &st, AT_SYMLINK_NOFOLLOW);
    if (r) return 0;
    return S_ISLNK(st.st_mode);
}

/* 逐级解析。入参 pb->c 为规范化的 Guest 绝对路径（兼作剩余串，会被改写），结果写入 pb->a；
 * pb->b 作宿主路径临时区，pb->d 存链接目标。全部复用调用方的缓冲，不再申请槽位。
 * follow_last 控制最后一级 */
static int resolve_links(pc_pathbuf_t *pb, int follow_last) {
    char *rest = pb->c, *out = pb->a, *tgt = pb->d;
    out[0] = '/';
    out[1] = 0;
    int links = 0;
    while (rest[0]) {
        /* 取下一段 */
        const char *p = rest;
        while (*p == '/') p++;
        if (!*p) break;
        const char *s = p;
        while (*p && *p != '/') p++;
        size_t l = (size_t)(p - s);
        const char *after = p;
        while (*after == '/') after++;
        int last = *after == 0;
        /* "." / ".." 只回到已解析过的前缀，不需要再查链接 */
        int dots = s[0] == '.' && (l == 1 || (l == 2 && s[1] == '.'));
        size_t parent = strlen(out), o = parent;
        if (o + l + 2 > PC_PATH_MAX) return -ENAMETOOLONG;
        int r = norm_feed(out, &o, s, l);
        if (r) return r;
        memmove(rest, after, strlen(after) + 1);
        if (!dots && (!last || follow_last) && guest_is_link(out, pb->b)) {
            if (++links > PC_MAX_LINKS) return -ELOOP;
            long n = guest_readlink(out, tgt, PC_PATH_MAX, pb->b);
            if (n < 0) return (int)n;
            /* rest = tgt + "/" + rest */
            size_t lt = strlen(tgt), lr = strlen(rest);
            if (lr) {
                if (lt + lr + 2 > PC_PATH_MAX) return -ENAMETOOLONG;
                size_t sep = (lt == 0 || tgt[lt - 1] != '/') ? 1 : 0;
                memmove(rest + lt + sep, rest, lr + 1);
                memcpy(rest, tgt, lt);
                if (sep) rest[lt] = '/';
            } else {
                pc_strlcpy(rest, tgt, PC_PATH_MAX);
            }
            if (tgt[0] == '/') {
                out[1] = 0; /* 绝对链接：回到根 */
            } else {
                out[parent] = 0; /* 相对链接：相对链接所在的父目录 */
            }
        }
    }
    return 0;
}

static int classify(const char *g) {
    if (strcmp(g, "/dev/binder") == 0) return PC_PK_BINDER;
    if (strcmp(g, "/dev/pc_fb0") == 0) return PC_PK_FB;
    if (pc_has_prefix_dir(g, "/proc")) return PC_PK_PROC;
    if (pc_has_prefix_dir(g, "/sys/fs/selinux")) return PC_PK_SELINUX;
    if (pc_has_prefix_dir(g, "/dev/socket") || strcmp(g, "/dev/__properties__") == 0 ||
        pc_has_prefix_dir(g, "/dev/__properties__"))
        return PC_PK_HOST;
    return PC_PK_ROOT;
}

/* 由 Guest 路径得到宿主路径 */
static int host_of(const char *g, int kind, char *out) {
    pc_sb_t sb;
    switch (kind) {
    case PC_PK_HOST:
        pc_sb_init(&sb, out, PC_PATH_MAX);
        pc_sb_str(&sb, g_pc.run_dir);
        if (pc_has_prefix_dir(g, "/dev/socket")) {
            pc_sb_str(&sb, "/gs");
            pc_sb_str(&sb, g + strlen("/dev/socket"));
        } else {
            pc_sb_str(&sb, "/props");   /* /dev/__properties__ -> files/run/props/__properties__ */
            pc_sb_str(&sb, g + strlen("/dev"));
        }
        return sb.overflow ? -ENAMETOOLONG : 0;
    case PC_PK_PROC:
        if (pc_proc_map_path(g, out, PC_PATH_MAX) == 0) return 0;
        return join(out, g_pc.root, g); /* 合成文件在 open 时单独处理 */
    default:
        if (strcmp(g, "/") == 0) {
            pc_strlcpy(out, g_pc.root, PC_PATH_MAX);
            return 0;
        }
        return join(out, g_pc.root, g);
    }
}

/* 只使用调用方的一个 pc_pathbuf_t（path 允许指向 pb->d，仅限绝对路径） */
int pc_path_resolve_ex(long dirfd, const char *path, int follow, pc_pathbuf_t *pb, int *kind, int for_write) {
    if (!path) return -EFAULT;
    /* dirfd 是 int：AT_FDCWD 常以 0x00000000ffffff9c 传入，必须截成 32 位有符号数再比较 */
    dirfd = (int32_t)dirfd;
    const char *base = "/";
    if (path[0] != '/') {
        /* 相对路径：优先查 OverlayFS dirfd 规范化缓存，退回宿主路径剥离 */
        if (dirfd == PC_AT_FDCWD) {
            long n = pc_sys2(__NR_getcwd, pb->d, PC_PATH_MAX);
            if (n < 0) return (int)n;
            pc_path_to_guest(pb->d, pb->a, PC_PATH_MAX);
            if (pb->a[0] != '/') return -ENOENT; /* cwd 不在 Guest 视图内 */
        } else if (pc_overlay_dirfd_guest_path(dirfd, pb->a, PC_PATH_MAX) != 0) {
            long n = fd_host_path(dirfd, pb->d, PC_PATH_MAX);
            if (n < 0) return (int)n;
            pc_path_to_guest(pb->d, pb->a, PC_PATH_MAX);
            if (pb->a[0] != '/') return -ENOTDIR;
        }
        base = pb->a;
    }
    int r = norm_path(base, path, pb->c);
    if (r) return r;
    r = resolve_links(pb, follow);
    if (r) return r;
    *kind = classify(pb->a);
    if (*kind == PC_PK_ROOT && pc_overlay_active()) {
        if (for_write) return 0;
        return pc_overlay_resolve_host(pb->a, pb->b, PC_PATH_MAX, 0);
    }
    return host_of(pb->a, *kind, pb->b);
}

int pc_path_resolve(long dirfd, const char *path, int follow, pc_pathbuf_t *pb, int *kind) {
    return pc_path_resolve_ex(dirfd, path, follow, pb, kind, 0);
}

/* ---------------- stat 结果修正 ---------------- */
static void fix_stat(struct stat *st, const char *guest) {
    st->st_uid = 0;
    st->st_gid = 0;
    (void)guest;
}
/* bionic 属性区要求 st_uid=st_gid=0，已由 fix_stat 满足 */

struct pc_statx_min { uint32_t mask, blksize; uint64_t attributes; uint32_t nlink, uid, gid; };

static long do_fstat_fd(long fd, struct stat *st, long flags) {
    long r = pc_sys4(__NR_newfstatat, fd, "", st, flags | PC_AT_EMPTY_PATH);
    if (r == 0) fix_stat(st, 0);
    return r;
}

/* ---------------- 虚拟节点的元数据 ---------------- */
/* /dev/binder 与 /dev/pc_fb0 在 rootfs 里没有实体文件，stat/access 由引擎直接应答 */
static int is_vdev(int kind) { return kind == PC_PK_BINDER || kind == PC_PK_FB; }
static unsigned vdev_minor(int kind) { return kind == PC_PK_BINDER ? 55 : 56; }

static long vdev_stat(int kind, struct stat *st) {
    memset(st, 0, sizeof *st);
    st->st_mode = S_IFCHR | 0666;
    st->st_nlink = 1;
    st->st_rdev = (10u << 8) | vdev_minor(kind);
    st->st_blksize = 4096; /* PC_ALLOW:虚拟字符设备的 st_blksize 固定值，与宿主页大小无关 */
    return 0;
}

static long vdev_statx(int kind, struct statx *sx) {
    memset(sx, 0, sizeof *sx);
    sx->stx_mask = STATX_BASIC_STATS;
    sx->stx_blksize = 4096; /* PC_ALLOW:同上 */
    sx->stx_mode = S_IFCHR | 0666;
    sx->stx_nlink = 1;
    sx->stx_rdev_major = 10;
    sx->stx_rdev_minor = vdev_minor(kind);
    return 0;
}

/* /sys/fs/selinux 根目录与 selinuxfs.c 提供的已知节点 */
static int selinux_known(const char *g) {
    static const char *const names[] = { "enforce", "status", "policyvers", "mls", "access", "create",
                                         "member", "relabel", "user", "context", "null", "load" };
    const char *sub = g + strlen("/sys/fs/selinux");
    if (*sub == 0) return 1;
    if (*sub++ != '/') return 0;
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (strcmp(sub, names[i]) == 0) return 1;
    return 0;
}

/* ---------------- 打开 ---------------- */
static int is_synth_proc(const char *g);

long pc_sys_openat(long dirfd, const char *path, long flags, long mode) {
    pc_pathbuf_t *pb = pc_buf_get();
    int kind, r;
    int follow = !((flags & O_NOFOLLOW) || ((flags & O_CREAT) && (flags & O_EXCL)));
    int is_write = (flags & (O_WRONLY | O_RDWR | O_CREAT | O_TRUNC | O_APPEND)) != 0;
    r = pc_path_resolve_ex(dirfd, path, follow, pb, &kind, is_write);
    if (r) goto out;
    switch (kind) {
    case PC_PK_BINDER: r = (int)pc_binder_open(flags); goto out;
    case PC_PK_FB: r = (int)pc_fb_open(flags); goto out;
    case PC_PK_PROC: {
        long s = pc_proc_open(pb->a, flags, mode);
        if (s != PC_PASS_DEFAULT) { r = (int)s; goto out; }
        break;
    }
    case PC_PK_SELINUX: {
        r = (int)pc_selinux_open(pb->a, pb->b, flags, mode);
        goto out;
    }
    case PC_PK_ROOT:
        if (pc_overlay_active() && is_write) {
            r = pc_overlay_prepare_open_write(pb->a, flags, pb->b, PC_PATH_MAX);
            if (r) goto out;
        }
        break;
    default: break;
    }
    r = (int)pc_sys4(__NR_openat, PC_AT_FDCWD, pb->b, flags & ~(long)O_NOFOLLOW, mode);
    if (r == -ELOOP && !follow) {
        /* 最后一级是符号链接且要求不跟随：O_NOFOLLOW 语义 */
        r = (int)pc_sys4(__NR_openat, PC_AT_FDCWD, pb->b, flags | O_NOFOLLOW, mode);
    }
    if (r >= 0 && kind == PC_PK_ROOT) {
        pc_overlay_on_fd_open(r, pb->a);
    }
out:
    pc_buf_put(pb);
    (void)is_synth_proc;
    return r;
}

static int is_synth_proc(const char *g) { (void)g; return 0; }

/* 路径参数位置表：返回 {dirfd 下标, path 下标, follow 标志来源} 之外的简单分类 */
long pc_path_syscall(long nr, const uint64_t a[6]) {
    pc_pathbuf_t *pb = 0;
    long r = 0;
    int kind;

    switch (nr) {
    case PC_NR_openat:
        return pc_sys_openat((long)a[0], (const char *)a[1], (long)a[2], (long)a[3]);

    case PC_NR_fstat: {
        struct stat *st = (struct stat *)a[1];
        if (!st) return -EFAULT;
        return do_fstat_fd((long)a[0], st, 0);
    }

    case PC_NR_newfstatat: {
        long flags = (long)a[3];
        struct stat *st = (struct stat *)a[2];
        if (!st) return -EFAULT;
        if ((flags & PC_AT_EMPTY_PATH) && a[1] && ((const char *)a[1])[0] == 0)
            return do_fstat_fd((long)a[0], st, flags & AT_SYMLINK_NOFOLLOW);
        pb = pc_buf_get();
        r = pc_path_resolve((long)a[0], (const char *)a[1], !(flags & AT_SYMLINK_NOFOLLOW), pb, &kind);
        if (r == 0 && is_vdev(kind)) {
            r = vdev_stat(kind, st);
        } else if (r == 0) {
            if (kind == PC_PK_PROC) pc_proc_open_stat_prepare(pb);
            r = pc_sys4(__NR_newfstatat, PC_AT_FDCWD, pb->b, st, AT_SYMLINK_NOFOLLOW);
            if (r == 0) {
                fix_stat(st, pb->a);
                if (kind == PC_PK_PROC) pc_proc_fix_stat(pb->a, &st->st_uid, &st->st_gid);
            }
        }
        pc_buf_put(pb);
        return r;
    }

    case PC_NR_statx: {
        long flags = (long)a[2];
        pb = pc_buf_get();
        if ((flags & PC_AT_EMPTY_PATH) && a[1] && ((const char *)a[1])[0] == 0) {
            r = pc_sys5(__NR_statx, (long)a[0], "", flags, a[3], a[4]);
        } else {
            r = pc_path_resolve((long)a[0], (const char *)a[1], !(flags & AT_SYMLINK_NOFOLLOW), pb, &kind);
            if (r == 0 && is_vdev(kind)) {
                r = a[4] ? vdev_statx(kind, (struct statx *)a[4]) : -EFAULT;
            } else if (r == 0) {
                if (kind == PC_PK_PROC) pc_proc_open_stat_prepare(pb);
                r = pc_sys5(__NR_statx, PC_AT_FDCWD, pb->b, (flags & ~PC_AT_EMPTY_PATH) | AT_SYMLINK_NOFOLLOW,
                            a[3], a[4]);
            }
        }
        if (r == 0 && a[4]) {
            struct pc_statx_min *sx = (struct pc_statx_min *)a[4];
            sx->uid = 0;
            sx->gid = 0;
        }
        pc_buf_put(pb);
        return r;
    }

    case PC_NR_readlinkat: {
        char *ubuf = (char *)a[2];
        int32_t bufsiz = (int32_t)a[3]; /* 内核原型是 int */
        if (bufsiz <= 0) return -EINVAL;
        if (!ubuf) return -EFAULT;
        size_t size = (size_t)bufsiz; /* 写入 ubuf 绝不超过 size */
        pb = pc_buf_get();
        if (a[1] && ((const char *)a[1])[0] == 0) {
            long n = fd_host_path((long)a[0], pb->d, PC_PATH_MAX);
            if (n < 0) { pc_buf_put(pb); return n; }
            pc_path_to_guest(pb->d, pb->a, PC_PATH_MAX);
            size_t l = strlen(pb->a);
            if (l > size) l = size;
            memcpy(ubuf, pb->a, l);
            pc_buf_put(pb);
            return (long)l;
        }
        r = pc_path_resolve((long)a[0], (const char *)a[1], 0, pb, &kind);
        if (r == 0 && kind == PC_PK_PROC) {
            long p = pc_proc_readlink(pb->a, pb->d, PC_PATH_MAX);
            if (p != PC_PASS_DEFAULT) {
                if (p >= 0) {
                    size_t l = (size_t)p > size ? size : (size_t)p;
                    memcpy(ubuf, pb->d, l);
                    p = (long)l;
                }
                pc_buf_put(pb);
                return p;
            }
        }
        if (r == 0) {
            long n = pc_sys4(__NR_readlinkat, PC_AT_FDCWD, pb->b, pb->d, PC_PATH_MAX - 1);
            if (n >= 0) {
                pb->d[n] = 0;
                /* 魔链接 /proc/<pid>/... 展开成宿主路径时翻译回 Guest 视图 */
                if (pb->d[0] == '/') pc_path_to_guest(pb->d, pb->c, PC_PATH_MAX);
                else pc_strlcpy(pb->c, pb->d, PC_PATH_MAX);
                size_t l = strlen(pb->c);
                if (l > size) l = size;
                memcpy(ubuf, pb->c, l);
                n = (long)l;
            }
            r = n;
        }
        pc_buf_put(pb);
        return r;
    }

    case PC_NR_getcwd: {
        char *ubuf = (char *)a[0];
        size_t size = (size_t)a[1];
        pb = pc_buf_get();
        long n = pc_sys2(__NR_getcwd, pb->d, PC_PATH_MAX);
        if (n < 0) { pc_buf_put(pb); return n; }
        pc_path_to_guest(pb->d, pb->a, PC_PATH_MAX);
        size_t l = strlen(pb->a) + 1;
        if (l > size) { pc_buf_put(pb); return -ERANGE; }
        memcpy(ubuf, pb->a, l);
        pc_buf_put(pb);
        return (long)l;
    }

    case PC_NR_getdents64: {
        long fd = (int32_t)a[0];
        pb = pc_buf_get();
        long n = fd_host_path(fd, pb->d, PC_PATH_MAX);
        int is_proc = 0;
        if (n > 0) {
            pc_path_to_guest(pb->d, pb->a, PC_PATH_MAX);
            /* /proc 与 /proc/<vpid>/fd 需要过滤 */
            is_proc = pc_has_prefix_dir(pb->a, "/proc");
        }
        pc_buf_put(pb);
        if (is_proc) {
            long g = pc_proc_getdents(fd, (void *)a[1], (size_t)(uint32_t)a[2]);
            if (g != PC_PASS_DEFAULT) return g;
        } else if (pc_overlay_active()) {
            long g = pc_overlay_getdents64(fd, (void *)a[1], (size_t)(uint32_t)a[2]);
            if (g != PC_PASS_DEFAULT) return g;
        }
        return pc_sys3(nr, a[0], a[1], a[2]);
    }

    case PC_NR_chdir: {
        pb = pc_buf_get();
        r = pc_path_resolve(PC_AT_FDCWD, (const char *)a[0], 1, pb, &kind);
        if (r == 0) r = pc_sys1(__NR_chdir, pb->b);
        pc_buf_put(pb);
        return r;
    }

    default:
        break;
    }

    /* 其余路径类调用：统一解析第一个路径参数（dirfd=a0, path=a1），再按原参数直通 */
    pb = pc_buf_get();
    long dirfd = (long)a[0];
    const char *path = (const char *)a[1];
    int follow = 1;
    switch (nr) {
    case PC_NR_faccessat:
        follow = 1; /* faccessat 只有 3 个参数，a[3] 是垃圾值，不能当 flags 用 */
        break;
    case PC_NR_faccessat2:
        follow = !((long)a[3] & AT_SYMLINK_NOFOLLOW);
        break;
    case PC_NR_unlinkat:
        follow = 0;
        break;
    case PC_NR_symlinkat:
        follow = 0;
        dirfd = (long)a[1];
        path = (const char *)a[2];
        break;
    case PC_NR_linkat:
        follow = ((long)a[4] & PC_AT_SYMLINK_FOLLOW) != 0;
        break;
    case PC_NR_renameat: case PC_NR_renameat2:
    case PC_NR_mknodat: case PC_NR_mkdirat:
        follow = 0;
        break;
    case PC_NR_utimensat: case PC_NR_fchownat:
        follow = !((long)(nr == PC_NR_utimensat ? a[3] : a[4]) & AT_SYMLINK_NOFOLLOW);
        break;
    case PC_NR_fchmodat:
        follow = !((long)a[3] & AT_SYMLINK_NOFOLLOW);
        break;
    case 6: case 7: case 8: /* l*xattr */
        follow = 0;
        break;
    case 5: case 9: case 10: case 11: /* 路径 xattr */
    case 13: case 14: case 15: case 16:
        follow = 1;
        break;
    case 12: /* fremovexattr? 不处理 */ break;
    default: break;
    }
    /* fd 类 xattr（fsetxattr=6? 见下表）直接直通 */
    if (nr == 7 || nr == 10 || nr == 13 || nr == 16) {
        pc_buf_put(pb);
        return pc_sys5(nr, a[0], a[1], a[2], a[3], a[4]);
    }
    if (nr == PC_NR_truncate || nr == PC_NR_statfs) { dirfd = PC_AT_FDCWD; path = (const char *)a[0]; follow = 1; }
    if (nr == PC_NR_inotify_add_watch) { dirfd = PC_AT_FDCWD; path = (const char *)a[1]; }
    if (nr >= 5 && nr <= 16) { dirfd = PC_AT_FDCWD; path = (const char *)a[0]; }

    int is_ovl_mut = pc_overlay_active() &&
        (nr == PC_NR_mkdirat || nr == PC_NR_mknodat || nr == PC_NR_symlinkat ||
         nr == PC_NR_unlinkat || nr == PC_NR_renameat || nr == PC_NR_renameat2);
    r = pc_path_resolve_ex(dirfd, path, follow, pb, &kind, is_ovl_mut);
    if (r) { pc_buf_put(pb); return r; }
    if (is_ovl_mut && kind == PC_PK_ROOT) {
        if (nr == PC_NR_unlinkat) {
            r = pc_overlay_unlinkat(pb->a, (long)a[2]);
            pc_buf_put(pb);
            return r;
        }
        if (nr == PC_NR_renameat || nr == PC_NR_renameat2) {
            pc_pathbuf_t *p2 = pc_buf_get();
            int k2;
            r = pc_path_resolve_ex((long)a[2], (const char *)a[3], 0, p2, &k2, 1);
            if (r == 0) {
                long rflags = (nr == PC_NR_renameat2) ? (long)a[4] : 0;
                r = pc_overlay_rename(pb->a, p2->a, rflags);
            }
            pc_buf_put(p2);
            pc_buf_put(pb);
            return r;
        }
        r = pc_overlay_prepare_create(pb->a, pb->b, PC_PATH_MAX);
        if (r) { pc_buf_put(pb); return r; }
    }

    /* 虚拟节点：rootfs 里没有实体，不能交给宿主内核 */
    if ((nr == PC_NR_faccessat || nr == PC_NR_faccessat2) &&
        (is_vdev(kind) || (kind == PC_PK_SELINUX && selinux_known(pb->a)))) {
        pc_buf_put(pb);
        return 0;
    }
    if (nr == PC_NR_statfs && kind == PC_PK_SELINUX) {
        struct statfs *sf = (struct statfs *)a[1];
        if (sf) {
            memset(sf, 0, sizeof *sf);
            sf->f_type = SELINUX_MAGIC; /* 0xf97cff8c */
            sf->f_bsize = (long)g_pc_host_page_size;
            sf->f_namelen = 255;
        }
        pc_buf_put(pb);
        return sf ? 0 : -EFAULT;
    }

    switch (nr) {
    case PC_NR_truncate:
        r = pc_sys2(nr, pb->b, a[1]);
        break;
    case PC_NR_inotify_add_watch:
        r = pc_sys3(nr, a[0], pb->b, a[2]);
        break;
    case PC_NR_mkdirat:
        r = pc_sys3(nr, PC_AT_FDCWD, pb->b, a[2]);
        break;
    case PC_NR_mknodat:
        r = pc_sys4(nr, PC_AT_FDCWD, pb->b, a[2], a[3]);
        break;
    case PC_NR_unlinkat:
        r = pc_sys3(nr, PC_AT_FDCWD, pb->b, a[2]);
        break;
    case PC_NR_symlinkat:
        /* 链接内容是 Guest 视角字符串，原样保存 */
        r = pc_sys3(nr, a[0], pb->b, a[2]);
        break;
    case PC_NR_faccessat:
        r = pc_sys4(nr, PC_AT_FDCWD, pb->b, a[2], AT_SYMLINK_NOFOLLOW);
        break;
    case PC_NR_faccessat2:
        r = pc_sys4(nr, PC_AT_FDCWD, pb->b, a[2], (a[3] & ~(uint64_t)AT_SYMLINK_NOFOLLOW) | AT_SYMLINK_NOFOLLOW);
        break;
    case PC_NR_fchmodat:
        r = pc_sys4(nr, PC_AT_FDCWD, pb->b, a[2], AT_SYMLINK_NOFOLLOW);
        break;
    case PC_NR_statfs:
        r = pc_sys2(nr, pb->b, a[1]);
        break;
    case PC_NR_utimensat:
        r = pc_sys4(nr, PC_AT_FDCWD, pb->b, a[2], AT_SYMLINK_NOFOLLOW);
        break;
    case PC_NR_fchownat:
        /* 虚拟 root 才允许改属主；宿主属主不变，仅做权限判定 */
        r = g_pc.euid == 0 ? 0 : -EPERM;
        break;
    case PC_NR_linkat: case PC_NR_renameat: case PC_NR_renameat2: {
        /* 第二个路径 */
        pc_pathbuf_t *p2 = pc_buf_get();
        int k2;
        long d2 = (long)a[2];
        const char *pa2 = (const char *)a[3];
        r = pc_path_resolve(d2, pa2, 0, p2, &k2);
        if (r == 0) {
            if (nr == PC_NR_linkat) r = pc_sys5(nr, PC_AT_FDCWD, pb->b, PC_AT_FDCWD, p2->b, 0);
            else if (nr == PC_NR_renameat) r = pc_sys4(nr, PC_AT_FDCWD, pb->b, PC_AT_FDCWD, p2->b);
            else r = pc_sys5(nr, PC_AT_FDCWD, pb->b, PC_AT_FDCWD, p2->b, a[4]);
        }
        pc_buf_put(p2);
        break;
    }
    default:
        if (nr >= 5 && nr <= 16) { /* setxattr/getxattr/listxattr/removexattr 路径类 */
            r = pc_sys5(nr, pb->b, a[1], a[2], a[3], a[4]);
            break;
        }
        r = -ENOSYS;
    }
    pc_buf_put(pb);
    return r;
}

/* ---------------- AF_UNIX 地址改写 ---------------- */
struct pc_sockaddr_un { uint16_t family; char path[108]; };

long pc_sys_socketaddr(long nr, const uint64_t a[6]) {
    const struct pc_sockaddr_un *sa = (const void *)a[1];
    size_t len = (uint32_t)a[2]; /* socklen_t 是 32 位 */
    if (!sa || len < 3 || sa->family != 1 /* AF_UNIX */ || sa->path[0] != '/')
        return pc_sys3(nr, a[0], a[1], a[2]); /* 抽象命名空间或非 UNIX：直通 */
    pc_pathbuf_t *pb = pc_buf_get();
    size_t plen = len - 2;
    if (plen > 107) plen = 107;
    memcpy(pb->d, sa->path, plen);
    pb->d[plen] = 0;
    int kind;
    long r = pc_path_resolve(PC_AT_FDCWD, pb->d, 0, pb, &kind);
    if (r == 0 && kind == PC_PK_ROOT) {
        /* 普通文件 socket 也放在 rootfs 内 */
    }
    if (r == 0) {
        struct pc_sockaddr_un nw;
        size_t hl = strlen(pb->b);
        if (hl >= sizeof nw.path) r = -ENAMETOOLONG;
        else {
            nw.family = 1;
            memcpy(nw.path, pb->b, hl + 1);
            r = pc_sys3(nr, a[0], &nw, hl + 3);
        }
    }
    pc_buf_put(pb);
    return r;
}
