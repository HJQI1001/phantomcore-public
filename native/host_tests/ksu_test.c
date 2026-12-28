/* PhantomCore M3-1b 宿主单测：验证 pc_ksu.h ABI、ioctl 魔数、策略解析序列化与恒定时间查表 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "pc/pc_ksu.h"

int main(void) {
    /* 1. ABI 与 ioctl 魔数校验 */
    assert(sizeof(pc_ksu_profile_t) == 216u);
    assert(sizeof(pc_ksu_info_t) == 16u);
    assert(sizeof(pc_ksu_uid_query_t) == 8u);
    assert(sizeof(pc_ksu_prop_req_t) == 392u);
    assert(sizeof(pc_ksu_vmount_req_t) == 1032u);
    assert((PC_KSU_IOCTL_GET_INFO & 0xFF00u) == ((uint32_t)'K' << 8));
    assert((PC_KSU_IOCTL_GRANT_ROOT & 0xFF00u) == ((uint32_t)'K' << 8));
    assert((PC_KSU_IOCTL_GET_APP_PROFILE & 0xFF00u) == ((uint32_t)'K' << 8));
    assert((PC_KSU_IOCTL_SET_APP_PROFILE & 0xFF00u) == ((uint32_t)'K' << 8));
    assert((PC_KSU_IOCTL_UID_GRANTED & 0xFF00u) == ((uint32_t)'K' << 8));
    assert((PC_KSU_IOCTL_UID_SHOULD_UMNT & 0xFF00u) == ((uint32_t)'K' << 8));
    assert((PC_KSU_IOCTL_RESETPROP & 0xFF00u) == ((uint32_t)'K' << 8));
    assert((PC_KSU_IOCTL_VMOUNT & 0xFF00u) == ((uint32_t)'K' << 8));

    /* 2. 合法策略解析与往返序列化 */
    const char *txt =
        "legacy_prctl=1\n"
        "profile=2000,1,0,0,0x3fffffffff,com.android.shell,u:r:shell:s0\n"
        "profile=10042,2,10042,10042,0x0,io.example.app,u:r:untrusted_app:s0\n";
    pc_ksu_policy_t pol;
    assert(pc_ksu_parse_policy_text(txt, strlen(txt), &pol, 1) == 0);
    assert(pol.legacy_prctl == 1u);
    assert(pol.count == 2u);

    char ser[4096]; /* PC_ALLOW:宿主单测序列化缓冲，与页大小无关 */
    int slen = pc_ksu_serialize_policy(&pol, ser, sizeof(ser));
    assert(slen > 0);
    pc_ksu_policy_t rt;
    assert(pc_ksu_parse_policy_text(ser, (size_t)slen, &rt, 1) == 0);
    assert(rt.legacy_prctl == pol.legacy_prctl && rt.count == pol.count);
    assert(memcmp(&rt.profiles[0], &pol.profiles[0], sizeof(pc_ksu_profile_t)) == 0);
    assert(memcmp(&rt.profiles[1], &pol.profiles[1], sizeof(pc_ksu_profile_t)) == 0);

    /* 3. 恒定时间查表（命中、未命中、空策略） */
    uint32_t flags = 0u;
    pc_ksu_profile_t found;
    assert(pc_ksu_policy_lookup_ct(&rt, 2000u, &flags, &found) == 1);
    assert(flags == PC_KSU_FLAG_ALLOW_SU && strcmp(found.package_name, "com.android.shell") == 0);
    assert(pc_ksu_policy_lookup_ct(&rt, 10042u, &flags, &found) == 1);
    assert(flags == PC_KSU_FLAG_UMOUNT_MODULES && found.target_uid == 10042u);
    assert(pc_ksu_policy_lookup_ct(&rt, 65000u, &flags, &found) == 0);
    assert(flags == 0u && found.uid == 0u);
    pc_ksu_policy_t empty;
    memset(&empty, 0, sizeof(empty));
    assert(pc_ksu_policy_lookup_ct(&empty, 2000u, &flags, &found) == 0 && flags == 0u);

    /* 4. upsert 覆盖与 64 条上限 */
    pc_ksu_profile_t upd = rt.profiles[0];
    upd.flags = PC_KSU_FLAG_ALLOW_SU | PC_KSU_FLAG_UMOUNT_MODULES;
    assert(pc_ksu_policy_upsert(&rt, &upd) == 0);
    assert(rt.count == 2u);
    assert(pc_ksu_policy_lookup_ct(&rt, 2000u, &flags, 0) == 1 && flags == 3u);

    pc_ksu_policy_t full;
    memset(&full, 0, sizeof(full));
    for (uint32_t i = 0u; i < PC_KSU_MAX_PROFILES; i++) {
        pc_ksu_profile_t item;
        memset(&item, 0, sizeof(item));
        item.uid = 20000u + i;
        item.flags = PC_KSU_FLAG_UMOUNT_MODULES;
        assert(pc_ksu_policy_upsert(&full, &item) == 0);
    }
    assert(full.count == PC_KSU_MAX_PROFILES);
    pc_ksu_profile_t extra;
    memset(&extra, 0, sizeof(extra));
    extra.uid = 30000u;
    assert(pc_ksu_policy_upsert(&full, &extra) != 0);

    /* 满表时允许原地覆盖已有 UID */
    pc_ksu_profile_t full_upd = full.profiles[0];
    full_upd.flags = PC_KSU_FLAG_ALLOW_SU;
    assert(pc_ksu_policy_upsert(&full, &full_upd) == 0 && full.count == PC_KSU_MAX_PROFILES);
    assert(pc_ksu_policy_lookup_ct(&full, 20000u, &flags, 0) == 1 && flags == PC_KSU_FLAG_ALLOW_SU);

    /* 5. validate 与 upsert 边界防御（PR #23 P1 配套加固） */
    assert(pc_ksu_profile_validate(0) != 0);
    pc_ksu_profile_t bad_p;
    memset(&bad_p, 0, sizeof(bad_p));
    bad_p.uid = PC_KSU_UID_SELF;
    assert(pc_ksu_profile_validate(&bad_p) != 0);
    assert(pc_ksu_policy_upsert(&rt, &bad_p) != 0);
    memset(&bad_p, 0, sizeof(bad_p));
    bad_p.uid = 2001u;
    bad_p.flags = 0xFFFFFFFFu;
    assert(pc_ksu_profile_validate(&bad_p) != 0);
    memset(&bad_p, 0, sizeof(bad_p));
    bad_p.uid = 2001u;
    memset(bad_p.package_name, 'a', sizeof(bad_p.package_name)); /* 无终止符 */
    assert(pc_ksu_profile_validate(&bad_p) != 0);
    memset(&bad_p, 0, sizeof(bad_p));
    bad_p.uid = 2001u;
    memset(bad_p.selinux_domain, 'b', sizeof(bad_p.selinux_domain)); /* 无终止符 */
    assert(pc_ksu_profile_validate(&bad_p) != 0);
    const char *bad_names[] = { "a b", "a,b", "a\nb", "a$b" };
    for (size_t i = 0u; i < sizeof(bad_names) / sizeof(bad_names[0]); i++) {
        memset(&bad_p, 0, sizeof(bad_p));
        bad_p.uid = 2001u;
        memcpy(bad_p.package_name, bad_names[i], strlen(bad_names[i]) + 1u);
        assert(pc_ksu_profile_validate(&bad_p) != 0);
    }
    assert(pc_ksu_policy_upsert(0, &full_upd) != 0);
    assert(pc_ksu_policy_upsert(&rt, 0) != 0);
    pc_ksu_policy_t corrupt_cnt;
    memset(&corrupt_cnt, 0, sizeof(corrupt_cnt));
    corrupt_cnt.count = PC_KSU_MAX_PROFILES + 1u;
    assert(pc_ksu_policy_upsert(&corrupt_cnt, &full_upd) != 0);

    /* 6. strict 模式与行解析边界拒收 */
    pc_ksu_profile_t parsed;
    char long_pkg[200];
    memset(long_pkg, 'p', sizeof(long_pkg));
    long_pkg[128] = '\0';
    char long_dom[100];
    memset(long_dom, 'd', sizeof(long_dom));
    long_dom[64] = '\0';
    char line_long_pkg[260], line_long_dom[200];
    snprintf(line_long_pkg, sizeof(line_long_pkg), "2002,1,0,0,0x0,%s,u:r:s:s0", long_pkg);
    snprintf(line_long_dom, sizeof(line_long_dom), "2002,1,0,0,0x0,com.a,%s", long_dom);
    assert(pc_ksu_parse_profile_line(line_long_pkg, strlen(line_long_pkg), &parsed) != 0);
    assert(pc_ksu_parse_profile_line(line_long_dom, strlen(line_long_dom), &parsed) != 0);
    const char *bad_lines[] = {
        "4294967296,1,0,0,0x0,com.a,u:r:s:s0",
        "4294967295,1,0,0,0x0,com.a,u:r:s:s0",
        "2002,1,0,0,0x10000000000000000,com.a,u:r:s:s0"
    };
    for (size_t i = 0u; i < sizeof(bad_lines) / sizeof(bad_lines[0]); i++) {
        assert(pc_ksu_parse_profile_line(bad_lines[i], strlen(bad_lines[i]), &parsed) != 0);
    }

    const char *bad_cases[] = {
        "legacy_prctl=1\r\n",
        "legacy_prctl=2\n",
        "unknown=1\n",
        "profile=2000,4,0,0,0x0,com.a,u:r:s:s0\n",
        "profile=2000,1,0,0,0x0,com.a b,u:r:s:s0\n",
        "profile=2000,1,0,0,0xZZ,com.a,u:r:s:s0\n",
        "profile=2000,1,0,0,0x0,com.a\n",
        "profile=2000,1,0,0,0x0,com.a,bad$dom\n"
    };
    for (size_t i = 0u; i < sizeof(bad_cases) / sizeof(bad_cases[0]); i++) {
        assert(pc_ksu_parse_policy_text(bad_cases[i], strlen(bad_cases[i]), &pol, 1) != 0);
    }

    printf("ksu_test PASS\n");
    return 0;
}
