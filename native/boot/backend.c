/* PhantomCore M3-0b: 监督进程多后端虚表实现（ULX_C17 默认主线 + 可选 GVISOR_SYSTRAP） */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "boot_priv.h"
#include "pc/pc_base.h"
#include "pc/pc_backend.h"
#include "pc/pc_poly.h"
#include "pc_common.h"

/* 后端运行上下文：ULX 与 gVisor 共用结构体以简化内存管理 */
struct pc_backend_ctx {
    pc_backend_kind_e kind;
    char gvisor_path[512];
    char sock_path[512];
    char log_path[512];
    pid_t child_pid;
    int last_exit_code;
    uint64_t last_elapsed_ms;
    int selftest_pass;
};

static const pc_backend_ops_t *g_active_ops = NULL;
static pc_backend_ctx_t *g_active_ctx = NULL;
static pc_backend_decision_t g_decision;
static pc_host_caps_t g_caps;
static int g_gvisor_present = 0;

/* 从 :gpu_probe 产出的 host_caps.json 解析 quirk_blocked_aggressive 标志 */
static uint32_t read_quirk_blocked_from_host_caps(const char *diag_dir) {
    char path[512];
    snprintf(path, sizeof path, "%s/host_caps.json", diag_dir);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0u;
    char buf[4096]; /* PC_ALLOW: host_caps.json 读取缓冲区字节数 */
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return 0u;
    buf[n] = '\0';
    const char *k = strstr(buf, "\"quirk_blocked_aggressive\"");
    if (!k) return 0u;
    const char *colon = strchr(k, ':');
    if (!colon) return 0u;
    colon++;
    while (*colon == ' ' || *colon == '\t') colon++;
    if (strncmp(colon, "true", 4) == 0 || *colon == '1') return 1u;
    return 0u;
}

/* 原子写入 files/diag/backend.json，供验收与 UI 查询真实后端与回落原因 */
static void write_backend_diag_json(int exit_code, uint64_t elapsed_ms, int selftest_pass) {
    char tmp[544], dst[512], body[1024];
    snprintf(dst, sizeof dst, "%s/backend.json", g_boot.diag);
    snprintf(tmp, sizeof tmp, "%s/backend.json.tmp", g_boot.diag);
    int len = snprintf(body, sizeof body,
        "{\n"
        "  \"requested\": \"%s\",\n"
        "  \"selected\": \"%s\",\n"
        "  \"reason\": \"%s\",\n"
        "  \"host_page_size\": %u,\n"
        "  \"gvisor_bin_present\": %s,\n"
        "  \"quirk_blocked_aggressive\": %s,\n"
        "  \"debuggable\": %s,\n"
        "  \"gvisor_exit_code\": %d,\n"
        "  \"gvisor_elapsed_ms\": %llu,\n"
        "  \"gvisor_selftest_pass\": %s\n"
        "}\n",
        pc_backend_kind_name(g_decision.requested),
        pc_backend_kind_name(g_decision.selected),
        pc_backend_reason_name(g_decision.reason),
        g_caps.host_page_size,
        g_gvisor_present ? "true" : "false",
        g_caps.quirk_blocked_aggressive ? "true" : "false",
        g_boot.debuggable ? "true" : "false",
        exit_code,
        (unsigned long long)elapsed_ms,
        selftest_pass ? "true" : "false");
    if (len <= 0 || (size_t)len >= sizeof body) return;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return;
    (void)!write(fd, body, (size_t)len);
    fsync(fd);
    close(fd);
    if (rename(tmp, dst) != 0) unlink(tmp);
}

/* ---------------- ULX_C17 后端虚表 ---------------- */

static int ulx_init(pc_backend_ctx_t **out, const char *instance_dir, const pc_host_caps_t *caps) {
    (void)instance_dir;
    (void)caps;
    pc_backend_ctx_t *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) return -ENOMEM;
    ctx->kind = PC_BACKEND_ULX_C17;
    ctx->last_exit_code = -1;
    *out = ctx;
    return 0;
}

static int ulx_start_guest(pc_backend_ctx_t *ctx, int boot_mode) {
    (void)ctx;
    (void)boot_mode;
    return boot_start_ulx_impl();
}

static int ulx_pause_guest(pc_backend_ctx_t *ctx) {
    (void)ctx;
    if (g_guest_pid <= 0) return -ESRCH;
    if (kill(-g_guest_pid, SIGSTOP) != 0) return kill(g_guest_pid, SIGSTOP) == 0 ? 0 : -errno;
    return 0;
}

static int ulx_resume_guest(pc_backend_ctx_t *ctx) {
    (void)ctx;
    if (g_guest_pid <= 0) return -ESRCH;
    if (kill(-g_guest_pid, SIGCONT) != 0) return kill(g_guest_pid, SIGCONT) == 0 ? 0 : -errno;
    return 0;
}

