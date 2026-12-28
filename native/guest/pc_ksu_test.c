/* PhantomCore M3-1b: Guest 侧协议级 KernelSU 双协议与免 su 原地提权真机验证 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#include "pc/pc_ksu.h"

static int g_pass, g_fail;

static void check(const char *name, int cond) {
    if (cond) {
        g_pass++;
        printf("pc_ksu_test: PASS %s\n", name);
    } else {
        g_fail++;
        printf("pc_ksu_test: FAIL %s (errno=%d)\n", name, errno);
    }
}

static int run_unauth(void) {
    int kfd = -1;
    uint32_t ver = 0u, reply = 0u;
    check("initial_uid_2000", geteuid() == 2000u && getuid() == 2000u);
    errno = 0;
    long r1 = syscall(__NR_reboot, (long)PC_KSU_SUPER_MAGIC1, (long)PC_KSU_SUPER_MAGIC2,
                      (long)PC_KSU_REBOOT_GET_FD, &kfd);
    check("reboot_unauth_einval", r1 == -1 && errno == EINVAL && kfd == -1);
    errno = 0;
    long r2 = syscall(__NR_prctl, (long)PC_KSU_PRCTL_OPT, (long)PC_KSU_PRCTL_GET_VERSION,
                      &ver, 0L, &reply);
    check("prctl_unauth_einval", r2 == -1 && errno == EINVAL && ver == 0u && reply == 0u);
    return 0;
}

static int run_legacy_unauth(void) {
    uint32_t ver = 0u, reply = 0u;
    errno = 0;
    long r1 = syscall(__NR_prctl, (long)PC_KSU_PRCTL_OPT, (long)PC_KSU_PRCTL_GET_VERSION,
                      &ver, 0L, &reply);
    check("legacy_unauth_ver_einval", r1 == -1 && errno == EINVAL && reply == 0u);
    errno = 0;
    long r2 = syscall(__NR_prctl, (long)PC_KSU_PRCTL_OPT, (long)PC_KSU_PRCTL_GRANT_ROOT,
                      0L, 0L, &reply);
    check("legacy_unauth_root_einval", r2 == -1 && errno == EINVAL && geteuid() == 2000u);
    return 0;
}

static int run_legacy(long hold_ms) {
    uint32_t ver = 0u, reply = 0u;
    long r1 = syscall(__NR_prctl, (long)PC_KSU_PRCTL_OPT, (long)PC_KSU_PRCTL_GET_VERSION,
                      &ver, 0L, &reply);
    check("legacy_get_version", r1 == 0 && ver == PC_KSU_API_VERSION && reply == PC_KSU_PRCTL_OPT);

    pc_ksu_uid_query_t q = { PC_KSU_UID_SELF, 0u };
    reply = 0u;
    long r2 = syscall(__NR_prctl, (long)PC_KSU_PRCTL_OPT, (long)PC_KSU_PRCTL_UID_GRANTED,
                      &q, 0L, &reply);
    check("legacy_uid_granted", r2 == 0 && q.result == 1u && reply == PC_KSU_PRCTL_OPT);

    reply = 0u;
    long r3 = syscall(__NR_prctl, (long)PC_KSU_PRCTL_OPT, (long)PC_KSU_PRCTL_GRANT_ROOT,
                      0L, 0L, &reply);
    check("legacy_grant_root", r3 == 0 && reply == PC_KSU_PRCTL_OPT && geteuid() == 0u && getuid() == 0u);
    if (hold_ms > 0) {
        printf("pc_ksu_test: READY_HOLD pid=%d euid=%u\n", (int)getpid(), (unsigned)geteuid());
        fflush(stdout);
        usleep((useconds_t)(hold_ms * 1000L));
    }
    return 0;
}

static int run_auth(long hold_ms) {
    int kfd = -1;
    long rr = syscall(__NR_reboot, (long)PC_KSU_SUPER_MAGIC1, (long)PC_KSU_SUPER_MAGIC2,
                      (long)PC_KSU_REBOOT_GET_FD, &kfd);
    check("reboot_get_driver_fd", rr == 0 && kfd >= 0);
    if (kfd < 0) return 1;

    pc_ksu_info_t info;
    memset(&info, 0, sizeof(info));
    check("ioctl_get_info",
          ioctl(kfd, PC_KSU_IOCTL_GET_INFO, &info) == 0 &&
          info.api_version == PC_KSU_API_VERSION &&
          (info.flags & PC_KSU_INFO_FLAG_POLICY_LOADED) != 0u &&
          (info.flags & PC_KSU_INFO_FLAG_LEGACY_PRCTL) == 0u);

    pc_ksu_uid_query_t q;
    q.uid = PC_KSU_UID_SELF; q.result = 0u;
    check("ioctl_uid_granted_self", ioctl(kfd, PC_KSU_IOCTL_UID_GRANTED, &q) == 0 && q.result == 1u);
    q.uid = 65000u; q.result = 99u;
    check("ioctl_uid_granted_other_zero", ioctl(kfd, PC_KSU_IOCTL_UID_GRANTED, &q) == 0 && q.result == 0u);
    q.uid = 10042u; q.result = 0u;
    check("ioctl_uid_should_umnt_10042", ioctl(kfd, PC_KSU_IOCTL_UID_SHOULD_UMNT, &q) == 0 && q.result == 1u);
    q.uid = 65000u; q.result = 99u;
    check("ioctl_uid_should_umnt_other_zero", ioctl(kfd, PC_KSU_IOCTL_UID_SHOULD_UMNT, &q) == 0 && q.result == 0u);

    pc_ksu_profile_t self_p;
    memset(&self_p, 0, sizeof(self_p));
    self_p.uid = PC_KSU_UID_SELF;
    check("ioctl_get_app_profile_self",
          ioctl(kfd, PC_KSU_IOCTL_GET_APP_PROFILE, &self_p) == 0 &&
          (self_p.flags & PC_KSU_FLAG_ALLOW_SU) != 0u);

    /* 负例 1：已授权 UID 尝试给其他未授权 UID (10099) 授权 ALLOW_SU，必须返回 -EPERM 且策略未变 */
    pc_ksu_profile_t grant_other;
    memset(&grant_other, 0, sizeof(grant_other));
    grant_other.uid = 10099u;
    grant_other.flags = PC_KSU_FLAG_ALLOW_SU;
    grant_other.target_uid = 0u;
    grant_other.target_gid = 0u;
    snprintf(grant_other.package_name, sizeof(grant_other.package_name), "%s", "io.test.hijack");
    snprintf(grant_other.selinux_domain, sizeof(grant_other.selinux_domain), "%s", "u:r:shell:s0");
    errno = 0;
    check("ioctl_set_profile_grant_other_eperm",
          ioctl(kfd, PC_KSU_IOCTL_SET_APP_PROFILE, &grant_other) == -1 && errno == EPERM);

    pc_ksu_profile_t rb_other;
    memset(&rb_other, 0, sizeof(rb_other));
    rb_other.uid = 10099u;
    errno = 0;
    check("grant_other_not_persisted",
          ioctl(kfd, PC_KSU_IOCTL_GET_APP_PROFILE, &rb_other) == -1 && errno == ENOENT);
    q.uid = 10099u; q.result = 99u;
    check("grant_other_uid_granted_zero",
          ioctl(kfd, PC_KSU_IOCTL_UID_GRANTED, &q) == 0 && q.result == 0u);

    /* 负例 2：已授权 UID 尝试撤销其他 UID (10042) 策略，必须返回 -EPERM 且原策略保持不变 */
    pc_ksu_profile_t revoke_other;
    memset(&revoke_other, 0, sizeof(revoke_other));
    revoke_other.uid = 10042u;
    revoke_other.flags = 0u;
    revoke_other.target_uid = 10042u;
    revoke_other.target_gid = 10042u;
    snprintf(revoke_other.package_name, sizeof(revoke_other.package_name), "%s", "io.example.umnt");
    snprintf(revoke_other.selinux_domain, sizeof(revoke_other.selinux_domain), "%s", "u:r:untrusted_app:s0");
    errno = 0;
    check("ioctl_set_profile_revoke_other_eperm",
          ioctl(kfd, PC_KSU_IOCTL_SET_APP_PROFILE, &revoke_other) == -1 && errno == EPERM);

    pc_ksu_profile_t rb_10042;
    memset(&rb_10042, 0, sizeof(rb_10042));
    rb_10042.uid = 10042u;
    check("revoke_other_unchanged",
          ioctl(kfd, PC_KSU_IOCTL_GET_APP_PROFILE, &rb_10042) == 0 &&
          rb_10042.flags == PC_KSU_FLAG_UMOUNT_MODULES);
    q.uid = 10042u; q.result = 0u;
    check("revoke_other_umnt_still_one",
          ioctl(kfd, PC_KSU_IOCTL_UID_SHOULD_UMNT, &q) == 0 && q.result == 1u);

    /* 负例 3：已授权 UID 尝试改写自身 profile，策略写入仅限宿主 ctl.sock，同样返回 -EPERM */
    pc_ksu_profile_t self_mod;
    memset(&self_mod, 0, sizeof(self_mod));
    self_mod.uid = PC_KSU_UID_SELF;
    self_mod.flags = PC_KSU_FLAG_ALLOW_SU | PC_KSU_FLAG_UMOUNT_MODULES;
    errno = 0;
    check("ioctl_set_profile_self_eperm",
          ioctl(kfd, PC_KSU_IOCTL_SET_APP_PROFILE, &self_mod) == -1 && errno == EPERM);

    /* 默认关闭 legacy_prctl_compat 时，已授权 UID 调用旧版 prctl 也应返回 -EINVAL */
    uint32_t ver = 0u, reply = 0u;
    errno = 0;
    long pr = syscall(__NR_prctl, (long)PC_KSU_PRCTL_OPT, (long)PC_KSU_PRCTL_GET_VERSION,
                      &ver, 0L, &reply);
    check("legacy_prctl_off_einval", pr == -1 && errno == EINVAL && ver == 0u);

    errno = 0;
    check("ioctl_unknown_einval", ioctl(kfd, PC_KSU_IOC(PC_KSU_IOC_NONE, 99u, 0u), 0) == -1 && errno == EINVAL);

    check("ioctl_grant_root", ioctl(kfd, PC_KSU_IOCTL_GRANT_ROOT, 0) == 0 && geteuid() == 0u && getuid() == 0u);
    if (hold_ms > 0) {
        printf("pc_ksu_test: READY_HOLD pid=%d euid=%u\n", (int)getpid(), (unsigned)geteuid());
        fflush(stdout);
        usleep((useconds_t)(hold_ms * 1000L));
    }
    check("close_driver_fd", close(kfd) == 0);
    return 0;
}

