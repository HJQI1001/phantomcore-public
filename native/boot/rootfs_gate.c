/* PhantomCore M2-1 P1b: 设备侧 rootfs 16KB 对齐与页大小无关门禁（§4.4） */
#define _GNU_SOURCE
#include <dirent.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "boot_priv.h"
#include "pc/pc_base.h"
#include "pc/pc_elf_check.h"
#include "pc_common.h"

char g_gate_error[256];

#define MAX_REQ 1024
static char *g_req[MAX_REQ];
static int g_req_n;
static int g_has_req_file;

static int g_elf64, g_elf32, g_ok, g_warn, g_req_fail;
static char g_first_fail[192];

static void free_req(void) {
    for (int i = 0; i < g_req_n; i++) free(g_req[i]);
    g_req_n = 0;
    g_has_req_file = 0;
}

static void load_req_file(void) {
    free_req();
    char p[512];
    snprintf(p, sizeof p, "%s/guest/rootfs.required", g_boot.files);
    FILE *f = fopen(p, "r");
    if (!f) return;
    g_has_req_file = 1;
    char line[512];
    while (fgets(line, sizeof line, f) && g_req_n < MAX_REQ) {
        size_t l = strlen(line);
        while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r' || line[l - 1] == ' ')) line[--l] = 0;
        const char *s = line;
        if (s[0] == '.' && s[1] == '/') s += 2;
        if (!s[0] || s[0] == '#') continue;
        g_req[g_req_n] = strdup(s);
        if (g_req[g_req_n]) g_req_n++;
    }
    fclose(f);
}

static int is_required_path(const char *rel) {
    if (g_has_req_file) {
        for (int i = 0; i < g_req_n; i++) {
            if (strcmp(g_req[i], rel) == 0) return 1;
        }
        return 0;
    }
    const char *bn = strrchr(rel, '/');
    bn = bn ? bn + 1 : rel;
    if (strstr(bn, "asan") || strstr(bn, "hwasan")) return 0;
    static const char *const k_bins[] = {
        "system/bin/sh", "system/bin/toybox", "system/bin/toolbox",
        "system/bin/servicemanager", "system/bin/service", "system/bin/dumpsys",
        "system/bin/cmd", "system/bin/linker64", "apex/com.android.runtime/bin/linker64"
    };
    for (size_t i = 0; i < sizeof k_bins / sizeof k_bins[0]; i++) {
        if (strcmp(rel, k_bins[i]) == 0) return 1;
    }
    size_t l = strlen(rel);
    if (strncmp(rel, "system/lib64/", 13) == 0 && l > 3 && strcmp(rel + l - 3, ".so") == 0) return 1;
    if (strncmp(rel, "apex/com.android.runtime/lib64/bionic/", 38) == 0 &&
        l > 3 && strcmp(rel + l - 3, ".so") == 0) return 1;
    if (strncmp(rel, "data/local/tmp/", 15) == 0) return 1;
    return 0;
}

static size_t effective_page_size(void) {
    size_t ps = g_pc_host_page_size;
    if (g_boot.debuggable) {
        char p[512];
        snprintf(p, sizeof p, "%s/test.gate_pagesize", g_boot.run);
        int fd = open(p, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            char buf[32];
            ssize_t n = read(fd, buf, sizeof buf - 1);
            close(fd);
            if (n > 0) {
                buf[n] = 0;
                unsigned long v = strtoul(buf, 0, 10);
                if (v >= 4096ul && (v & (v - 1ul)) == 0) ps = (size_t)v; /* PC_ALLOW: 调试开关允许注入页大小测试门禁 */
            }
        }
    }
    return ps;
}

static int read_pagesize_agnostic(void) {
    char p[512];
    snprintf(p, sizeof p, "%s/guest/rootfs.profile", g_boot.files);
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    char line[256];
    int ag = 0;
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "pagesize_agnostic=1", 19) == 0) ag = 1;
    }
    fclose(f);
    return ag;
}

