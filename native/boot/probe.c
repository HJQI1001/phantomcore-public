/* PhantomCore M1: 环境探针 -> files/diag/probe.json
 * 字段：page_size, kernel, android_release, sdk, soc_model, memfd, seccomp, tracer_pid,
 *       nofile_soft, nofile_hard, self_exe, ppk_state, ppk_source, ts */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/system_properties.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include "boot_priv.h"
#include "pc/pc_base.h"
#include "pc_common.h"

/* 读取小文件 */
static int read_file(const char *path, char *buf, size_t cap) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n < 0) return -1;
    buf[n] = 0;
    return (int)n;
}

static void status_field(const char *st, const char *key, char *out, size_t cap) {
    const char *p = strstr(st, key);
    out[0] = 0;
    if (!p) return;
    p += strlen(key);
    while (*p == '\t' || *p == ' ') p++;
    size_t i = 0;
    while (*p && *p != '\n' && i + 1 < cap) out[i++] = *p++;
    out[i] = 0;
}

static void json_escape(const char *in, char *out, size_t cap) {
    size_t o = 0;
    for (; *in && o + 2 < cap; in++) {
        if (*in == '"' || *in == '\\') out[o++] = '\\';
        if ((unsigned char)*in < 0x20) continue;
        out[o++] = *in;
    }
    out[o] = 0;
}

void boot_probe(void) {
    pc_common_page_init();
    struct utsname un;
    memset(&un, 0, sizeof un);
    uname(&un);
    char rel[PROP_VALUE_MAX] = "", sdk[PROP_VALUE_MAX] = "", soc[PROP_VALUE_MAX] = "";
    __system_property_get("ro.build.version.release", rel);
    __system_property_get("ro.build.version.sdk", sdk);
    __system_property_get("ro.soc.model", soc);

    const char *how = "ok";
    int mf = pc_memfd_create_fallback("pc-probe", g_boot.run, &how);
    if (mf >= 0) close(mf);

    char st[4096] = ""; /* PC_ALLOW:状态文本缓冲区大小，与页大小无关 */
    read_file("/proc/self/status", st, sizeof st);
    char seccomp[32], tracer[32];
    status_field(st, "Seccomp:", seccomp, sizeof seccomp);
    status_field(st, "TracerPid:", tracer, sizeof tracer);

    struct rlimit rl = { 0, 0 };
    getrlimit(RLIMIT_NOFILE, &rl);

    char exe[512] = "", ex[1024];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n > 0) exe[n] = 0;
    json_escape(exe, ex, sizeof ex);

    /* PPK 状态由 App 回写 files/diag/ppk.json；证明不了就是 NOT_LIFTED */
    char ppk[1024] = "", state[32] = "NOT_LIFTED", source[64] = "default";
    char pp[512];
    snprintf(pp, sizeof pp, "%s/ppk.json", g_boot.diag);
    if (read_file(pp, ppk, sizeof ppk) > 0) {
        if (strstr(ppk, "\"LIFTED\"") && !strstr(ppk, "NOT_LIFTED")) snprintf(state, sizeof state, "LIFTED");
        const char *s = strstr(ppk, "\"source\"");
        if (s) {
            s = strchr(s + 8, '"');
            if (s) {
                s++;
                size_t i = 0;
                while (*s && *s != '"' && i + 1 < sizeof source) source[i++] = *s++;
                source[i] = 0;
            }
        }
    }

    char ts[64];
    time_t now = time(0);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(ts, sizeof ts, "%Y-%m-%dT%H:%M:%S%z", &tm);

    char ku[512], eu[1600];
    json_escape(un.release, ku, sizeof ku);
    snprintf(eu, sizeof eu, "%s", ex);
    char js[4096]; /* PC_ALLOW:JSON 缓冲区大小，与页大小无关 */
    int len = snprintf(js, sizeof js,
        "{\n  \"page_size\": %zu,\n  \"kernel\": \"%s\",\n  \"android_release\": \"%s\",\n"
        "  \"sdk\": \"%s\",\n  \"soc_model\": \"%s\",\n  \"memfd\": \"%s\",\n"
        "  \"seccomp\": %s,\n  \"tracer_pid\": %s,\n  \"nofile_soft\": %llu,\n  \"nofile_hard\": %llu,\n"
        "  \"self_exe\": \"%s\",\n  \"ppk_state\": \"%s\",\n  \"ppk_source\": \"%s\",\n  \"ts\": \"%s\"\n}\n",
        g_pc_host_page_size, ku, rel, sdk, soc, how,
        seccomp[0] ? seccomp : "0", tracer[0] ? tracer : "0",
        (unsigned long long)rl.rlim_cur, (unsigned long long)rl.rlim_max,
        eu, state, source, ts);
    char path[512], tmp[520];
    snprintf(path, sizeof path, "%s/probe.json", g_boot.diag);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) {
        (void)!write(fd, js, (size_t)len);
        close(fd);
        rename(tmp, path);
    }
    pc_log(4, "PC_PPK", "state=%s source=%s", state, source);
}

/* P1a 真实负对照（§7 / §10 q4）：仅 debuggable 包执行。
 * 监督进程（App 域）先 fork 子进程，再对可写目录内的 Guest 二进制调用 execv，
 * 通过管道把真实 errno 回传父进程并原子写入只读 files/diag/neg_app_execv.txt。 */
void boot_neg_app_execv(void) {
    if (!g_boot.debuggable) return;
    char target[512];
    snprintf(target, sizeof target, "%s/data/local/tmp/t_exec", g_boot.root);
    int pfd[2] = { -1, -1 };
    int exec_returned = 0;
    int child_err = 0;
    int child_exit = -1;
    if (pipe2(pfd, O_CLOEXEC) == 0) {
        pid_t pid = fork();
        if (pid == 0) {
            close(pfd[0]);
            char *av[] = { target, "--help", 0 };
            execv(target, av);
            int e = errno;
            (void)!write(pfd[1], &e, sizeof e);
            close(pfd[1]);
            _exit(126);
        } else if (pid > 0) {
            close(pfd[1]);
            ssize_t nr = read(pfd[0], &child_err, sizeof child_err);
            close(pfd[0]);
            if (nr == (ssize_t)sizeof child_err) exec_returned = 1;
            int st = 0;
            if (waitpid(pid, &st, 0) > 0) {
                child_exit = WIFEXITED(st) ? WEXITSTATUS(st) : -(WTERMSIG(st));
            }
        } else {
            child_err = errno;
            close(pfd[0]);
            close(pfd[1]);
        }
    } else {
        child_err = errno;
    }
    char out[1024];
    int len = snprintf(out, sizeof out,
        "target=%s\nexecv_returned=%d\nerrno=%d\nstrerror=%s\nchild_exit=%d\n",
        target, exec_returned, child_err, child_err ? strerror(child_err) : "none", child_exit);
    if (len < 0) return;
    if (len >= (int)sizeof out) len = (int)sizeof out - 1;
    char path[512], tmp[520];
    snprintf(path, sizeof path, "%s/neg_app_execv.txt", g_boot.diag);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    unlink(path); /* 覆盖上一轮只读诊断文件前先解除旧路径 */
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) {
        (void)!write(fd, out, (size_t)len);
        close(fd);
        (void)chmod(tmp, 0444);
        rename(tmp, path);
    }
    pc_log(4, "PC_INIT", "neg_app_execv returned=%d errno=%d child_exit=%d",
           exec_returned, child_err, child_exit);
}
