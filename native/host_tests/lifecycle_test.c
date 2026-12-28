/* PhantomCore Phase 4 (M4-0b): 生命周期冻结协议与解析逻辑宿主单测 */
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "pc/pc_lifecycle.h"

int main(void) {
    /* 1. 自然对齐 ABI 校验 */
    assert(sizeof(pc_freeze_req_t) == 24);
    assert(sizeof(pc_lifecycle_state_t) == 32);

    /* 2. 核心守护豁免清单校验 */
    assert(pc_lifecycle_is_protected_exe(1, "/data/local/tmp/pc_freeze_test") == 1);
    assert(pc_lifecycle_is_protected_exe(0, "/data/local/tmp/pc_freeze_test") == 1);
    assert(pc_lifecycle_is_protected_exe(-1, "/data/local/tmp/pc_freeze_test") == 1);
    assert(pc_lifecycle_is_protected_exe(2, NULL) == 1);
    assert(pc_lifecycle_is_protected_exe(2, "") == 1);
    assert(pc_lifecycle_is_protected_exe(2, "/data/local/tmp/guest_init") == 1);
    assert(pc_lifecycle_is_protected_exe(3, "/system/bin/servicemanager") == 1);
    assert(pc_lifecycle_is_protected_exe(4, "/data/local/tmp/pc_testservice") == 1);
    assert(pc_lifecycle_is_protected_exe(5, "/data/local/tmp/pc_codecd") == 1);
    assert(pc_lifecycle_is_protected_exe(6, "/apex/bin/binderd") == 1);
    assert(pc_lifecycle_is_protected_exe(7, "/data/app/libphantom_binderd.so") == 1);
    assert(pc_lifecycle_is_protected_exe(8, "/data/app/libphantom_init.so") == 1);
    assert(pc_lifecycle_is_protected_exe(9, "/system/bin/sh") == 1);
    assert(pc_lifecycle_is_protected_exe(10, "/system/bin/mksh") == 1);
    assert(pc_lifecycle_is_protected_exe(11, "/data/local/tmp/pc_freeze_test") == 0);
    assert(pc_lifecycle_is_protected_exe(12, "/data/local/tmp/pc_gfxdemo") == 0);
    assert(pc_lifecycle_is_protected_exe(13, "/system/bin/sh_helper") == 0);

    /* 3. /proc/<pid>/stat 解析（含 comm 内含空格与括号） */
    char st = 0;
    uint64_t ticks = 0u, start = 0u;
    const char *line_ok =
        "1234 (my (weird) proc) R 1 1234 1234 0 -1 4194304 100 0 0 0 42 58 0 0 20 0 1 0 987654321 409600 10";
    assert(pc_lifecycle_parse_proc_stat(line_ok, &st, &ticks, &start) == 0);
    assert(st == 'R');
    assert(ticks == 100u);
    assert(start == 987654321u);

    const char *line_stopped =
        "5678 (pc_freeze_test) T 100 5678 100 0 -1 0 10 0 0 0 15 5 0 0 20 0 1 0 123456 0 0";
    assert(pc_lifecycle_parse_proc_stat(line_stopped, &st, &ticks, &start) == 0);
    assert(st == 'T');
    assert(ticks == 20u);
    assert(start == 123456u);

    /* 畸形与截断输入必须拒绝 */
    assert(pc_lifecycle_parse_proc_stat(NULL, &st, &ticks, &start) != 0);
    assert(pc_lifecycle_parse_proc_stat("1234 no_parens R 1 2 3", &st, &ticks, &start) != 0);
    assert(pc_lifecycle_parse_proc_stat("1234 (short) R 1 2", &st, &ticks, &start) != 0);
    assert(pc_lifecycle_parse_proc_stat("1234 (badnum) R 1 2 3 4 5 6 7 8 9 10 x 1 0 0 20 0 1 0 55",
                                        &st, &ticks, &start) != 0);
    assert(pc_lifecycle_parse_proc_stat("1234 (badst) R 1 2 3 4 5 6 7 8 9 10 1 2 0 0 20 0 1 0 99z",
                                        &st, &ticks, &start) != 0);
    assert(pc_lifecycle_parse_proc_stat("1234 (overflow) R 1 2 3 4 5 6 7 8 9 10 1 2 0 0 20 0 1 0 99999999999999999999999999",
                                        &st, &ticks, &start) != 0);

    /* 4. 冻结请求校验 */
    pc_freeze_req_t req;
    memset(&req, 0, sizeof req);
    assert(pc_lifecycle_validate_freeze_req(NULL) == -EINVAL);

    req.action = PC_FREEZE_SWEEP;
    assert(pc_lifecycle_validate_freeze_req(&req) == 0);

    req.flags = 1u;
    assert(pc_lifecycle_validate_freeze_req(&req) == -EINVAL);
    req.flags = 0u;

    req.action = PC_FREEZE_STOP;
    req.vpid = 12;
    req.host_starttime = 0u;
    assert(pc_lifecycle_validate_freeze_req(&req) == -EINVAL);
    req.host_starttime = 555u;
    assert(pc_lifecycle_validate_freeze_req(&req) == 0);

    req.idle_timeout_ms = 4999u;
    assert(pc_lifecycle_validate_freeze_req(&req) == -EINVAL);
    req.idle_timeout_ms = 300001u;
    assert(pc_lifecycle_validate_freeze_req(&req) == -EINVAL);
    req.idle_timeout_ms = 5000u;
    assert(pc_lifecycle_validate_freeze_req(&req) == 0);
    req.idle_timeout_ms = 300000u;
    assert(pc_lifecycle_validate_freeze_req(&req) == 0);

    req.action = 99u;
    assert(pc_lifecycle_validate_freeze_req(&req) == -EINVAL);

    /* 5. RESUME 校验（允许 starttime=0 由服务端按实时表核验，但要求 vpid > 0） */
    memset(&req, 0, sizeof req);
    req.action = PC_FREEZE_RESUME;
    assert(pc_lifecycle_validate_freeze_req(&req) == -EINVAL);
    req.vpid = 12;
    assert(pc_lifecycle_validate_freeze_req(&req) == 0);

    /* 6. 超时裁剪与自动冻结策略 */
    assert(pc_lifecycle_clamp_idle_ms(0u) == 30000u);
    assert(pc_lifecycle_clamp_idle_ms(100u) == 5000u);
    assert(pc_lifecycle_clamp_idle_ms(30000u) == 30000u);
    assert(pc_lifecycle_clamp_idle_ms(999999u) == 300000u);

    assert(pc_lifecycle_should_auto_freeze(1, 0, 0, 0, 30000u, 30000u) == 1);
    assert(pc_lifecycle_should_auto_freeze(1, 0, 0, 0, 29999u, 30000u) == 0);
    assert(pc_lifecycle_should_auto_freeze(0, 0, 0, 0, 60000u, 5000u) == 0);
    assert(pc_lifecycle_should_auto_freeze(1, 1, 0, 0, 60000u, 5000u) == 0);
    assert(pc_lifecycle_should_auto_freeze(1, 0, 1, 0, 60000u, 5000u) == 0);
    assert(pc_lifecycle_should_auto_freeze(1, 0, 0, 1, 60000u, 5000u) == 0);

    printf("lifecycle_test: ALL PASS\n");
    return 0;
}
