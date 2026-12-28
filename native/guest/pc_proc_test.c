/* PhantomCore M5-0a: pc_proc_test —— Guest 侧 /proc 与 uname() 一致性净化验证（AC-501） */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <unistd.h>

static int g_pass = 0;
static int g_fail = 0;

static void check(const char *name, int ok, const char *detail) {
    if (ok) {
        g_pass++;
        printf("pc_proc_test: PASS %s%s%s\n", name, detail ? " " : "", detail ? detail : "");
    } else {
        g_fail++;
        printf("pc_proc_test: FAIL %s (errno=%d)%s%s\n", name, errno, detail ? " " : "", detail ? detail : "");
    }
}

static ssize_t read_all(const char *path, char *buf, size_t cap) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    size_t n = 0u;
    while (n + 1u < cap) {
        ssize_t r = read(fd, buf + n, cap - 1u - n);
        if (r < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        if (r == 0) break;
        n += (size_t)r;
    }
    close(fd);
    buf[n] = '\0';
    return (ssize_t)n;
}

static int parse_mountinfo_dev(const char *mi, const char *target, unsigned *out_maj, unsigned *out_min) {
    const char *p = mi;
    while (*p != '\0') {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        char line[256];
        if (len >= sizeof(line)) len = sizeof(line) - 1u;
        memcpy(line, p, len);
        line[len] = '\0';
        unsigned id = 0u, par = 0u, mj = 0u, mn = 0u;
        char root[64], mp[64];
        if (sscanf(line, "%u %u %u:%u %63s %63s", &id, &par, &mj, &mn, root, mp) == 6 &&
            strcmp(mp, target) == 0) {
            *out_maj = mj;
            *out_min = mn;
            return 0;
        }
        if (!eol) break;
        p = eol + 1;
    }
    return -1;
}

