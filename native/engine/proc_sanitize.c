/* PhantomCore M5-0a: /proc 虚拟挂载表、cmdline/version、uname() 净化与兜底 stat 实现 */
#include <asm/unistd.h>
#include <linux/fcntl.h>
#include <linux/utsname.h>
#include <sys/stat.h>
#include "raw.h"
#include "pc/pc_proc_sanitize.h"

/* 拦截 uname(2)：调用宿主内核后净化异常虚拟化或调试标记 */
long pc_sys_uname(void *ubuf) {
    if (!ubuf) return -EFAULT;
    long r = pc_sys1(__NR_uname, ubuf);
    if (r != 0) return r;
    struct new_utsname *u = (struct new_utsname *)ubuf;
    pc_proc_sanitize_utsname(u->sysname, u->nodename, u->release, u->version, u->machine,
                             sizeof(u->release));
    return 0;
}

/* 合成只读 /proc/mounts 与 /proc/self/mountinfo（零宿主路径） */
long pc_proc_open_mounts(int is_mountinfo, long flags) {
    char buf[2048];
    size_t len = is_mountinfo ? pc_proc_synth_mountinfo(buf, sizeof(buf))
                              : pc_proc_synth_mounts(buf, sizeof(buf));
    return pc_memfd_from(buf, len, flags);
}

/* 尝试读取宿主小文件；SELinux 拒绝时返回负错误码，交由调用方走脱敏合成兜底 */
static long read_host_opt(const char *path, char *buf, size_t cap) {
    if (cap == 0u) return -EINVAL;
    long fd = pc_sys4(__NR_openat, -100, path, O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0) return fd;
    size_t n = 0u;
    while (n + 1u < cap) {
        long r = pc_sys3(__NR_read, fd, buf + n, cap - 1u - n);
        if (r < 0) {
            pc_sys1(__NR_close, fd);
            return r;
        }
        if (r == 0) break;
        n += (size_t)r;
    }
    pc_sys1(__NR_close, fd);
    buf[n] = '\0';
    return (long)n;
}

/* 合成脱敏 /proc/cmdline（宿主 SELinux 返回 EACCES 时自动走干净默认值） */
long pc_proc_open_cmdline(long flags) {
    char in[2048];
    char out[2304];
    long n = read_host_opt("/proc/cmdline", in, sizeof(in));
    size_t len = pc_proc_sanitize_cmdline(in, (n > 0) ? (size_t)n : 0u, out, sizeof(out));
    return pc_memfd_from(out, len, flags);
}

/* 合成脱敏 /proc/version（宿主不可读时基于 uname() 净化字段生成） */
long pc_proc_open_version(long flags) {
    struct new_utsname u;
    memset(&u, 0, sizeof(u));
    (void)pc_sys1(__NR_uname, &u);
    char in[512];
    char out[512];
    long n = read_host_opt("/proc/version", in, sizeof(in));
    size_t len = pc_proc_sanitize_version(in, (n > 0) ? (size_t)n : 0u,
                                          u.release, u.version, out, sizeof(out));
    return pc_memfd_from(out, len, flags);
}

/* 全局合成 /proc 文件在宿主 stat 被拒绝时返回一致虚拟只读元数据 */
long pc_proc_synth_global_stat(const char *guest, struct stat *st) {
    if (!st) return -EFAULT;
    uint32_t maj = 0u, min = 4u;
    pc_proc_virtual_dev(guest ? guest : "/proc", &maj, &min);
    memset(st, 0, sizeof(*st));
    st->st_dev = (dev_t)pc_proc_makedev(maj, min);
    st->st_ino = 4026532000u;
    st->st_mode = S_IFREG | 0444u;
    st->st_nlink = 1u;
    st->st_uid = 0u;
    st->st_gid = 0u;
    st->st_blksize = 4096; /* PC_ALLOW: 虚拟 procfs 文件系统块大小固定值，与宿主页大小无关 */
    return 0;
}

long pc_proc_synth_global_statx(const char *guest, struct statx *sx) {
    if (!sx) return -EFAULT;
    uint32_t maj = 0u, min = 4u;
    pc_proc_virtual_dev(guest ? guest : "/proc", &maj, &min);
    memset(sx, 0, sizeof(*sx));
    sx->stx_mask = STATX_BASIC_STATS;
    sx->stx_blksize = 4096; /* PC_ALLOW: 同上 */
    sx->stx_nlink = 1u;
    sx->stx_uid = 0u;
    sx->stx_gid = 0u;
    sx->stx_mode = S_IFREG | 0444u;
    sx->stx_ino = 4026532000u;
    sx->stx_dev_major = maj;
    sx->stx_dev_minor = min;
    return 0;
}
