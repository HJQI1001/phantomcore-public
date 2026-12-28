/* PhantomCore M1: 监督进程 libphantom_init.so。
 * 用法（监督模式）：libphantom_init.so --files=<dir> --nlib=<nativeLibraryDir> [--autostart]
 * 用法（客户端模式，供 tools/ac/gsh.sh 经 run-as 调用）：
 *       libphantom_init.so --ctl-exec --files=<dir> -- <guest 命令>
 * 职责：rlimit、探针、vpid 共享表、binderd、属性区、日志接收、ctl.sock、拉起 guest_init、收割子进程。 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "boot_priv.h"
#include "pc/pc_base.h"
#include "pc/pc_ctl.h"
#include "pc/pc_gfx.h"
#include "pc_common.h"

boot_cfg_t g_boot;
pc_vpid_table_t *g_vtab;
int g_vtab_fd = -1;
int g_fb_fd = -1;
int g_binderd_pid, g_guest_pid;
int g_cloak_base;
int g_sh_in = -1, g_sh_out = -1;
char g_nonce[20];
int g_guest_ready;

int boot_ctl_client_fd(int i);
int boot_ctl_max_clients(void);
void boot_ctl_poll_pending(void);

static volatile sig_atomic_t g_usr1, g_term;

uint64_t boot_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void on_sig(int s) {
    if (s == SIGUSR1) g_usr1 = 1;
    else g_term = 1;
}

static const char *opt(const char *a, const char *k) {
    size_t n = strlen(k);
    return strncmp(a, k, n) == 0 ? a + n : 0;
}

static void mkdirs(void) {
    char p[600];
    const char *subs[] = { "run", "run/gs", "run/x", "run/tmp", "run/props", "diag", "logs", "guest" };
    for (size_t i = 0; i < sizeof subs / sizeof subs[0]; i++) {
        snprintf(p, sizeof p, "%s/%s", g_boot.files, subs[i]);
        mkdir(p, 0700);
    }
}

/* ---------------- vpid 表与帧缓冲 ---------------- */
static int create_vtab(void) {
    const char *how;
    g_vtab_fd = pc_memfd_create_fallback("pc-vpid", g_boot.run, &how);
    if (g_vtab_fd < 0) return -1;
    size_t ps = g_pc_host_page_size;
    size_t sz = (sizeof(pc_vpid_table_t) + ps - 1) & ~(ps - 1);
    if (ftruncate(g_vtab_fd, (off_t)sz) != 0) return -1;
    void *m = mmap(0, sz, PROT_READ | PROT_WRITE, MAP_SHARED, g_vtab_fd, 0);
    if (m == MAP_FAILED) return -1;
    g_vtab = m;
    pc_vpid_table_init(g_vtab);
    /* 清除 CLOEXEC，子进程继承 */
    fcntl(g_vtab_fd, F_SETFD, 0);
    return 0;
}

static int create_fb(void) {
    const char *how;
    g_fb_fd = pc_memfd_create_fallback("pc-fb", g_boot.run, &how);
    if (g_fb_fd < 0) return -1;
    uint32_t w = 720, h = 1280, stride = w * 4;
    uint32_t data_off = (uint32_t)PC_PAGE_ALIGN_UP(sizeof(pc_fb_header_t));
    uint32_t slot = (uint32_t)PC_PAGE_ALIGN_UP((size_t)stride * h);
    size_t total = data_off + (size_t)slot * PC_FB_SLOTS;
    total = PC_PAGE_ALIGN_UP(total);
    if (ftruncate(g_fb_fd, (off_t)total) != 0) return -1;
    pc_fb_header_t *hdr = mmap(0, total, PROT_READ | PROT_WRITE, MAP_SHARED, g_fb_fd, 0);
    if (hdr == MAP_FAILED) return -1;
    memset(hdr, 0, data_off);
    hdr->magic = PC_FB_MAGIC;
    hdr->version = PC_PROTO_VERSION;
    hdr->width = w;
    hdr->height = h;
    hdr->stride_bytes = stride;
    hdr->data_off = data_off;
    hdr->slot_bytes = slot;
    atomic_store(&hdr->latest, PC_FB_NONE);
    atomic_store(&hdr->reading, PC_FB_NONE);
    munmap(hdr, total);
    return 0;
}

static void gen_nonce(void) {
    unsigned char b[8] = { 0 };
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) { (void)!read(fd, b, sizeof b); close(fd); }
    for (int i = 0; i < 8; i++) snprintf(g_nonce + i * 2, 3, "%02x", b[i]);
}