static int run_check_ctl_upsert(void) {
    int kfd = -1;
    long rr = syscall(__NR_reboot, (long)PC_KSU_SUPER_MAGIC1, (long)PC_KSU_SUPER_MAGIC2,
                      (long)PC_KSU_REBOOT_GET_FD, &kfd);
    check("ctl_upsert_get_driver_fd", rr == 0 && kfd >= 0);
    if (kfd < 0) return 1;

    pc_ksu_profile_t rb_p;
    memset(&rb_p, 0, sizeof(rb_p));
    rb_p.uid = 10099u;
    check("ctl_upsert_profile_readback",
          ioctl(kfd, PC_KSU_IOCTL_GET_APP_PROFILE, &rb_p) == 0 &&
          rb_p.flags == PC_KSU_FLAG_UMOUNT_MODULES &&
          strcmp(rb_p.package_name, "io.test.ctlupsert") == 0);

    pc_ksu_uid_query_t q = { 10099u, 0u };
    check("ctl_upsert_uid_should_umnt",
          ioctl(kfd, PC_KSU_IOCTL_UID_SHOULD_UMNT, &q) == 0 && q.result == 1u);
    check("ctl_upsert_close_fd", close(kfd) == 0);
    return 0;
}

int main(int argc, char **argv) {
    const char *mode = "unauth";
    long hold_ms = 0;
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], "--mode=", 7) == 0) mode = argv[i] + 7;
        else if (strncmp(argv[i], "--hold-ms=", 10) == 0) hold_ms = atol(argv[i] + 10);
    }
    if (strcmp(mode, "unauth") == 0) (void)run_unauth();
    else if (strcmp(mode, "auth") == 0) (void)run_auth(hold_ms);
    else if (strcmp(mode, "check-ctl-upsert") == 0) (void)run_check_ctl_upsert();
    else if (strcmp(mode, "legacy") == 0) (void)run_legacy(hold_ms);
    else if (strcmp(mode, "legacy-unauth") == 0) (void)run_legacy_unauth();
    else {
        printf("pc_ksu_test: unknown mode %s\n", mode);
        return 2;
    }
    printf("pc_ksu_test: summary mode=%s pass=%d fail=%d result=%s\n",
           mode, g_pass, g_fail, g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}