static int ulx_stop_guest(pc_backend_ctx_t *ctx, uint32_t timeout_ms) {
    (void)ctx;
    boot_stop_ulx_impl(timeout_ms);
    return 0;
}

static void ulx_destroy(pc_backend_ctx_t *ctx) {
    free(ctx);
}

static const pc_backend_ops_t g_pc_backend_ulx_ops = {
    .kind = PC_BACKEND_ULX_C17,
    .init = ulx_init,
    .start_guest = ulx_start_guest,
    .pause_guest = ulx_pause_guest,
    .resume_guest = ulx_resume_guest,
    .stop_guest = ulx_stop_guest,
    .destroy = ulx_destroy,
};

/* ---------------- GVISOR_SYSTRAP 后端虚表 ---------------- */

/* 检查 gVisor 自检输出文件是否包含 PASS 标记 */
static int check_gvisor_log_pass(const char *path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    char buf[8192];
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return 0;
    for (ssize_t i = 0; i < n; i++) {
        if (buf[i] == '\0') buf[i] = ' ';
    }
    buf[n] = '\0';
    return strstr(buf, "PC_GVISOR: result=PASS") != NULL ? 1 : 0;
}

static int gv_init(pc_backend_ctx_t **out, const char *instance_dir, const pc_host_caps_t *caps) {
    (void)instance_dir;
    (void)caps;
    char gpath[512];
    snprintf(gpath, sizeof gpath, "%s/libphantom_gvisor.so", g_boot.nlib);
    if (access(gpath, X_OK) != 0) return -ENOENT;
    pc_backend_ctx_t *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) return -ENOMEM;
    ctx->kind = PC_BACKEND_GVISOR_SYSTRAP;
    snprintf(ctx->gvisor_path, sizeof ctx->gvisor_path, "%s", gpath);
    snprintf(ctx->sock_path, sizeof ctx->sock_path, "%s/gs/" PC_POLY_SOCK_GPU, g_boot.run);
    snprintf(ctx->log_path, sizeof ctx->log_path, "%s/gvisor_selftest.txt", g_boot.diag);
    ctx->last_exit_code = -1;
    *out = ctx;
    return 0;
}