static long nofile_hard(void) {
    struct rlimit rl;
    getrlimit(RLIMIT_NOFILE, &rl);
    return (long)rl.rlim_max;
}

/* ---------------- 启动 binderd 与 guest ---------------- */
static int spawn_binderd(void) {
    char exe[512], run[440], vfd[32];
    snprintf(exe, sizeof exe, "%s/libphantom_binderd.so", g_boot.nlib);
    snprintf(run, sizeof run, "--run=%s", g_boot.run);
    snprintf(vfd, sizeof vfd, "--vpid-fd=%d", g_vtab_fd);
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        char *av[5];
        int k = 0;
        av[k++] = exe;
        av[k++] = run;
        av[k++] = vfd;
        if (g_boot.debuggable) av[k++] = "--debuggable";
        av[k++] = 0;
        execv(exe, av);
        _exit(127);
    }
    g_binderd_pid = pid;
    /* 等待 socket 出现 */
    char sp[512];
    snprintf(sp, sizeof sp, "%s/" PC_POLY_SOCK_BINDERD, g_boot.run);
    for (int i = 0; i < 500; i++) {
        if (access(sp, F_OK) == 0) return 0;
        usleep(10000);
    }
    return -1;
}

int boot_start_ulx_impl(void) {
    if (g_guest_pid > 0) return 0;
    if (boot_rootfs_gate() != 0) return -1;
    gen_nonce();
    g_guest_ready = 0;
    if (g_binderd_pid <= 0 && spawn_binderd() != 0) return -1;
    boot_props_init();
    boot_fusion_sync_props();

    int in_pipe[2], out_pipe[2];
    if (pipe2(in_pipe, O_CLOEXEC) || pipe2(out_pipe, O_CLOEXEC)) return -1;

    char exe[512];
    snprintf(exe, sizeof exe, "%s/libphantom_ulx.so", g_boot.nlib);
    /* guest_init 槽位：vpid 1 */
    int slot = pc_vpid_reserve(g_vtab, 0, 0, 0, 0, 0);
    if (slot >= 0) {
        g_vtab->e[slot].vuid = 0;
        g_vtab->e[slot].vgid = 0;
    }

    long hard = nofile_hard();
    g_cloak_base = (int)(hard > PC_CLOAK_RESERVE ? hard - PC_CLOAK_RESERVE : 0);
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        dup2(in_pipe[0], 0);
        dup2(out_pipe[1], 1);
        dup2(out_pipe[1], 2);
        char root[440], run[440], ulx[540], vfd[32], cloak[40], nonce[40];
        snprintf(root, sizeof root, "--root=%s", g_boot.root);
        snprintf(run, sizeof run, "--run=%s", g_boot.run);
        snprintf(ulx, sizeof ulx, "--ulx=%s", exe);
        snprintf(vfd, sizeof vfd, "--vpid-fd=%d", g_vtab_fd);
        snprintf(cloak, sizeof cloak, "--cloak-base=%d", g_cloak_base);
        snprintf(nonce, sizeof nonce, "--nonce=%s", g_nonce);
        char *av[12];
        int k = 0;
        av[k++] = exe;
        av[k++] = root;
        av[k++] = run;
        av[k++] = ulx;
        av[k++] = vfd;
        av[k++] = cloak;
        if (g_boot.debuggable) av[k++] = "--debuggable";
        av[k++] = "/data/local/tmp/guest_init";
        av[k++] = nonce;
        av[k++] = 0;
        execv(exe, av);
        _exit(127);
    }
    close(in_pipe[0]);
    close(out_pipe[1]);
    g_sh_in = in_pipe[1];
    g_sh_out = out_pipe[0];
    fcntl(g_sh_out, F_SETFL, O_NONBLOCK);
    g_guest_pid = pid;
    if (slot >= 0) pc_vpid_publish(g_vtab, slot, g_vtab->e[slot].vpid, pid, 0);
    boot_write_pids();
    return 0;
}

