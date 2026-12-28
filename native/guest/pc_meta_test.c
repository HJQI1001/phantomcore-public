/* PhantomCore M3-2a: DEV-A 真机 AC-307 验证程序（Sidecar 元数据、SIGKILL WAL 恢复、槽位切换与 Sparse/EROFS 提取）。 */
#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>
#include <linux/stat.h>

#include "pc/pc_ksu.h"
#include "pc/pc_meta.h"

#define AC307_DIR        "/data/local/tmp/ac307_run"
#define AC307_REG        AC307_DIR "/reg_suid"
#define AC307_SGID       AC307_DIR "/reg_sgid"
#define AC307_LINK       AC307_DIR "/link_a"
#define AC307_CHR        AC307_DIR "/chr_node"
#define AC307_CRASH      AC307_DIR "/crash_file"
#define AC307_CRASH_BLK  AC307_DIR "/crash_blk"
#define AC307_UNPRIV     AC307_DIR "/unpriv_file"

#define CTX_SYS "u:object_r:system_file:s0"
#define CTX_VND "u:object_r:vendor_file:s0"
#define CTX_APP "u:object_r:app_data_file:s0"

static int g_pass = 0;
static int g_fail = 0;

static void check_cond(int ok, const char *name) {
    if (ok) {
        g_pass++;
        printf("pc_meta_test: PASS %s\n", name);
    } else {
        g_fail++;
        printf("pc_meta_test: FAIL %s errno=%d\n", name, errno);
    }
}

static int do_statx(const char *path, int flags, struct statx *sx) {
    memset(sx, 0, sizeof(*sx));
    return (int)syscall(__NR_statx, AT_FDCWD, path, flags, STATX_BASIC_STATS, sx);
}

static int grant_ksu_root(void) {
    int out_fd = -1;
    long r = syscall(__NR_reboot, (long)PC_KSU_SUPER_MAGIC1, (long)PC_KSU_SUPER_MAGIC2,
                     (long)PC_KSU_REBOOT_GET_FD, &out_fd);
    if (r != 0 || out_fd < 0) return -1;
    long gr = ioctl(out_fd, PC_KSU_IOCTL_GRANT_ROOT, 0);
    close(out_fd);
    return gr == 0 && geteuid() == 0 ? 0 : -1;
}

static void put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void put_le64(uint8_t *p, uint64_t v) {
    put_le32(p, (uint32_t)(v & 0xFFFFFFFFu));
    put_le32(p + 4, (uint32_t)(v >> 32));
}

static int verify_entry(const char *path, int follow, uid_t uid, gid_t gid,
                        mode_t mode, int chk_rdev, unsigned maj, unsigned min,
                        const char *ctx) {
    struct stat st;
    int sr = follow ? stat(path, &st) : lstat(path, &st);
    if (sr != 0) return 0;
    if (st.st_uid != uid || st.st_gid != gid || st.st_mode != mode) return 0;
    if (chk_rdev && (major(st.st_rdev) != maj || minor(st.st_rdev) != min)) return 0;

    struct statx sx;
    int sxf = follow ? 0 : AT_SYMLINK_NOFOLLOW;
    if (do_statx(path, sxf, &sx) != 0) return 0;
    if (sx.stx_uid != uid || sx.stx_gid != gid || (sx.stx_mode & 0xFFFFu) != (mode & 0xFFFFu))
        return 0;
    if (chk_rdev && (sx.stx_rdev_major != maj || sx.stx_rdev_minor != min)) return 0;

    if (ctx) {
        char buf[128];
        memset(buf, 0, sizeof(buf));
        ssize_t n = follow
            ? getxattr(path, "security.selinux", buf, sizeof(buf))
            : lgetxattr(path, "security.selinux", buf, sizeof(buf));
        if (n != (ssize_t)(strlen(ctx) + 1u) || strcmp(buf, ctx) != 0) return 0;

        char lbuf[512];
        memset(lbuf, 0, sizeof(lbuf));
        ssize_t ln = follow
            ? listxattr(path, lbuf, sizeof(lbuf))
            : llistxattr(path, lbuf, sizeof(lbuf));
        if (ln <= 0) return 0;
        int found = 0;
        for (ssize_t p = 0; p < ln; p += (ssize_t)strlen(lbuf + p) + 1) {
            if (strcmp(lbuf + p, "security.selinux") == 0) { found = 1; break; }
        }
        if (!found) return 0;
    }
    return 1;
}