static int gv_start_guest(pc_backend_ctx_t *ctx, int boot_mode) {
    (void)boot_mode;
    if (!ctx) return -EINVAL;
    int lfd = open(ctx->log_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (lfd < 0) return -errno;

    int has_sock = (access(ctx->sock_path, F_OK) == 0);
    char sock_arg[544];
    snprintf(sock_arg, sizeof sock_arg, "--sock=%s", ctx->sock_path);

    uint64_t t0 = boot_now_ms();
    pid_t pid = fork();
    if (pid < 0) {
        int e = errno;
        close(lfd);
        return -e;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (devnull >= 0) { dup2(devnull, 0); close(devnull); }
        dup2(lfd, 1);
        dup2(lfd, 2);
        close(lfd);
        char *av[5];
        int k = 0;
        av[k++] = ctx->gvisor_path;
        av[k++] = "--mode=selftest";
        if (has_sock) av[k++] = sock_arg;
        av[k++] = NULL;
        execv(ctx->gvisor_path, av);
        _exit(127);
    }
    close(lfd);
    ctx->child_pid = pid;

    /* 有界 15 秒等待自检退出，避免异常时卡死监督进程 */
    int st = 0;
    int reaped = 0;
    uint64_t deadline = t0 + 15000ULL;
    while (boot_now_ms() < deadline) {
        pid_t w = waitpid(pid, &st, WNOHANG);
        if (w == pid) { reaped = 1; break; }
        if (w < 0 && errno != EINTR) break;
        usleep(20000);
    }
    if (!reaped) {
        kill(pid, SIGKILL);
        waitpid(pid, &st, 0);
    }
    ctx->child_pid = 0;
    ctx->last_elapsed_ms = boot_now_ms() - t0;
    if (reaped && WIFEXITED(st)) ctx->last_exit_code = WEXITSTATUS(st);
    else if (WIFSIGNALED(st)) ctx->last_exit_code = 128 + WTERMSIG(st);
    else ctx->last_exit_code = -1;
    ctx->selftest_pass = (ctx->last_exit_code == 0 && check_gvisor_log_pass(ctx->log_path)) ? 1 : 0;
    write_backend_diag_json(ctx->last_exit_code, ctx->last_elapsed_ms, ctx->selftest_pass);
    pc_log(4, "PC_BACKEND", "gvisor selftest exit=%d elapsed_ms=%llu pass=%d has_sock=%d",
           ctx->last_exit_code, (unsigned long long)ctx->last_elapsed_ms, ctx->selftest_pass, has_sock);
    return ctx->selftest_pass ? 0 : -1;
}

static int gv_pause_guest(pc_backend_ctx_t *ctx) {
    if (!ctx || ctx->child_pid <= 0) return 0;
    return kill(ctx->child_pid, SIGSTOP) == 0 ? 0 : -errno;
}

static int gv_resume_guest(pc_backend_ctx_t *ctx) {
    if (!ctx || ctx->child_pid <= 0) return 0;
    return kill(ctx->child_pid, SIGCONT) == 0 ? 0 : -errno;
}

static int gv_stop_guest(pc_backend_ctx_t *ctx, uint32_t timeout_ms) {
    if (!ctx || ctx->child_pid <= 0) return 0;
    pid_t pid = ctx->child_pid;
    kill(pid, SIGTERM);
    uint64_t deadline = boot_now_ms() + (timeout_ms ? timeout_ms : 500u);
    int st = 0;
    while (boot_now_ms() < deadline) {
        pid_t w = waitpid(pid, &st, WNOHANG);
        if (w == pid) { ctx->child_pid = 0; return 0; }
        usleep(10000);
    }
    kill(pid, SIGKILL);
    waitpid(pid, &st, 0);
    ctx->child_pid = 0;
    return 0;
}

static void gv_destroy(pc_backend_ctx_t *ctx) {
    if (!ctx) return;
    gv_stop_guest(ctx, 500u);
    free(ctx);
}

static const pc_backend_ops_t g_pc_backend_gvisor_ops = {
    .kind = PC_BACKEND_GVISOR_SYSTRAP,
    .init = gv_init,
    .start_guest = gv_start_guest,
    .pause_guest = gv_pause_guest,
    .resume_guest = gv_resume_guest,
    .stop_guest = gv_stop_guest,
    .destroy = gv_destroy,
};

/* ---------------- 监督进程分派入口 ---------------- */

int boot_backend_init(void) {
    memset(&g_caps, 0, sizeof g_caps);
    g_caps.host_page_size = (uint32_t)g_pc_host_page_size;
    g_caps.quirk_blocked_aggressive = read_quirk_blocked_from_host_caps(g_boot.diag);

    char gpath[512];
    snprintf(gpath, sizeof gpath, "%s/libphantom_gvisor.so", g_boot.nlib);
    g_gvisor_present = (access(gpath, X_OK) == 0) ? 1 : 0;

    pc_backend_kind_e req = pc_backend_parse_name(g_boot.backend_req);
    g_decision = pc_backend_select(req, &g_caps, g_gvisor_present, g_boot.debuggable);

    g_active_ops = (g_decision.selected == PC_BACKEND_GVISOR_SYSTRAP)
        ? &g_pc_backend_gvisor_ops : &g_pc_backend_ulx_ops;

    int rc = g_active_ops->init(&g_active_ctx, g_boot.files, &g_caps);
    if (rc != 0 && g_active_ops != &g_pc_backend_ulx_ops) {
        pc_log(5, "PC_BACKEND", "gvisor init rc=%d, falling back to ulx", rc);
        g_decision.selected = PC_BACKEND_ULX_C17;
        g_decision.reason = PC_BACKEND_REASON_FALLBACK_MISSING;
        g_active_ops = &g_pc_backend_ulx_ops;
        rc = g_active_ops->init(&g_active_ctx, g_boot.files, &g_caps);
    }
    write_backend_diag_json(-1, 0, 0);
    pc_log(4, "PC_BACKEND", "requested=%s selected=%s reason=%s page_size=%u gvisor_present=%d quirk_blocked=%u",
           pc_backend_kind_name(g_decision.requested),
           pc_backend_kind_name(g_decision.selected),
           pc_backend_reason_name(g_decision.reason),
           g_caps.host_page_size, g_gvisor_present, g_caps.quirk_blocked_aggressive);
    return rc;
}

void boot_backend_destroy(void) {
    if (g_active_ops && g_active_ctx) {
        g_active_ops->destroy(g_active_ctx);
        g_active_ctx = NULL;
    }
    g_active_ops = NULL;
}

int boot_start_guest(void) {
    if (!g_active_ops || !g_active_ctx) return boot_start_ulx_impl();
    int mode = (g_active_ops->kind == PC_BACKEND_GVISOR_SYSTRAP)
        ? PC_BACKEND_BOOT_SELFTEST : PC_BACKEND_BOOT_NORMAL;
    return g_active_ops->start_guest(g_active_ctx, mode);
}

void boot_stop_guest(void) {
    if (g_active_ops && g_active_ctx) {
        (void)g_active_ops->stop_guest(g_active_ctx, 500u);
        return;
    }
    boot_stop_ulx_impl(500u);
}