void boot_stop_ulx_impl(uint32_t timeout_ms) {
    (void)timeout_ms;
    /* 停机前先全量 SIGCONT 唤醒已冻结子进程，避免停止态残留 */
    (void)boot_lifecycle_sweep_resume();
    boot_fusion_init();
    if (g_vtab) {
        int32_t self_pid = (int32_t)getpid();
        for (uint32_t i = 0; i < PC_VPID_SLOTS; i++) {
            pc_vpid_entry_t *e = &g_vtab->e[i];
            uint32_t vs = atomic_load(&e->state);
            if (vs != PC_VP_LIVE && vs != PC_VP_RESERVED) continue;
            if (e->host_pid <= 0 || e->host_pid == self_pid) continue;
            if (g_binderd_pid > 0 && e->host_pid == g_binderd_pid) continue;
            if (e->host_starttime != 0u) {
                char sp[64], sb[1024];
                snprintf(sp, sizeof sp, "/proc/%d/stat", e->host_pid);
                int sfd = open(sp, O_RDONLY | O_CLOEXEC);
                if (sfd < 0) continue;
                ssize_t sn = read(sfd, sb, sizeof sb - 1);
                close(sfd);
                if (sn <= 0) continue;
                sb[sn] = '\0';
                const char *rp = strrchr(sb, ')');
                if (!rp) continue;
                const char *p = rp + 1;
                int field = 2;
                while (*p && field < 21) {
                    while (*p == ' ') p++;
                    while (*p && *p != ' ') p++;
                    field++;
                }
                while (*p == ' ') p++;
                uint64_t rt_st = strtoull(p, NULL, 10);
                if (rt_st != e->host_starttime) continue;
            }
            (void)kill((pid_t)e->host_pid, SIGCONT);
            (void)kill((pid_t)e->host_pid, SIGKILL);
        }
    }
    if (g_guest_pid > 0) {
        (void)kill(-g_guest_pid, SIGCONT);
        (void)kill(-g_guest_pid, SIGKILL);
        (void)kill(g_guest_pid, SIGCONT);
        (void)kill(g_guest_pid, SIGKILL);
    }
    if (g_binderd_pid > 0) kill(g_binderd_pid, SIGTERM);
    g_guest_pid = 0;
    g_binderd_pid = 0;
    g_guest_ready = 0;
}

/* 读取 guest 输出：写 guest.log、转发给 ctl、检测就绪行 */
static void read_guest_output(void) {
    char buf[8192];
    static char logpath[600];
    snprintf(logpath, sizeof logpath, "%s/guest.log", g_boot.logs);
    for (;;) {
        ssize_t n = read(g_sh_out, buf, sizeof buf);
        if (n <= 0) return;
        int fd = open(logpath, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
        if (fd >= 0) { (void)!write(fd, buf, (size_t)n); close(fd); }
        boot_ctl_guest_output(buf, (size_t)n);
        if (!g_guest_ready) {
            char line[64];
            snprintf(line, sizeof line, "PC_READY nonce=%s", g_nonce);
            static char acc[16384];
            static size_t al;
            size_t c = (size_t)n < sizeof acc - al - 1 ? (size_t)n : sizeof acc - al - 1;
            memcpy(acc + al, buf, c);
            al += c;
            acc[al] = 0;
            if (strstr(acc, line)) { g_guest_ready = 1; boot_write_pids(); }
            if (al > sizeof acc / 2) al = 0;
        }
        boot_ctl_poll_pending();
    }
}

/* 收割子进程；孤儿进程（subreaper）退出时释放 vpid 表项 */
static void reap(void) {
    int st;
    pid_t p;
    while ((p = waitpid(-1, &st, WNOHANG)) > 0) {
        if (p == g_guest_pid) { g_guest_pid = 0; g_guest_ready = 0; }
        if (p == g_binderd_pid) g_binderd_pid = 0;
        if (g_vtab) {
            int s = pc_vpid_find_host(g_vtab, p);
            if (s >= 0) pc_vpid_release(g_vtab, s, g_vtab->e[s].vpid);
        }
        boot_write_pids();
    }
}

/* ---------------- 客户端模式 ---------------- */
static int ctl_exec(const char *files, const char *cmd, const char *nonce) {
    char path[512];
    snprintf(path, sizeof path, "%s/run/" PC_POLY_SOCK_CTL, files);
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path);
    if (fd < 0 || connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        printf("GSH_ERROR: cannot connect %s: %s\n", path, strerror(errno));
        return 125;
    }
    if (pc_ctl_send(fd, PC_CTL_SH_STDIN, 0, cmd, (uint32_t)strlen(cmd), 0, 0) != 0) {
        printf("GSH_ERROR: send failed\n");
        return 125;
    }
    static char buf[1 << 20];
    pc_ctl_hdr_t h;
    int n = pc_ctl_recv(fd, &h, buf, sizeof buf - 1, 0, 0);
    if (n < 0) { printf("GSH_ERROR: no response\n"); return 125; }
    (void)!write(1, buf, (size_t)n);
    if (n > 0 && buf[n - 1] != '\n') (void)!write(1, "\n", 1);
    /* 本次调用的 nonce 行：固定前缀 [gsh]，便于与 Guest 输出区分 */
    if (nonce && *nonce) printf("[gsh] nonce=%s rc=%d\n", nonce, h.status >= 0 ? h.status : 125);
    if (h.status < 0 && h.status >= -120 && h.status <= -110) return 125;
    int rc = h.status;
    if (rc < 0) rc = 125;
    return rc & 0xff;
}

