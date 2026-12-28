/* PhantomCore M3-1a: Guest 侧多层 OverlayFS、Whiteout、getdents64、防逃逸与双 UID 视图隔离真机验证 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include "guest_common.h"
#include "pc/pc_base.h"

struct g_dirent64 {
    uint64_t       d_ino;
    int64_t        d_off;
    unsigned short d_reclen;
    unsigned char  d_type;
    char           d_name[];
};

static int g_pass, g_fail;

static void check(const char *name, int cond) {
    if (cond) {
        g_pass++;
        printf("pc_overlay_test: PASS %s\n", name);
    } else {
        g_fail++;
        printf("pc_overlay_test: FAIL %s (errno=%d)\n", name, errno);
    }
}

static int read_all(const char *path, char *buf, size_t cap) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -errno;
    ssize_t n = read(fd, buf, cap - 1u);
    int e = errno;
    close(fd);
    if (n < 0) return -e;
    buf[n] = '\0';
    return (int)n;
}

static int check_content(const char *name, const char *path, const char *want) {
    char buf[256];
    int n = read_all(path, buf, sizeof(buf));
    int ok = (n >= 0 && strcmp(buf, want) == 0);
    if (!ok) {
        printf("pc_overlay_test: content mismatch %s path=%s got=%d '%s' want='%s'\n",
               name, path, n, n >= 0 ? buf : "<err>", want);
    }
    check(name, ok);
    return ok;
}

static void check_enoent(const char *name, const char *path) {
    errno = 0;
    int fd = open(path, O_RDONLY);
    int e1 = (fd < 0) ? errno : 0;
    if (fd >= 0) close(fd);
    errno = 0;
    struct stat st;
    int sr = stat(path, &st);
    int e2 = (sr < 0) ? errno : 0;
    check(name, fd < 0 && e1 == ENOENT && sr < 0 && e2 == ENOENT);
}

typedef struct name_list {
    char names[128][128];
    int  count;
    int  dups;
    int  wh_seen;
} name_list_t;

static void list_add(name_list_t *nl, const char *nm) {
    if (strncmp(nm, ".wh.", 4) == 0) nl->wh_seen++;
    for (int i = 0; i < nl->count; i++) {
        if (strcmp(nl->names[i], nm) == 0) { nl->dups++; return; }
    }
    if (nl->count < 128) {
        snprintf(nl->names[nl->count], sizeof(nl->names[0]), "%s", nm);
        nl->count++;
    }
}

static int list_has(const name_list_t *nl, const char *nm) {
    for (int i = 0; i < nl->count; i++) {
        if (strcmp(nl->names[i], nm) == 0) return 1;
    }
    return 0;
}

static void scan_getdents_small(int dfd, name_list_t *nl) {
    memset(nl, 0, sizeof(*nl));
    char buf[96]; /* 故意使用小缓冲验证跨多次系统调用分页稳定性 */
    for (;;) {
        long r = syscall(__NR_getdents64, dfd, buf, sizeof(buf));
        if (r <= 0) break;
        size_t off = 0u;
        while (off < (size_t)r) {
            struct g_dirent64 *d = (struct g_dirent64 *)(buf + off);
            if (d->d_reclen == 0u) break;
            list_add(nl, d->d_name);
            off += d->d_reclen;
        }
    }
}

static int maps_contains(const char *needle) {
    int fd = open("/proc/self/maps", O_RDONLY);
    if (fd < 0) return -1;
    char buf[8192];
    size_t carry = 0u;
    int found = 0;
    for (;;) {
        ssize_t n = read(fd, buf + carry, sizeof(buf) - 1u - carry);
        if (n <= 0) break;
        size_t total = carry + (size_t)n;
        buf[total] = '\0';
        if (strstr(buf, needle) != NULL) { found = 1; break; }
        carry = (total > 256u) ? 256u : total;
        memmove(buf, buf + total - carry, carry);
    }
    close(fd);
    return found;
}

static int count_cloaked_fds_visible(void) {
    int dfd = open("/proc/self/fd", O_RDONLY | O_DIRECTORY);
    if (dfd < 0) return -1;
    int base = 32768 - PC_CLOAK_RESERVE;
    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_max > (rlim_t)PC_CLOAK_RESERVE) {
        base = (int)(rl.rlim_max - PC_CLOAK_RESERVE);
    }
    char buf[8192];
    int leaks = 0;
    for (;;) {
        long r = syscall(__NR_getdents64, dfd, buf, sizeof(buf));
        if (r <= 0) break;
        size_t off = 0u;
        while (off < (size_t)r) {
            struct g_dirent64 *d = (struct g_dirent64 *)(buf + off);
            if (d->d_reclen == 0u) break;
            if (d->d_name[0] >= '0' && d->d_name[0] <= '9') {
                int v = atoi(d->d_name);
                if (v >= base) leaks++;
            }
            off += d->d_reclen;
        }
    }
    close(dfd);
    return leaks;
}

