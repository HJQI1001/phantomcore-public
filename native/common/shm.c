/* PhantomCore: 共享内存三级回落实现（memfd_create -> O_TMPFILE -> O_CREAT|O_EXCL + unlink，§4.5） */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include "pc/pc_shm.h"

static _Atomic int g_shm_debuggable = 0;
static _Atomic unsigned long g_shm_seq = 0;

void pc_shm_set_debuggable(int on) {
    atomic_store_explicit(&g_shm_debuggable, on ? 1 : 0, memory_order_release);
}

/* 仅 debuggable 构建读取 <run_dir>/test.force_no_memfd：
 *   0 = 正常走 memfd_create
 *   1 = 跳过 memfd_create，先试 O_TMPFILE 再试 unlink
 *   2 = 跳过 memfd_create 与 O_TMPFILE，强制走 fallback_unlinked */
static int shm_force_mode(const char *run_dir) {
    if (!run_dir || !run_dir[0] || !atomic_load_explicit(&g_shm_debuggable, memory_order_acquire))
        return 0;
    char path[640];
    if (snprintf(path, sizeof path, "%s/test.force_no_memfd", run_dir) >= (int)sizeof path)
        return 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    char buf[32];
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n > 0) {
        buf[n] = '\0';
        if (strncmp(buf, "unlink", 6) == 0) return 2;
    }
    return 1;
}

static void ensure_tmp_dir(const char *run_dir, char *out, size_t cap) {
    snprintf(out, cap, "%s/tmp", run_dir);
    (void)mkdir(out, 0700);
}

int pc_shm_create(const char *name, const char *run_dir, size_t size, int cloexec, const char **how) {
    int mode = shm_force_mode(run_dir);
    int fd = -1;
    const char *used = "none";
    int oflags = O_RDWR | (cloexec ? O_CLOEXEC : 0);

    if (mode == 0) {
        fd = (int)syscall(__NR_memfd_create, name ? name : "pc", cloexec ? 1u /* MFD_CLOEXEC */ : 0u);
        if (fd >= 0) used = "ok";
    }

    if (fd < 0 && run_dir && run_dir[0]) {
        char tmpdir[640];
        ensure_tmp_dir(run_dir, tmpdir, sizeof tmpdir);

        if (mode <= 1) {
            fd = open(tmpdir, oflags | O_TMPFILE, 0600);
            if (fd >= 0) used = "fallback_tmpfile";
        }

        if (fd < 0) {
            pid_t pid = getpid();
            for (int tries = 0; tries < 32; tries++) {
                unsigned long seq = atomic_fetch_add_explicit(&g_shm_seq, 1ul, memory_order_relaxed);
                char fpath[700];
                if (snprintf(fpath, sizeof fpath, "%s/.shm-%d-%lu", tmpdir, (int)pid, seq) >= (int)sizeof fpath)
                    break;
                fd = open(fpath, oflags | O_CREAT | O_EXCL, 0600);
                if (fd >= 0) {
                    (void)unlink(fpath);
                    used = "fallback_unlinked";
                    break;
                }
                if (errno != EEXIST) break;
            }
        }
    }

    if (fd < 0) {
        if (how) *how = "failed";
        return -1;
    }
    if (size > 0 && ftruncate(fd, (off_t)size) != 0) {
        close(fd);
        if (how) *how = "ftruncate_failed";
        return -1;
    }
    if (how) *how = used;
    return fd;
}

int pc_memfd_create_fallback(const char *name, const char *tmpdir, const char **how) {
    return pc_shm_create(name, tmpdir, 0, 1, how);
}