/* 发送任意 ctl 命令（供 QA/ADB 经真实 ctl.sock 验证 KSU 与 Overlay 控制面） */
static int ctl_raw_cmd(const char *files, uint16_t cmd, const char *payload, uint32_t plen) {
    char path[512];
    snprintf(path, sizeof path, "%s/run/" PC_POLY_SOCK_CTL, files);
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path);
    if (fd < 0 || connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        if (fd >= 0) close(fd);
        printf("CTL_ERROR: cannot connect %s: %s\n", path, strerror(errno));
        return 125;
    }
    if (pc_ctl_send(fd, cmd, 0, payload, plen, 0, 0) != 0) {
        close(fd);
        printf("CTL_ERROR: send failed\n");
        return 125;
    }
    static char buf[65536];
    pc_ctl_hdr_t h;
    int n = pc_ctl_recv(fd, &h, buf, sizeof buf - 1, 0, 0);
    close(fd);
    if (n < 0) {
        printf("CTL_ERROR: no response\n");
        return 125;
    }
    buf[n] = '\0';
    printf("%d\n%s%s", h.status, buf, (n > 0 && buf[n - 1] != '\n') ? "\n" : "");
    return h.status == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    const char *files = 0, *nlib = 0, *cmd = 0, *cmdfile = 0, *nonce = 0, *payloadfile = 0;
    int client = 0, autostart = 1, ctl_cmd = 0;
    for (int i = 1; i < argc; i++) {
        const char *v;
        if ((v = opt(argv[i], "--files="))) files = v;
        else if ((v = opt(argv[i], "--nlib="))) nlib = v;
        else if (strcmp(argv[i], "--ctl-exec") == 0) client = 1;
        else if ((v = opt(argv[i], "--ctl-cmd="))) ctl_cmd = atoi(v);
        else if ((v = opt(argv[i], "--payload-file="))) payloadfile = v;
        else if (strcmp(argv[i], "--no-autostart") == 0) autostart = 0;
        else if (strcmp(argv[i], "--debuggable") == 0) g_boot.debuggable = 1;
        else if ((v = opt(argv[i], "--backend="))) snprintf(g_boot.backend_req, sizeof g_boot.backend_req, "%s", v);
        else if (strcmp(argv[i], "--") == 0) { if (i + 1 < argc) cmd = argv[i + 1]; break; }
        else if ((v = opt(argv[i], "--cmd-file="))) cmdfile = v;
        else if ((v = opt(argv[i], "--nonce="))) nonce = v;
    }
    if (!files) { fprintf(stderr, "usage: libphantom_init.so --files=<dir> --nlib=<dir>\n"); return 2; }
    if (ctl_cmd > 0) {
        static char pbuf[65536];
        uint32_t plen = 0;
        if (payloadfile) {
            int pfd = open(payloadfile, O_RDONLY | O_CLOEXEC);
            if (pfd < 0) { printf("CTL_ERROR: cannot read payload %s: %s\n", payloadfile, strerror(errno)); return 125; }
            while (plen < sizeof pbuf - 1) {
                ssize_t r = read(pfd, pbuf + plen, sizeof pbuf - 1 - plen);
                if (r <= 0) break;
                plen += (uint32_t)r;
            }
            close(pfd);
            pbuf[plen] = '\0';
        }
        return ctl_raw_cmd(files, (uint16_t)ctl_cmd, plen ? pbuf : 0, plen);
    }
    if (client) {
        static char fbuf[65536];
        if (cmdfile) {
            /* 从文件读取整条命令，避免经 adb shell 二次解析引号 */
            int ffd = open(cmdfile, O_RDONLY | O_CLOEXEC);
            if (ffd < 0) { printf("GSH_ERROR: cannot read cmd file %s: %s\n", cmdfile, strerror(errno)); return 125; }
            size_t got = 0;
            for (;;) {
                ssize_t r = read(ffd, fbuf + got, sizeof fbuf - 1 - got);
                if (r <= 0) break;
                got += (size_t)r;
                if (got >= sizeof fbuf - 1) break;
            }
            close(ffd);
            unlink(cmdfile);
            while (got > 0 && (fbuf[got - 1] == '\n' || fbuf[got - 1] == '\r')) got--;
            fbuf[got] = 0;
            cmd = fbuf;
        }
        if (!cmd) { printf("GSH_ERROR: missing guest command\n"); return 125; }
        return ctl_exec(files, cmd, nonce);
    }
    if (!nlib) { fprintf(stderr, "missing --nlib\n"); return 2; }

    snprintf(g_boot.files, sizeof g_boot.files, "%s", files);
    snprintf(g_boot.nlib, sizeof g_boot.nlib, "%s", nlib);
    snprintf(g_boot.root, sizeof g_boot.root, "%s/guest/rootfs", files);
    snprintf(g_boot.run, sizeof g_boot.run, "%s/run", files);
    snprintf(g_boot.diag, sizeof g_boot.diag, "%s/diag", files);
    snprintf(g_boot.logs, sizeof g_boot.logs, "%s/logs", files);
    mkdirs();
    char lp[600];
    snprintf(lp, sizeof lp, "%s/supervisor.log", g_boot.logs);
    pc_log_open_file(lp);

    pc_common_page_init();
    pc_shm_set_debuggable(g_boot.debuggable);
    boot_rlimit();
    {
        long hard = nofile_hard();
        g_cloak_base = (int)(hard > PC_CLOAK_RESERVE ? hard - PC_CLOAK_RESERVE : 0);
    }
    prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0);
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sig;
    sigaction(SIGUSR1, &sa, 0);
    sigaction(SIGTERM, &sa, 0);
    sigaction(SIGINT, &sa, 0);
    /* App(ART) 线程屏蔽了 SIGUSR1，子进程会继承屏蔽字，导致 kill -USR1 一直挂起；装好处理函数后清空 */
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, 0);

    boot_probe();
    boot_lifecycle_init();
    boot_fusion_init();
    if (g_boot.debuggable) boot_neg_app_execv();
    if (create_vtab() || create_fb()) { pc_log(6, "PC_INIT", "shared memory init failed"); return 1; }
    if (boot_logsink_init()) pc_log(5, "PC_INIT", "logsink init failed");
    if (boot_propsvc_init()) pc_log(5, "PC_INIT", "property_service init failed");
    if (boot_ctl_init()) { pc_log(6, "PC_INIT", "ctl socket init failed"); return 1; }
    boot_write_pids();
    pc_log(4, "PC_INIT", "supervisor started pid=%d page_size=%zu", getpid(), g_pc_host_page_size);

    if (boot_backend_init() != 0) pc_log(5, "PC_INIT", "backend init warning");
    if (autostart) {
        int r = boot_start_guest();
        pc_log(4, "PC_INIT", "start guest rc=%d nonce=%s", r, g_nonce);
    }

    while (!g_term) {
        if (g_usr1) { g_usr1 = 0; boot_diag_dump(); }
        struct pollfd pf[5 + 16];
        int nf = 0;
        int idx_ls = nf; pf[nf++] = (struct pollfd){ boot_logsink_fd(), POLLIN, 0 };
        int idx_ctl = nf; pf[nf++] = (struct pollfd){ boot_ctl_fd(), POLLIN, 0 };
        int idx_guest = nf; pf[nf++] = (struct pollfd){ g_sh_out, POLLIN, 0 };
        int idx_prop = nf; pf[nf++] = (struct pollfd){ boot_propsvc_fd(), POLLIN, 0 };
        int idx_cl[16];
        for (int i = 0; i < boot_ctl_max_clients(); i++) {
            idx_cl[i] = nf;
            pf[nf++] = (struct pollfd){ boot_ctl_client_fd(i), POLLIN, 0 };
        }
        int r = poll(pf, (nfds_t)nf, 200);
        if (r < 0 && errno != EINTR) break;
        if (pf[idx_ls].revents & POLLIN) boot_logsink_read();
        if (pf[idx_prop].revents & POLLIN) boot_propsvc_read();
        if (pf[idx_ctl].revents & POLLIN) boot_ctl_accept();
        if (g_sh_out >= 0 && (pf[idx_guest].revents & (POLLIN | POLLHUP))) read_guest_output();
        for (int i = 0; i < boot_ctl_max_clients(); i++)
            if (pf[idx_cl[i]].fd >= 0 && (pf[idx_cl[i]].revents & (POLLIN | POLLHUP)))
                boot_ctl_client_read(pf[idx_cl[i]].fd);
        boot_ctl_poll_pending();
        boot_lifecycle_tick();
        reap();
    }
    boot_stop_guest();
    boot_backend_destroy();
    return 0;
}