static const char *arg_str(int argc, char **argv, const char *key, const char *def) {
    size_t kl = strlen(key);
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], key, kl) == 0) {
            if (argv[i][kl] == '=') return argv[i] + kl + 1;
            if (argv[i][kl] == 0 && i + 1 < argc) return argv[i + 1];
        }
    }
    return def;
}

int main(int argc, char **argv) {
    const char *dir = arg_str(argc, argv, "--dir", "/data/local/tmp/ovl_ac304");
    long expect_mods = pc_arg_long(argc, argv, "--expect-modules", 1);
    char p[512];

    if (expect_mods) {
        /* 1. 三层覆盖优先级（mod2 > mod1 > upper > base） */
        snprintf(p, sizeof(p), "%s/shared.txt", dir);
        check_content("prio_shared_mod2", p, "from_mod2\n");
        snprintf(p, sizeof(p), "%s/mod2_only.txt", dir);
        check_content("mod2_only", p, "m2\n");
        snprintf(p, sizeof(p), "%s/mod1_only.txt", dir);
        check_content("mod1_only", p, "m1\n");
        snprintf(p, sizeof(p), "%s/only_upper.txt", dir);
        check_content("upper_only", p, "up\n");
        snprintf(p, sizeof(p), "%s/only_base.txt", dir);
        check_content("base_only", p, "base_only\n");

        /* 2. Whiteout 与 Opaque 目录阻断 */
        snprintf(p, sizeof(p), "%s/masked_by_mod1.txt", dir);
        check_enoent("whiteout_by_mod1", p);
        snprintf(p, sizeof(p), "%s/masked_by_upper.txt", dir);
        check_enoent("whiteout_by_upper", p);
        snprintf(p, sizeof(p), "%s/opq_dir/old_base_file.txt", dir);
        check_enoent("opaque_hides_base", p);
        snprintf(p, sizeof(p), "%s/opq_dir/mod1_opq_file.txt", dir);
        check_content("opaque_shows_mod1", p, "new_in_opq\n");

        /* 3. getdents64 小缓冲分页与 lseek(0) 回退一致性 */
        int dfd = open(dir, O_RDONLY | O_DIRECTORY);
        check("open_dir_ok", dfd >= 0);
        if (dfd >= 0) {
            name_list_t nl1, nl2;
            scan_getdents_small(dfd, &nl1);
            check("getdents_no_dups", nl1.dups == 0);
            check("getdents_no_wh", nl1.wh_seen == 0);
            check("getdents_has_expected",
                  list_has(&nl1, "shared.txt") && list_has(&nl1, "mod2_only.txt") &&
                  list_has(&nl1, "mod1_only.txt") && list_has(&nl1, "only_upper.txt") &&
                  list_has(&nl1, "only_base.txt") && list_has(&nl1, "opq_dir"));
            check("getdents_hides_masked",
                  !list_has(&nl1, "masked_by_mod1.txt") && !list_has(&nl1, "masked_by_upper.txt"));

            lseek(dfd, 0, SEEK_SET);
            scan_getdents_small(dfd, &nl2);
            int same = (nl1.count == nl2.count && nl2.dups == 0 && nl2.wh_seen == 0);
            for (int i = 0; same && i < nl1.count; i++) {
                if (!list_has(&nl2, nl1.names[i])) same = 0;
            }
            check("getdents_rewind_stable", same);

            /* 4. dirfd + ../ 越界防逃逸与跨层符号链接 */
            char rel_esc[512];
            snprintf(rel_esc, sizeof(rel_esc), "../../../../../../../../../../%s/shared.txt",
                     dir[0] == '/' ? dir + 1 : dir);
            int efd = openat(dfd, rel_esc, O_RDONLY);
            char ebuf[64];
            ssize_t en = (efd >= 0) ? read(efd, ebuf, sizeof(ebuf) - 1u) : -1;
            if (efd >= 0) close(efd);
            if (en >= 0) ebuf[en] = '\0';
            check("dirfd_dotdot_stays_guest_root", en > 0 && strcmp(ebuf, "from_mod2\n") == 0);

            int pfd = openat(dfd, "../../../../../../../../../../proc/1/status", O_RDONLY);
            check("dirfd_dotdot_proc_isolated", pfd >= 0);
            if (pfd >= 0) close(pfd);

            snprintf(p, sizeof(p), "%s/cross_link", dir);
            check_content("cross_layer_symlink", p, "base_only\n");
            snprintf(p, sizeof(p), "%s/escape_link", dir);
            check_content("escape_symlink_contained", p, "from_mod2\n");

            /* 5. 写时拷贝（Copy-Up）与底层 Whiteout unlink */
            snprintf(p, sizeof(p), "%s/copyup_target.txt", dir);
            int wfd = open(p, O_WRONLY | O_APPEND);
            int wok = (wfd >= 0 && write(wfd, "_upper_edit\n", 12) == 12);
            if (wfd >= 0) close(wfd);
            check("copyup_append_ok", wok);
            check_content("copyup_readback", p, "original_base_bytes\n_upper_edit\n");

            int ur = unlinkat(dfd, "unlink_me.txt", 0);
            check("unlink_base_via_whiteout", ur == 0);
            snprintf(p, sizeof(p), "%s/unlink_me.txt", dir);
            check_enoent("unlink_now_enoent", p);
            close(dfd);
        }

        /* 6. mmap 与 maps 常规视图可见 + cloaked FD 无泄漏 */
        snprintf(p, sizeof(p), "%s/mapped_mod.bin", dir);
        int mfd = open(p, O_RDONLY);
        void *mp = (mfd >= 0) ? mmap(NULL, 16384u, PROT_READ, MAP_PRIVATE, mfd, 0) : MAP_FAILED;
        check("mmap_mod_normal_visible", mp != MAP_FAILED && maps_contains("mapped_mod.bin") == 1);
        if (mp != MAP_FAILED) munmap(mp, 16384u);
        if (mfd >= 0) close(mfd);
        check("no_cloaked_fd_leak", count_cloaked_fds_visible() == 0);
    } else {
        /* umount_modules=true UID 隔离视图 */
        snprintf(p, sizeof(p), "%s/mod2_only.txt", dir);
        check_enoent("umount_hides_mod2", p);
        snprintf(p, sizeof(p), "%s/mod1_only.txt", dir);
        check_enoent("umount_hides_mod1", p);
        snprintf(p, sizeof(p), "%s/mapped_mod.bin", dir);
        check_enoent("umount_hides_mapped_mod", p);

        snprintf(p, sizeof(p), "%s/shared.txt", dir);
        check_content("umount_shared_from_upper", p, "from_upper\n");
        snprintf(p, sizeof(p), "%s/masked_by_mod1.txt", dir);
        check_content("umount_bypasses_mod1_wh", p, "base_should_be_hidden\n");
        snprintf(p, sizeof(p), "%s/opq_dir/old_base_file.txt", dir);
        check_content("umount_bypasses_mod1_opq", p, "old_base_in_opq\n");

        int dfd = open(dir, O_RDONLY | O_DIRECTORY);
        check("umount_open_dir_ok", dfd >= 0);
        if (dfd >= 0) {
            name_list_t nl;
            scan_getdents_small(dfd, &nl);
            check("umount_getdents_no_dups_no_wh", nl.dups == 0 && nl.wh_seen == 0);
            check("umount_getdents_no_mod_files",
                  !list_has(&nl, "mod2_only.txt") &&
                  !list_has(&nl, "mod1_only.txt") &&
                  !list_has(&nl, "mapped_mod.bin") &&
                  list_has(&nl, "shared.txt") &&
                  list_has(&nl, "only_base.txt") &&
                  list_has(&nl, "masked_by_mod1.txt"));
            close(dfd);
        }

        check("umount_maps_no_ovl_mod", maps_contains("ovl_test/mod") == 0);
        check("umount_maps_no_ulx", maps_contains("libphantom_ulx.so") == 0);
        check("umount_maps_no_phantom", maps_contains("libphantom_") == 0);
        check("umount_maps_no_zygisk", maps_contains("/zygisk/") == 0);
        check("umount_no_cloaked_fd_leak", count_cloaked_fds_visible() == 0);
    }

    printf("pc_overlay_test: summary mode=%s pass=%d fail=%d result=%s\n",
           expect_mods ? "normal" : "umount", g_pass, g_fail, g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}
