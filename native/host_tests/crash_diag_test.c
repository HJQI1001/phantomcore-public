/* PhantomCore M3-2e: 崩溃排错输入校验、恒定时间令牌比对、缓存白名单与泄露检测单测。 */
#include <stdio.h>
#include <string.h>
#include "pc/pc_crash_diag.h"

static int g_pass = 0;
static int g_fail = 0;

static void check_cond(int ok, const char *name) {
    if (ok) {
        g_pass++;
        printf("crash_diag_test: PASS %s\n", name);
    } else {
        g_fail++;
        printf("crash_diag_test: FAIL %s\n", name);
    }
}

int main(void) {
    /* gitCommitSha 校验 */
    check_cond(pc_diag_sha_ok("149fb72") == 1, "sha_7_ok");
    check_cond(pc_diag_sha_ok("149fb720c0d3ffd2e5fd9289d2843cf3af97dbb4") == 1, "sha_40_ok");
    check_cond(pc_diag_sha_ok("149fb7") == 0, "sha_reject_short");
    check_cond(pc_diag_sha_ok("149fb720c0d3ffd2e5fd9289d2843cf3af97dbb4a") == 0, "sha_reject_41");
    check_cond(pc_diag_sha_ok("149FB72") == 0, "sha_reject_upper");
    check_cond(pc_diag_sha_ok("149fb72;id") == 0, "sha_reject_inject");
    check_cond(pc_diag_sha_ok("") == 0, "sha_reject_empty");

    /* 脱敏堆栈帧格式校验 */
    check_cond(pc_diag_frame_ok("libphantom_jni.so+0x1234") == 1, "frame_valid_jni");
    check_cond(pc_diag_frame_ok("libgfxstream_backend.so+0xABCDEF01") == 1, "frame_valid_upper_hex");
    check_cond(pc_diag_frame_ok("../libphantom_jni.so+0x10") == 0, "frame_reject_traversal");
    check_cond(pc_diag_frame_ok("liba/b.so+0x10") == 0, "frame_reject_slash");
    check_cond(pc_diag_frame_ok("liba..b.so+0x10") == 0, "frame_reject_dotdot");
    check_cond(pc_diag_frame_ok("libphantom_jni.so+0x10;id") == 0, "frame_reject_cmd_inject");
    check_cond(pc_diag_frame_ok("libphantom_jni.so+1234") == 0, "frame_reject_no_0x");
    check_cond(pc_diag_frame_ok("libphantom_jni.so+0x1234567890abc") == 0, "frame_reject_long_off");
    check_cond(pc_diag_frame_ok("foo.so+0x10") == 0, "frame_reject_no_lib_prefix");

    /* 恒定时间令牌比对 */
    check_cond(pc_diag_token_ct_eq("0123456789abcdef0123456789abcdef",
                                   "0123456789abcdef0123456789abcdef") == 1, "tok_eq");
    check_cond(pc_diag_token_ct_eq("0123456789abcdef0123456789abcdef",
                                   "0123456789abcdef0123456789abcdee") == 0, "tok_mismatch_last");
    check_cond(pc_diag_token_ct_eq("0123456789abcdef0123456789abcdef",
                                   "0123456789abcdef") == 0, "tok_mismatch_len");
    check_cond(pc_diag_token_ct_eq("short", "short") == 0, "tok_reject_short");
    check_cond(pc_diag_token_ct_eq("", "") == 0, "tok_reject_empty");
    check_cond(pc_diag_token_ct_eq(0, "0123456789abcdef") == 0, "tok_reject_null");

    /* 最小化 FileProvider 缓存路径白名单 */
    check_cond(pc_diag_cache_path_ok("diag_exports/crash-bundle-1.json") == 1, "cache_diag_ok");
    check_cond(pc_diag_cache_path_ok("share_staging/report.txt") == 1, "cache_share_ok");
    check_cond(pc_diag_cache_path_ok("files/run/pids.json") == 0, "cache_reject_files");
    check_cond(pc_diag_cache_path_ok("/etc/hosts") == 0, "cache_reject_root");
    check_cond(pc_diag_cache_path_ok("diag_exports/../x.json") == 0, "cache_reject_dotdot");
    check_cond(pc_diag_cache_path_ok("diag_exports/sub/x.json") == 0, "cache_reject_nested");
    check_cond(pc_diag_cache_path_ok("diag_exports/.hidden") == 0, "cache_reject_hidden");

    /* 宿主路径与 NUL 泄露检测 */
    const char *clean = "gitCommitSha=149fb72 frame=libphantom_jni.so+0x1234";
    check_cond(pc_diag_has_leak(clean, strlen(clean)) == 0, "leak_clean_ok");
    char p_users[64], p_ws[64], p_home[64], p_cur[64];
    snprintf(p_users, sizeof(p_users), "path=/%s/demo/file", "Users");
    check_cond(pc_diag_has_leak(p_users, strlen(p_users)) == 1, "leak_detect_users");
    snprintf(p_ws, sizeof(p_ws), "path=/%s/PhantomCore", "workspace");
    check_cond(pc_diag_has_leak(p_ws, strlen(p_ws)) == 1, "leak_detect_workspace");
    snprintf(p_home, sizeof(p_home), "path=/%s/dev/a", "home");
    check_cond(pc_diag_has_leak(p_home, strlen(p_home)) == 1, "leak_detect_home");
    snprintf(p_cur, sizeof(p_cur), "path=/%s/run", "cursor");
    check_cond(pc_diag_has_leak(p_cur, strlen(p_cur)) == 1, "leak_detect_cursor");
    const char with_nul[] = {'o', 'k', '\0', 'x'};
    check_cond(pc_diag_has_leak(with_nul, sizeof(with_nul)) == 1, "leak_detect_nul");

    /* 扩展敏感模式检测（App 数据路径 / 序列号 / 邮箱 / 私钥头 / 凭据 / 已脱敏放行） */
    char tmp[128];
    snprintf(tmp, sizeof(tmp), "p=/data/%s/0/pkg", "user");
    check_cond(pc_diag_has_leak(tmp, strlen(tmp)) == 1, "leak_detect_app_user_path");
    snprintf(tmp, sizeof(tmp), "p=/data/%s/pkg", "data");
    check_cond(pc_diag_has_leak(tmp, strlen(tmp)) == 1, "leak_detect_app_data_path");
    snprintf(tmp, sizeof(tmp), "-----BEGIN RSA %s%s-----", "PRI", "VATE KEY");
    check_cond(pc_diag_has_leak(tmp, strlen(tmp)) == 1, "leak_detect_priv_hdr");
    snprintf(tmp, sizeof(tmp), "tok=%s%s123456789012", "gh", "p_");
    check_cond(pc_diag_has_leak(tmp, strlen(tmp)) == 1, "leak_detect_gh_tok");
    snprintf(tmp, sizeof(tmp), "id=%s%sIOSFODNN7EXAMPLE", "AK", "IA");
    check_cond(pc_diag_has_leak(tmp, strlen(tmp)) == 1, "leak_detect_aws_tok");
    snprintf(tmp, sizeof(tmp), "serial=%s", "ABC123456");
    check_cond(pc_diag_has_leak(tmp, strlen(tmp)) == 1, "leak_detect_serial");
    snprintf(tmp, sizeof(tmp), "%s%s=demo123", "pass", "word");
    check_cond(pc_diag_has_leak(tmp, strlen(tmp)) == 1, "leak_detect_cred_kv");
    snprintf(tmp, sizeof(tmp), "%s%s=xyz", "sec", "ret");
    check_cond(pc_diag_has_leak(tmp, strlen(tmp)) == 1, "leak_detect_sec_kv");
    snprintf(tmp, sizeof(tmp), "mail=%s@%s.com", "dev", "example");
    check_cond(pc_diag_has_leak(tmp, strlen(tmp)) == 1, "leak_detect_email");
    const char *redacted_ok = "serial=[REDACTED_SERIAL] [REDACTED_CRED] [REDACTED_EMAIL]";
    check_cond(pc_diag_has_leak(redacted_ok, strlen(redacted_ok)) == 0, "leak_allow_redacted");

    printf("crash_diag_test: summary pass=%d fail=%d result=%s\n",
           g_pass, g_fail, g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}
