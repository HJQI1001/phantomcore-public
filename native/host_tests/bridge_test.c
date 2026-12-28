/* PhantomCore Phase 4 (M4-2b): 通知代理限流、活跃上限与受控 Intent 白名单宿主单测 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "pc/pc_hw.h"

static void test_notify_post_helper(pc_bridge_notif_limiter_t *lim, uint32_t sid,
                                    uint32_t nid, uint64_t now_ns, int expect_rc) {
    int slot = -1;
    int rc = pc_bridge_notif_try_post(lim, sid, nid, now_ns, &slot);
    assert(rc == expect_rc);
    if (rc != PC_HW_OK) assert(slot == -1);
}

int main(void) {
    /* 1. 自然对齐 ABI 校验 */
    assert(sizeof(pc_bridge_notify_t) == 16);
    assert(sizeof(pc_bridge_intent_t) == 16);
    assert(sizeof(pc_bridge_reply_t) == 16);
    assert(PC_BRIDGE_MAX_NOTIFY_RATE == 5u);
    assert(PC_BRIDGE_MAX_ACTIVE_NOTIF == 16u);

    /* 2. 通知校验正负例 */
    const char *title = "融合会话消息";
    const char *body = "收到一条新消息\n点击回唤";
    uint8_t nbuf[700];
    uint16_t tl = (uint16_t)strlen(title);
    uint16_t bl = (uint16_t)strlen(body);
    memcpy(nbuf, title, tl);
    memcpy(nbuf + tl, body, bl);

    pc_bridge_notify_t n = { 1u, 10u, tl, bl, 0u };
    assert(pc_bridge_validate_notify(&n, nbuf, (uint32_t)(16u + tl + bl), 0) == PC_HW_OK);

    n.flags = 1u;
    assert(pc_bridge_validate_notify(&n, nbuf, (uint32_t)(16u + tl + bl), 0) == PC_HW_E_PROTO);
    n.flags = 0u;
    n.session_id = 5u;
    assert(pc_bridge_validate_notify(&n, nbuf, (uint32_t)(16u + tl + bl), 0) == PC_HW_E_PROTO);
    n.session_id = 1u;
    n.title_len = 0u;
    assert(pc_bridge_validate_notify(&n, nbuf, (uint32_t)(16u + bl), 0) == PC_HW_E_PROTO);
    n.title_len = PC_BRIDGE_MAX_TITLE_BYTES + 1u;
    assert(pc_bridge_validate_notify(&n, nbuf, (uint32_t)(16u + n.title_len + bl), 0) == PC_HW_E_SIZE);

    /* 标题含换行控制字符必须拒绝 */
    const uint8_t bad_title[] = { 'h', 'i', '\n', 'x' };
    n.title_len = 4u;
    n.body_len = 0u;
    assert(pc_bridge_validate_notify(&n, bad_title, 20u, 0) == PC_HW_E_PROTO);

    /* 取消通知必须零长度 */
    pc_bridge_notify_t c = { 1u, 10u, 0u, 0u, 0u };
    assert(pc_bridge_validate_notify(&c, NULL, 16u, 1) == PC_HW_OK);
    c.title_len = 1u;
    assert(pc_bridge_validate_notify(&c, bad_title, 17u, 1) == PC_HW_E_PROTO);

    /* 3. 速率限制（<=5/s）与活跃上限（<=16） */
    pc_bridge_notif_limiter_t lim;
    pc_bridge_notif_limiter_init(&lim);
    uint64_t t0 = 1000000000ull;
    for (uint32_t i = 1u; i <= 5u; i++) {
        test_notify_post_helper(&lim, 1u, i, t0 + i * 10000000ull, PC_HW_OK);
    }
    /* 第 6 条同秒内必被限流 */
    test_notify_post_helper(&lim, 1u, 6u, t0 + 100000000ull, PC_HW_E_LIMIT);

    /* 跨时间窗补满至 16 条活跃通知 */
    uint64_t t = t0 + 1050000000ull;
    for (uint32_t i = 6u; i <= 16u; i++) {
        if ((i - 6u) % 5u == 0u && i > 6u) t += 1050000000ull;
        test_notify_post_helper(&lim, 1u, i, t, PC_HW_OK);
    }
    /* 第 17 个不同 ID 即使跨窗口也必超活跃上限 */
    t += 1050000000ull;
    test_notify_post_helper(&lim, 1u, 17u, t, PC_HW_E_LIMIT);
    /* 更新既有活跃 ID 不占用新槽位 */
    test_notify_post_helper(&lim, 1u, 1u, t, PC_HW_OK);
    /* 取消 1 个活跃 ID 后即可插入第 17 号 */
    assert(pc_bridge_notif_cancel(&lim, 1u, 2u) == 0);
    test_notify_post_helper(&lim, 1u, 17u, t, PC_HW_OK);

    /* 4. OPEN_URI 白名单正负例 */
    assert(pc_bridge_validate_open_uri((const uint8_t *)"https://example.com/docs", 24u) == PC_HW_OK);
    assert(pc_bridge_validate_open_uri((const uint8_t *)"HTTPS://EXAMPLE.ORG/a", 21u) == PC_HW_OK);
    assert(pc_bridge_validate_open_uri((const uint8_t *)"mailto:dev@example.com", 22u) == PC_HW_OK);
    assert(pc_bridge_validate_open_uri((const uint8_t *)"geo:31.2304,121.4737", 20u) == PC_HW_OK);
    assert(pc_bridge_validate_open_uri((const uint8_t *)"geo:-33.86,151.20", 17u) == PC_HW_OK);

    assert(pc_bridge_validate_open_uri((const uint8_t *)"http://example.com", 18u) == PC_HW_E_PROTO);
    assert(pc_bridge_validate_open_uri((const uint8_t *)"file:///etc/hosts", 17u) == PC_HW_E_PROTO);
    assert(pc_bridge_validate_open_uri((const uint8_t *)"intent://scan/#Intent;end", 25u) == PC_HW_E_PROTO);
    assert(pc_bridge_validate_open_uri((const uint8_t *)"content://com.android.contacts/data", 35u) == PC_HW_E_PROTO);
    assert(pc_bridge_validate_open_uri((const uint8_t *)"javascript:alert(1)", 19u) == PC_HW_E_PROTO);
    assert(pc_bridge_validate_open_uri((const uint8_t *)"https://example.com/#Intent;component=a/b;end", 45u) == PC_HW_E_PROTO);
    assert(pc_bridge_validate_open_uri((const uint8_t *)"https://example.com/?component=foo", 34u) == PC_HW_E_PROTO);
    assert(pc_bridge_validate_open_uri((const uint8_t *)"https://example.com/a b", 23u) == PC_HW_E_PROTO);
    assert(pc_bridge_validate_open_uri((const uint8_t *)"https://", 8u) == PC_HW_E_PROTO);
    assert(pc_bridge_validate_open_uri((const uint8_t *)"mailto:invalid", 14u) == PC_HW_E_PROTO);

    /* 5. SHARE_FILE 路径穿越与 MIME 校验 */
    assert(pc_bridge_validate_share_path((const uint8_t *)"/data/local/tmp/demo.txt", 24u) == PC_HW_OK);
    assert(pc_bridge_validate_share_path((const uint8_t *)"/data/local/tmp/../../etc/hosts", 31u) == PC_HW_E_PROTO);
    assert(pc_bridge_validate_share_path((const uint8_t *)"/system/build.prop", 18u) == PC_HW_E_PROTO);
    assert(pc_bridge_validate_share_path((const uint8_t *)"file:///data/local/tmp/a", 24u) == PC_HW_E_PROTO);
    assert(pc_bridge_validate_share_path((const uint8_t *)"/data/local/tmp/", 16u) == PC_HW_E_PROTO);

    assert(pc_bridge_validate_mime((const uint8_t *)"text/plain", 10u) == PC_HW_OK);
    assert(pc_bridge_validate_mime((const uint8_t *)"application/json", 16u) == PC_HW_OK);
    assert(pc_bridge_validate_mime((const uint8_t *)"text plain", 10u) == PC_HW_E_PROTO);
    assert(pc_bridge_validate_mime((const uint8_t *)"a/b/c", 5u) == PC_HW_E_PROTO);
    assert(pc_bridge_validate_mime((const uint8_t *)"text/", 5u) == PC_HW_E_PROTO);

    printf("bridge_test: ALL PASS\n");
    return 0;
}