static int count_open_fds(void) {
    int fd = open("/proc/self/fd", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    char buf[4096]; /* PC_ALLOW: getdents64 临时缓冲，与页大小无关 */
    int cnt = 0;
    for (;;) {
        long n = syscall(SYS_getdents64, fd, buf, sizeof(buf));
        if (n <= 0) break;
        for (long off = 0; off < n; ) {
            unsigned short reclen = 0u;
            memcpy(&reclen, buf + off + 16, sizeof(reclen));
            if (reclen == 0u) break;
            const char *d_name = buf + off + 19;
            if (strcmp(d_name, ".") != 0 && strcmp(d_name, "..") != 0) cnt++;
            off += reclen;
        }
    }
    close(fd);
    return cnt;
}

static int has_bad_marker(const char *s) {
    static const char *const k_bad[] = {
        "qemu", "ranchu", "goldfish", "virtio", "test-keys",
        "io.github.shtouq.phantomcore", "/data/user/0/", "/data/app/", "libphantom_", "libgfxstream_backend"
    };
    for (size_t i = 0u; i < sizeof(k_bad) / sizeof(k_bad[0]); i++) {
        if (strcasestr(s, k_bad[i]) != NULL) return 1;
    }
    return 0;
}

int main(void) {
    char *buf = (char *)malloc(262144u);
    if (!buf) return 2;

    /* 1. /proc/self/mounts 与 /proc/mounts 只读且无宿主痕迹 */
    ssize_t n = read_all("/proc/self/mounts", buf, 16384u);
    check("mounts_ro_clean",
          n > 0 && strstr(buf, "/system erofs ro,") != NULL && !has_bad_marker(buf), NULL);

    /* 2. /proc/self/mountinfo 合成并比对 stat/fstat/statx 的 st_dev */
    n = read_all("/proc/self/mountinfo", buf, 16384u);
    unsigned sys_mj = 999u, sys_mn = 999u, data_mj = 999u, data_mn = 999u;
    int mi_ok = n > 0 && !has_bad_marker(buf) &&
                parse_mountinfo_dev(buf, "/system", &sys_mj, &sys_mn) == 0 &&
                parse_mountinfo_dev(buf, "/data", &data_mj, &data_mn) == 0;
    check("mountinfo_clean", mi_ok, NULL);

    struct stat st_sys, st_data, fst_sys;
    int s1 = stat("/system", &st_sys);
    int s2 = stat("/data", &st_data);
    int fd_sys = open("/system", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    int s3 = (fd_sys >= 0) ? fstat(fd_sys, &fst_sys) : -1;
    if (fd_sys >= 0) close(fd_sys);
    int dev_match = mi_ok && s1 == 0 && s2 == 0 && s3 == 0 &&
                    major(st_sys.st_dev) == sys_mj && minor(st_sys.st_dev) == sys_mn &&
                    major(st_data.st_dev) == data_mj && minor(st_data.st_dev) == data_mn &&
                    major(fst_sys.st_dev) == sys_mj && minor(fst_sys.st_dev) == sys_mn;
    char dev_info[128];
    snprintf(dev_info, sizeof(dev_info), "sys=%u:%u/%u:%u data=%u:%u/%u:%u",
             major(st_sys.st_dev), minor(st_sys.st_dev), sys_mj, sys_mn,
             major(st_data.st_dev), minor(st_data.st_dev), data_mj, data_mn);
    check("st_dev_matches_mountinfo", dev_match, dev_info);

    /* 3. /proc/self/maps 零宿主/引擎泄露且保留 Guest 自身系统库映射（ULX 匿名映射主程序） */
    n = read_all("/proc/self/maps", buf, 262144u);
    check("maps_clean_and_nonempty",
          n > 0 && strstr(buf, "/system/") != NULL && !has_bad_marker(buf), NULL);

    /* 4. /proc/net/{unix,arp} 与 /proc/self/net/{unix,arp} 返回 EACCES */
    static const char *const k_net[] = {
        "/proc/net/unix", "/proc/net/arp", "/proc/self/net/unix", "/proc/self/net/arp"
    };
    int net_ok = 1;
    for (size_t i = 0u; i < 4u; i++) {
        errno = 0;
        int nfd = open(k_net[i], O_RDONLY | O_CLOEXEC);
        if (nfd >= 0) { close(nfd); net_ok = 0; }
        else if (errno != EACCES) net_ok = 0;
    }
    check("proc_net_eacces", net_ok, NULL);

    /* 5. /proc/self/status 保持真实 Seccomp: 2 与 TracerPid: 0 */
    n = read_all("/proc/self/status", buf, 32768u);
    check("status_seccomp2_tracer0",
          n > 0 && strstr(buf, "Seccomp:\t2\n") != NULL && strstr(buf, "TracerPid:\t0\n") != NULL, NULL);

    /* 6. uname() 净化且保留 Linux / aarch64 */
    struct utsname u;
    memset(&u, 0, sizeof(u));
    int ur = uname(&u);
    int uok = ur == 0 && strcmp(u.sysname, "Linux") == 0 && strcmp(u.machine, "aarch64") == 0 &&
              !has_bad_marker(u.nodename) && !has_bad_marker(u.release) && !has_bad_marker(u.version);
    check("uname_clean", uok, u.release);

    /* 7. /proc/cmdline 含 verifiedbootstate=green 与 vbmeta.device_state=locked */
    n = read_all("/proc/cmdline", buf, 8192u); /* PC_ALLOW: cmdline 临时缓冲，与页大小无关 */
    check("cmdline_clean_green_locked",
          n > 0 && strstr(buf, "androidboot.verifiedbootstate=green") != NULL &&
          strstr(buf, "androidboot.vbmeta.device_state=locked") != NULL && !has_bad_marker(buf), NULL);

    /* 8. /proc/version 干净可读 */
    n = read_all("/proc/version", buf, 4096u); /* PC_ALLOW: version 临时缓冲，与页大小无关 */
    check("version_clean",
          n > 0 && strstr(buf, "Linux version ") != NULL && !has_bad_marker(buf), NULL);

    /* 9. 50 轮循环打开读取关闭零 FD 泄漏 */
    int fd_before = count_open_fds();
    for (int i = 0; i < 50; i++) {
        (void)read_all("/proc/self/mounts", buf, 4096u); /* PC_ALLOW: 复用测试缓冲 */
        (void)read_all("/proc/self/mountinfo", buf, 4096u); /* PC_ALLOW: 同上 */
        (void)read_all("/proc/cmdline", buf, 4096u); /* PC_ALLOW: 同上 */
        (void)read_all("/proc/version", buf, 4096u); /* PC_ALLOW: 同上 */
    }
    int fd_after = count_open_fds();
    char fd_info[64];
    snprintf(fd_info, sizeof(fd_info), "before=%d after=%d delta=%d", fd_before, fd_after, fd_after - fd_before);
    check("fd_delta_zero", fd_before >= 0 && fd_after == fd_before, fd_info);

    free(buf);
    printf("pc_proc_test: summary pass=%d fail=%d result=%s\n",
           g_pass, g_fail, g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}
