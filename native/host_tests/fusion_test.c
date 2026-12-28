/* PhantomCore Phase 4 (M4-1a): 融合会话注册表 ABI、CRUD 与单一前台租约宿主单测 */
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "pc/pc_fusion.h"

int main(void) {
    /* 1. 自然对齐 ABI 校验 */
    assert(sizeof(pc_fusion_session_t) == 96);
    assert(PC_FUSION_MAX_SESSIONS == 4u);

    /* 2. vuid 与 UTF-8 标签校验 */
    assert(pc_fusion_vuid_valid(2000u) == 1);
    assert(pc_fusion_vuid_valid(10000u) == 1);
    assert(pc_fusion_vuid_valid(199999u) == 1);
    assert(pc_fusion_vuid_valid(0u) == 0);
    assert(pc_fusion_vuid_valid(1000u) == 0);
    assert(pc_fusion_vuid_valid(2001u) == 0);
    assert(pc_fusion_vuid_valid(9999u) == 0);
    assert(pc_fusion_vuid_valid(200000u) == 0);

    assert(pc_fusion_label_valid("app-1") == 1);
    assert(pc_fusion_label_valid("融合应用一") == 1);
    assert(pc_fusion_label_valid("Chat_😀") == 1);
    assert(pc_fusion_label_valid(NULL) == 0);
    assert(pc_fusion_label_valid("") == 0);
    assert(pc_fusion_label_valid("bad\nline") == 0);
    assert(pc_fusion_label_valid("bad\"quote") == 0);
    assert(pc_fusion_label_valid("bad\\slash") == 0);
    /* 非法 UTF-8 序列：孤立续字节、过长编码、代理项与超界码点 */
    assert(pc_fusion_label_valid("\x80\x81") == 0);
    assert(pc_fusion_label_valid("\xC0\xAF") == 0);
    assert(pc_fusion_label_valid("\xED\xA0\x80") == 0);
    assert(pc_fusion_label_valid("\xF4\x90\x80\x80") == 0);
    char long_lbl[65];
    memset(long_lbl, 'a', 64);
    long_lbl[64] = '\0';
    assert(pc_fusion_label_valid(long_lbl) == 0);

    /* 3. 初始化与 4 槽位 CRUD（含中文 UTF-8 标签） */
    pc_fusion_registry_t reg;
    pc_fusion_reg_init(&reg);
    assert(pc_fusion_reg_check_invariants(&reg) == 0);
    assert(reg.count == 0u && reg.active_session_id == 0u);

    uint32_t id1 = 0u, id2 = 0u, id3 = 0u, id4 = 0u, id5 = 0u;
    assert(pc_fusion_reg_create(&reg, 10001u, 101, PC_FUSION_FLAG_STEALTH_BG, "主会话", &id1) == 0);
    assert(id1 == 1u && reg.count == 1u && reg.active_session_id == 1u);
    assert(reg.slots[0].state == PC_FUSION_FOREGROUND);
    assert(strcmp(pc_fusion_sink_name(reg.slots[0].state), "DISPLAY") == 0);
    assert(reg.slots[0].reported_display_id == 0u);
    assert(pc_fusion_reg_check_invariants(&reg) == 0);

    assert(pc_fusion_reg_create(&reg, 10002u, 102, PC_FUSION_FLAG_PINNED, "app-two", &id2) == 0);
    assert(pc_fusion_reg_create(&reg, 10003u, 103, 0u, "app-three", &id3) == 0);
    assert(pc_fusion_reg_create(&reg, 10004u, 104, 3u, "app-four", &id4) == 0);
    assert(id2 == 2u && id3 == 3u && id4 == 4u && reg.count == 4u);
    assert(reg.slots[1].state == PC_FUSION_BACKGROUND);
    assert(strcmp(pc_fusion_sink_name(reg.slots[1].state), "OFFSCREEN") == 0);
    assert(pc_fusion_reg_check_invariants(&reg) == 0);

    /* 4. 越界负例：第 5 个会话必拒 -ENOSPC */
    assert(pc_fusion_reg_create(&reg, 10005u, 105, 0u, "overflow", &id5) == -ENOSPC);
    assert(reg.reject_cap == 1u);
    assert(pc_fusion_reg_check_invariants(&reg) == 0);

    /* 非法参数负例 */
    assert(pc_fusion_reg_create(&reg, 0u, 0, 0u, "bad", NULL) == -EINVAL);
    assert(pc_fusion_reg_create(&reg, 1000u, 0, 0u, "bad", NULL) == -EINVAL);
    assert(pc_fusion_reg_create(&reg, 200000u, 0, 0u, "bad", NULL) == -EINVAL);
    assert(pc_fusion_reg_create(&reg, 10001u, 0, 4u, "bad", NULL) == -EINVAL);
    assert(pc_fusion_reg_create(&reg, 10001u, 0, 0u, "bad\"lbl", NULL) == -EINVAL);
    assert(reg.reject_invalid == 5u);

    /* 5. 单一前台租约切换：focus / background / freeze / resume / update */
    uint64_t gen_before = reg.lease_gen;
    assert(pc_fusion_reg_focus(&reg, 2u) == 0);
    assert(reg.active_session_id == 2u && reg.lease_gen == gen_before + 1u);
    assert(reg.slots[0].state == PC_FUSION_BACKGROUND);
    assert(reg.slots[1].state == PC_FUSION_FOREGROUND);
    assert(pc_fusion_reg_check_invariants(&reg) == 0);

    /* 冻结当前前台会话应自动释放租约 */
    assert(pc_fusion_reg_set_frozen(&reg, 2u, 1) == 0);
    assert(reg.active_session_id == 0u && reg.slots[1].state == PC_FUSION_FROZEN);
    assert(pc_fusion_reg_check_invariants(&reg) == 0);

    /* 唤醒回到后台，不抢占前台 */
    assert(pc_fusion_reg_set_frozen(&reg, 2u, 0) == 0);
    assert(reg.active_session_id == 0u && reg.slots[1].state == PC_FUSION_BACKGROUND);
    assert(pc_fusion_reg_check_invariants(&reg) == 0);

    assert(pc_fusion_reg_focus(&reg, 3u) == 0);
    assert(pc_fusion_reg_background(&reg, 3u) == 0);
    assert(reg.active_session_id == 0u && reg.slots[2].state == PC_FUSION_BACKGROUND);
    assert(pc_fusion_reg_check_invariants(&reg) == 0);

    assert(pc_fusion_reg_update(&reg, 1u, 1, 999, 1, 2u, "更新后") == 0);
    assert(reg.slots[0].host_task_id == 999 && reg.slots[0].flags == 2u);
    assert(strcmp(reg.slots[0].label, "更新后") == 0);
    assert(reg.slots[0].reported_display_id == 0u);
    assert(pc_fusion_reg_update(&reg, 1u, 0, 0, 1, 8u, NULL) == -EINVAL);
    assert(pc_fusion_reg_update(&reg, 9u, 0, 0, 0, 0u, "x") == -ENOENT);

    /* 6. 销毁与槽位复用 */
    assert(pc_fusion_reg_destroy(&reg, 1u) == 0);
    assert(reg.count == 3u && pc_fusion_reg_check_invariants(&reg) == 0);
    assert(pc_fusion_reg_destroy(&reg, 1u) == -ENOENT);
    assert(pc_fusion_reg_create(&reg, 10010u, 201, 0u, "reused", &id1) == 0);
    assert(id1 == 1u && reg.count == 4u && reg.active_session_id == 1u);
    assert(pc_fusion_reg_check_invariants(&reg) == 0);

    pc_fusion_reg_clear(&reg);
    assert(reg.count == 0u && reg.active_session_id == 0u);
    assert(pc_fusion_reg_check_invariants(&reg) == 0);

    printf("fusion_test: ALL PASS\n");
    return 0;
}