static void check_one_file(const char *full, const char *rel, size_t ps, FILE *tsv) {
    int fd = open(full, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    unsigned char hdr[64];
    ssize_t n = read(fd, hdr, sizeof hdr);
    if (n < 52 || memcmp(hdr, "\177ELF", 4) != 0) { close(fd); return; }
    if (hdr[EI_CLASS] == ELFCLASS32) {
        close(fd);
        g_elf32++;
        fprintf(tsv, "%s\telf32\t0x0\tskip32\n", rel);
        return;
    }
    if (hdr[EI_CLASS] != ELFCLASS64 || hdr[EI_DATA] != ELFDATA2LSB || n < (ssize_t)sizeof(Elf64_Ehdr)) {
        close(fd);
        g_elf64++;
        if (is_required_path(rel)) {
            g_req_fail++;
            if (!g_first_fail[0]) snprintf(g_first_fail, sizeof g_first_fail, "%s", rel);
            fprintf(tsv, "%s\telf64\t0x0\tFAIL:ehdr\n", rel);
        } else {
            g_warn++;
            fprintf(tsv, "%s\telf64\t0x0\tWARN:ehdr\n", rel);
        }
        return;
    }
    Elf64_Ehdr eh;
    memcpy(&eh, hdr, sizeof eh);
    if (eh.e_phentsize != sizeof(Elf64_Phdr) || eh.e_phnum == 0 || eh.e_phnum > 64) {
        close(fd);
        g_elf64++;
        if (is_required_path(rel)) {
            g_req_fail++;
            if (!g_first_fail[0]) snprintf(g_first_fail, sizeof g_first_fail, "%s", rel);
            fprintf(tsv, "%s\telf64\t0x0\tFAIL:phdr\n", rel);
        } else {
            g_warn++;
            fprintf(tsv, "%s\telf64\t0x0\tWARN:phdr\n", rel);
        }
        return;
    }
    Elf64_Phdr ph[64];
    size_t need = (size_t)eh.e_phnum * sizeof(Elf64_Phdr);
    ssize_t got = pread(fd, ph, need, (off_t)eh.e_phoff);
    close(fd);
    g_elf64++;
    if (got != (ssize_t)need) {
        if (is_required_path(rel)) {
            g_req_fail++;
            if (!g_first_fail[0]) snprintf(g_first_fail, sizeof g_first_fail, "%s", rel);
            fprintf(tsv, "%s\telf64\t0x0\tFAIL:phdr_read\n", rel);
        } else {
            g_warn++;
            fprintf(tsv, "%s\telf64\t0x0\tWARN:phdr_read\n", rel);
        }
        return;
    }
    uint64_t min_al = 0;
    pc_err_t rc = pc_elf_check_phdrs(ph, eh.e_phnum, ps, 1, 0, &min_al);
    if (rc == PC_OK) {
        g_ok++;
        fprintf(tsv, "%s\telf64\t0x%llx\tOK\n", rel, (unsigned long long)min_al);
    } else if (is_required_path(rel)) {
        g_req_fail++;
        if (!g_first_fail[0]) snprintf(g_first_fail, sizeof g_first_fail, "%s", rel);
        fprintf(tsv, "%s\telf64\t0x%llx\tFAIL:align\n", rel, (unsigned long long)min_al);
    } else {
        g_warn++;
        fprintf(tsv, "%s\telf64\t0x%llx\tWARN:align\n", rel, (unsigned long long)min_al);
    }
}

static void walk_dir(const char *dir, const char *rel_base, size_t ps, FILE *tsv) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != 0) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char full[1024], rel[640];
        if (snprintf(full, sizeof full, "%s/%s", dir, de->d_name) >= (int)sizeof full) continue;
        if (rel_base[0]) {
            if (snprintf(rel, sizeof rel, "%s/%s", rel_base, de->d_name) >= (int)sizeof rel) continue;
        } else {
            if (snprintf(rel, sizeof rel, "%s", de->d_name) >= (int)sizeof rel) continue;
        }
        struct stat st;
        if (lstat(full, &st) != 0) continue;
        if (S_ISLNK(st.st_mode)) continue;
        if (S_ISDIR(st.st_mode)) walk_dir(full, rel, ps, tsv);
        else if (S_ISREG(st.st_mode)) check_one_file(full, rel, ps, tsv);
    }
    closedir(d);
}