static int run_unpriv(void) {
    (void)mkdir(AC307_DIR, 0755);
    int fd = open(AC307_UNPRIV, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    check_cond(fd >= 0, "unpriv_create");
    if (fd >= 0) close(fd);

    errno = 0;
    check_cond(chown(AC307_UNPRIV, 1000, 1000) == -1 && errno == EPERM, "unpriv_chown_eperm");
    errno = 0;
    check_cond(mknod(AC307_DIR "/bad_chr", S_IFCHR | 0660, makedev(10, 99)) == -1 && errno == EPERM,
               "unpriv_mknod_eperm");
    errno = 0;
    check_cond(setxattr(AC307_UNPRIV, "security.selinux", CTX_SYS, strlen(CTX_SYS) + 1u, 0) == -1 &&
               errno == EPERM, "unpriv_setxattr_eperm");

    check_cond(chmod(AC307_UNPRIV, 04755) == 0, "unpriv_chmod_04755");
    struct stat st;
    check_cond(stat(AC307_UNPRIV, &st) == 0 && (st.st_mode & 07777u) == 04755u,
               "unpriv_stat_04755");
    unlink(AC307_UNPRIV);
    printf("pc_meta_test: summary mode=unpriv pass=%d fail=%d result=%s\n",
           g_pass, g_fail, g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}

static int run_write(void) {
    check_cond(grant_ksu_root() == 0, "write_grant_root");
    (void)mkdir(AC307_DIR, 0755);
    unlink(AC307_REG);
    unlink(AC307_SGID);
    unlink(AC307_LINK);
    unlink(AC307_CHR);
    unlink(AC307_CRASH);
    unlink(AC307_CRASH_BLK);

    int fd = open(AC307_REG, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    check_cond(fd >= 0, "write_reg_create");
    if (fd >= 0) close(fd);
    check_cond(chown(AC307_REG, 1023, 1024) == 0, "write_reg_chown");
    check_cond(chmod(AC307_REG, 04755) == 0, "write_reg_chmod_04755");
    check_cond(setxattr(AC307_REG, "security.selinux", CTX_SYS, strlen(CTX_SYS) + 1u, 0) == 0,
               "write_reg_setxattr");
    check_cond(verify_entry(AC307_REG, 1, 1023, 1024, S_IFREG | 04755u, 0, 0, 0, CTX_SYS),
               "write_reg_readback");

    fd = open(AC307_SGID, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) close(fd);
    check_cond(chown(AC307_SGID, 0, 1004) == 0 && chmod(AC307_SGID, 02755) == 0,
               "write_sgid_set");

    check_cond(symlink("reg_suid", AC307_LINK) == 0, "write_symlink_create");
    check_cond(lchown(AC307_LINK, 1000, 1000) == 0, "write_symlink_lchown");
    check_cond(lsetxattr(AC307_LINK, "security.selinux", CTX_VND, strlen(CTX_VND) + 1u, 0) == 0,
               "write_symlink_lsetxattr");

    check_cond(mknod(AC307_CHR, S_IFCHR | 0660, makedev(10, 99)) == 0, "write_mknod_chr");
    check_cond(chown(AC307_CHR, 0, 1007) == 0, "write_chr_chown");
    check_cond(setxattr(AC307_CHR, "security.selinux", CTX_VND, strlen(CTX_VND) + 1u, 0) == 0,
               "write_chr_setxattr");
    check_cond(verify_entry(AC307_CHR, 1, 0, 1007, S_IFCHR | 0660u, 1, 10, 99, CTX_VND),
               "write_chr_readback");

    /* 子进程写元数据后被真实 SIGKILL 强杀 */
    int pfd[2];
    check_cond(pipe(pfd) == 0, "write_sigkill_pipe");
    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        int cfd = open(AC307_CRASH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (cfd < 0) _exit(20);
        close(cfd);
        if (chown(AC307_CRASH, 1055, 1056) != 0) _exit(21);
        if (chmod(AC307_CRASH, 04750) != 0) _exit(22);
        if (setxattr(AC307_CRASH, "security.selinux", CTX_APP, strlen(CTX_APP) + 1u, 0) != 0) _exit(23);
        if (mknod(AC307_CRASH_BLK, S_IFBLK | 0600, makedev(8, 1)) != 0) _exit(24);
        char b = 'W';
        (void)write(pfd[1], &b, 1);
        for (;;) pause();
    }
    close(pfd[1]);
    char sig = 0;
    check_cond(read(pfd[0], &sig, 1) == 1 && sig == 'W', "write_child_done");
    close(pfd[0]);
    kill(pid, SIGKILL);
    int st = 0;
    (void)waitpid(pid, &st, 0);
    check_cond(WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL, "write_child_sigkilled");
    check_cond(verify_entry(AC307_CRASH, 1, 1055, 1056, S_IFREG | 04750u, 0, 0, 0, CTX_APP),
               "write_crash_parent_readback");
    check_cond(verify_entry(AC307_CRASH_BLK, 1, 0, 0, S_IFBLK | 0600u, 1, 8, 1, NULL),
               "write_crash_blk_parent_readback");

    printf("pc_meta_test: summary mode=write pass=%d fail=%d result=%s\n",
           g_pass, g_fail, g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}

static void verify_workbench_on_device(void) {
    char sdir[128];
    snprintf(sdir, sizeof(sdir), "%s/wb", AC307_DIR);
    (void)mkdir(sdir, 0700);

    /* _a / _b 槽位切换与回退 */
    char spath[192];
    snprintf(spath, sizeof(spath), "%s/slots.json", sdir);
    const char *sha_a = "1111111111111111111111111111111111111111111111111111111111111111";
    const char *sha_b = "2222222222222222222222222222222222222222222222222222222222222222";
    pc_slot_state_t st;
    check_cond(pc_slot_init(&st, "slot_a.img", sha_a, 1u) == 0 &&
               pc_slot_stage_inactive(&st, "slot_b.img", sha_b, 2u) == 0 &&
               pc_slot_switch(&st) == 0 &&
               pc_slot_save_atomic(spath, &st) == 0,
               "wb_slot_switch_b");
    pc_slot_state_t st2;
    check_cond(pc_slot_load(spath, &st2) == 0 && st2.active == PC_SLOT_B &&
               pc_slot_rollback(&st2) == 0 && st2.active == PC_SLOT_A &&
               st2.slots[PC_SLOT_B].unbootable == 1u,
               "wb_slot_rollback_a");
    unlink(spath);

    /* Sparse 流式展开（RAW + FILL + DONT_CARE + CRC32） */
    const uint32_t blk_sz = 1u << 12; /* PC_ALLOW:真机 Sparse 块大小 4 KiB */
    size_t raw_len = 3u * blk_sz;
    uint8_t *raw = (uint8_t *)calloc(1u, raw_len);
    for (uint32_t i = 0; i < blk_sz; i++) raw[i] = (uint8_t)(i & 0xFFu);
    uint8_t fw[4] = { 0xDEu, 0xADu, 0xBEu, 0xEFu };
    for (uint32_t i = 0; i < blk_sz; i += 4u) memcpy(raw + blk_sz + i, fw, 4u);
    uint32_t crc = pc_sparse_crc32_update(0u, raw, raw_len);
    size_t slen = 28u + 4u * 12u + blk_sz + 8u;
    uint8_t *sb = (uint8_t *)calloc(1u, slen);
    size_t p = 0u;
    put_le32(sb + 0, PC_SPARSE_MAGIC); put_le16(sb + 4, 1u); put_le16(sb + 6, 0u);
    put_le16(sb + 8, 28u); put_le16(sb + 10, 12u); put_le32(sb + 12, blk_sz);
    put_le32(sb + 16, 3u); put_le32(sb + 20, 4u); put_le32(sb + 24, crc);
    p = 28u;
    put_le16(sb + p, PC_SPARSE_CHUNK_RAW); put_le32(sb + p + 4, 1u); put_le32(sb + p + 8, 12u + blk_sz);
    p += 12u; memcpy(sb + p, raw, blk_sz); p += blk_sz;
    put_le16(sb + p, PC_SPARSE_CHUNK_FILL); put_le32(sb + p + 4, 1u); put_le32(sb + p + 8, 16u);
    p += 12u; memcpy(sb + p, fw, 4u); p += 4u;
    put_le16(sb + p, PC_SPARSE_CHUNK_DONT_CARE); put_le32(sb + p + 4, 1u); put_le32(sb + p + 8, 12u);
    p += 12u;
    put_le16(sb + p, PC_SPARSE_CHUNK_CRC32); put_le32(sb + p + 4, 0u); put_le32(sb + p + 8, 16u);
    p += 12u; put_le32(sb + p, crc); p += 4u;

    char sp_in[192], sp_out[192];
    snprintf(sp_in, sizeof(sp_in), "%s/dev.simg", sdir);
    snprintf(sp_out, sizeof(sp_out), "%s/dev.raw", sdir);
    int fd = open(sp_in, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0) { (void)write(fd, sb, p); close(fd); }
    pc_sparse_info_t sinfo;
    uint8_t d1[32], d2[32];
    pc_sha256_buf(raw, raw_len, d1);
    check_cond(pc_sparse_expand_file(sp_in, sp_out, raw_len, &sinfo) == 0 &&
               pc_sha256_file(sp_out, d2) == 0 && memcmp(d1, d2, 32u) == 0,
               "wb_sparse_sha256");
    unlink(sp_in); unlink(sp_out);
    free(sb); free(raw);

    /* EROFS 只读提取（FLAT_INLINE） */
    uint8_t *er = (uint8_t *)calloc(1u, 3u * blk_sz);
    const char *payload = "ac307_erofs_device_ok\n";
    size_t plen = strlen(payload);
    put_le32(er + PC_EROFS_SUPER_OFF, PC_EROFS_MAGIC);
    er[PC_EROFS_SUPER_OFF + 12] = 12u;
    put_le16(er + PC_EROFS_SUPER_OFF + 14, 0u);
    put_le32(er + PC_EROFS_SUPER_OFF + 36, 3u);
    put_le32(er + PC_EROFS_SUPER_OFF + 40, 1u);
    put_le16(er + blk_sz, (uint16_t)(PC_EROFS_LAYOUT_FLAT_PLAIN << 1));
    put_le16(er + blk_sz + 4, (uint16_t)(S_IFDIR | 0755u));
    put_le32(er + blk_sz + 8, 13u);
    put_le32(er + blk_sz + 16, 2u);
    put_le64(er + 2u * blk_sz, 1u);
    put_le16(er + 2u * blk_sz + 8, 12u);
    er[2u * blk_sz + 10] = 1u;
    er[2u * blk_sz + 12] = 'f';
    put_le16(er + blk_sz + 32u, (uint16_t)(PC_EROFS_LAYOUT_FLAT_INLINE << 1));
    put_le16(er + blk_sz + 32u + 4, (uint16_t)(S_IFREG | 0644u));
    put_le32(er + blk_sz + 32u + 8, (uint32_t)plen);
    memcpy(er + blk_sz + 64u, payload, plen);
    char er_in[192], er_out[192];
    snprintf(er_in, sizeof(er_in), "%s/dev.erofs", sdir);
    snprintf(er_out, sizeof(er_out), "%s/f.out", sdir);
    fd = open(er_in, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0) { (void)write(fd, er, 3u * blk_sz); close(fd); }
    pc_erofs_img_t eimg;
    pc_sha256_buf(payload, plen, d1);
    check_cond(pc_erofs_open(&eimg, er_in) == 0 &&
               pc_erofs_extract_file(&eimg, 1u, er_out) == 0 &&
               pc_sha256_file(er_out, d2) == 0 && memcmp(d1, d2, 32u) == 0,
               "wb_erofs_extract_sha256");
    pc_erofs_close(&eimg);
    unlink(er_in); unlink(er_out); rmdir(sdir);
    free(er);
}

static int run_verify(void) {
    check_cond(verify_entry(AC307_REG, 1, 1023, 1024, S_IFREG | 04755u, 0, 0, 0, CTX_SYS),
               "verify_reg_after_restart");
    int fd = open(AC307_REG, O_RDONLY);
    struct stat fst;
    char fx[128];
    memset(fx, 0, sizeof(fx));
    check_cond(fd >= 0 && fstat(fd, &fst) == 0 &&
               fst.st_uid == 1023 && fst.st_gid == 1024 &&
               fst.st_mode == (S_IFREG | 04755u) &&
               fgetxattr(fd, "security.selinux", fx, sizeof(fx)) == (ssize_t)(strlen(CTX_SYS) + 1u) &&
               strcmp(fx, CTX_SYS) == 0,
               "verify_fstat_fgetxattr");
    if (fd >= 0) close(fd);

    check_cond(verify_entry(AC307_SGID, 1, 0, 1004, S_IFREG | 02755u, 0, 0, 0, NULL),
               "verify_sgid_after_restart");
    check_cond(verify_entry(AC307_LINK, 0, 1000, 1000, S_IFLNK | 0777u, 0, 0, 0, CTX_VND),
               "verify_link_after_restart");
    check_cond(verify_entry(AC307_CHR, 1, 0, 1007, S_IFCHR | 0660u, 1, 10, 99, CTX_VND),
               "verify_chr_after_restart");
    check_cond(verify_entry(AC307_CRASH, 1, 1055, 1056, S_IFREG | 04750u, 0, 0, 0, CTX_APP),
               "verify_sigkill_file_after_restart");
    check_cond(verify_entry(AC307_CRASH_BLK, 1, 0, 0, S_IFBLK | 0600u, 1, 8, 1, NULL),
               "verify_sigkill_blk_after_restart");

    verify_workbench_on_device();

    /* 清理夹具并确认 unlink 移除 */
    unlink(AC307_REG);
    unlink(AC307_SGID);
    unlink(AC307_LINK);
    unlink(AC307_CHR);
    unlink(AC307_CRASH);
    unlink(AC307_CRASH_BLK);
    rmdir(AC307_DIR);
    check_cond(access(AC307_REG, F_OK) != 0, "verify_cleanup_done");

    printf("pc_meta_test: summary mode=verify pass=%d fail=%d result=%s\n",
           g_pass, g_fail, g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    const char *mode = (argc > 1) ? argv[1] : "--mode=unpriv";
    if (strcmp(mode, "--mode=unpriv") == 0) return run_unpriv();
    if (strcmp(mode, "--mode=write") == 0) return run_write();
    if (strcmp(mode, "--mode=verify") == 0) return run_verify();
    printf("pc_meta_test: unknown mode %s\n", mode);
    return 2;
}