/* 仅在真实 >4KB 宿主上经 ULX 执行 toybox true 冒烟（R4） */
static int run_r4_smoke(void) {
    char exe[512];
    snprintf(exe, sizeof exe, "%s/libphantom_ulx.so", g_boot.nlib);
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        char root[440], run[440], ulx[540], vfd[32], cloak[40];
        snprintf(root, sizeof root, "--root=%s", g_boot.root);
        snprintf(run, sizeof run, "--run=%s", g_boot.run);
        snprintf(ulx, sizeof ulx, "--ulx=%s", exe);
        snprintf(vfd, sizeof vfd, "--vpid-fd=%d", g_vtab_fd);
        snprintf(cloak, sizeof cloak, "--cloak-base=%d", g_cloak_base);
        char *av[] = { exe, root, run, ulx, vfd, cloak, "/system/bin/toybox", "true", 0 };
        execv(exe, av);
        _exit(127);
    }
    for (int i = 0; i < 50; i++) {
        int st = 0;
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -1;
        usleep(100000);
    }
    kill(pid, SIGKILL);
    (void)waitpid(pid, 0, 0);
    return -1;
}

int boot_rootfs_gate(void) {
    g_elf64 = g_elf32 = g_ok = g_warn = g_req_fail = 0;
    g_first_fail[0] = 0;
    g_gate_error[0] = 0;

    size_t eff_ps = effective_page_size();
    int agnostic = read_pagesize_agnostic();
    load_req_file();

    char tsv_path[512], tsv_tmp[520];
    snprintf(tsv_path, sizeof tsv_path, "%s/rootfs_align.tsv", g_boot.diag);
    snprintf(tsv_tmp, sizeof tsv_tmp, "%s.tmp", tsv_path);
    FILE *tsv = fopen(tsv_tmp, "w");
    if (tsv) {
        fprintf(tsv, "path\tkind\tmin_align\tverdict\n");
        walk_dir(g_boot.root, "", eff_ps, tsv);
        fclose(tsv);
        rename(tsv_tmp, tsv_path);
    }

    if (eff_ps > 4096u) { /* PC_ALLOW: 仅页大小大于 4KB 时强制检查 R4 */
        if (!agnostic) {
            g_req_fail++;
            if (!g_first_fail[0]) snprintf(g_first_fail, sizeof g_first_fail, "rootfs.profile(pagesize_agnostic!=1)");
        } else if (g_pc_host_page_size > 4096u && run_r4_smoke() != 0) { /* PC_ALLOW: 仅真实大于 4KB 宿主跑 R4 冒烟 */
            g_req_fail++;
            if (!g_first_fail[0]) snprintf(g_first_fail, sizeof g_first_fail, "smoke(/system/bin/toybox)");
        }
    }

    free_req();
    int gate_ok = (g_req_fail == 0 && g_elf64 > 0);
    if (!gate_ok) {
        if (!g_first_fail[0]) snprintf(g_first_fail, sizeof g_first_fail, "empty_rootfs");
        snprintf(g_gate_error, sizeof g_gate_error, "E_ROOTFS_PAGESIZE:%s", g_first_fail);
    }

    char js_path[512], js_tmp[520];
    snprintf(js_path, sizeof js_path, "%s/rootfs_gate.json", g_boot.diag);
    snprintf(js_tmp, sizeof js_tmp, "%s.tmp", js_path);
    int fd = open(js_tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) {
        char js[1024];
        int len = snprintf(js, sizeof js,
            "{\n  \"page_size\": %zu,\n  \"effective_page_size\": %zu,\n"
            "  \"total_elf64\": %d,\n  \"total_elf32\": %d,\n"
            "  \"ok\": %d,\n  \"warn\": %d,\n  \"required_fail\": %d,\n"
            "  \"pagesize_agnostic\": %d,\n  \"gate_ok\": %s,\n"
            "  \"gate_error\": \"%s\"\n}\n",
            g_pc_host_page_size, eff_ps, g_elf64, g_elf32,
            g_ok, g_warn, g_req_fail, agnostic,
            gate_ok ? "true" : "false", g_gate_error);
        if (len > 0) (void)!write(fd, js, (size_t)len);
        close(fd);
        rename(js_tmp, js_path);
    }

    if (!gate_ok) {
        pc_log(6, "PC_INIT", "rootfs gate blocked: %s", g_gate_error);
        return -1;
    }
    pc_log(4, "PC_INIT", "rootfs gate pass: elf64=%d elf32=%d warn=%d eff_ps=%zu",
           g_elf64, g_elf32, g_warn, eff_ps);
    return 0;
}
