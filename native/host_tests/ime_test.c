/* PhantomCore Phase 4 (M4-2a): 中文输入法桥接协议 ABI、UTF-8 校验与边界负例宿主单测 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "pc/pc_hw.h"

int main(void) {
    /* 1. 自然对齐 ABI 与消息上限校验 */
    assert(sizeof(pc_ime_open_t) == 8);
    assert(sizeof(pc_ime_event_t) == 24);
    assert(sizeof(pc_ime_ack_t) == 16);
    assert(PC_HW_MAX_MSG >= sizeof(pc_ime_event_t) + PC_IME_MAX_TEXT_BYTES);

    /* 2. UTF-8 合法正例（ASCII、中文、Emoji、恰好 PC_IME_MAX_TEXT_BYTES 边界） */
    const uint8_t *zh = (const uint8_t *)"你好世界😀";
    uint32_t zh_len = (uint32_t)strlen((const char *)zh);
    assert(pc_ime_validate_utf8((const uint8_t *)"nihao", 5u) == PC_HW_OK);
    assert(pc_ime_validate_utf8(zh, zh_len) == PC_HW_OK);
    assert(pc_ime_validate_utf8(NULL, 0u) == PC_HW_OK);

    uint8_t max_buf[PC_IME_MAX_TEXT_BYTES];
    memset(max_buf, 'x', sizeof max_buf);
    assert(pc_ime_validate_utf8(max_buf, PC_IME_MAX_TEXT_BYTES) == PC_HW_OK);

    /* 3. UTF-8 非法负例（超长、NUL、孤立续字节、过长编码、代理项、超 U+10FFFF、截断） */
    assert(pc_ime_validate_utf8(max_buf, PC_IME_MAX_TEXT_BYTES + 1u) == PC_HW_E_SIZE);
    const uint8_t nul_buf[] = { 'a', 'b', 0x00u, 'c' };
    assert(pc_ime_validate_utf8(nul_buf, 4u) == PC_HW_E_PROTO);
    const uint8_t bad_cont[] = { 0xFFu, 0xFEu };
    assert(pc_ime_validate_utf8(bad_cont, 2u) == PC_HW_E_PROTO);
    const uint8_t overlong2[] = { 0xC0u, 0xAFu };
    assert(pc_ime_validate_utf8(overlong2, 2u) == PC_HW_E_PROTO);
    const uint8_t overlong3[] = { 0xE0u, 0x80u, 0xAFu };
    assert(pc_ime_validate_utf8(overlong3, 3u) == PC_HW_E_PROTO);
    const uint8_t surrogate[] = { 0xEDu, 0xA0u, 0x80u };
    assert(pc_ime_validate_utf8(surrogate, 3u) == PC_HW_E_PROTO);
    const uint8_t over_max[] = { 0xF4u, 0x90u, 0x80u, 0x80u };
    assert(pc_ime_validate_utf8(over_max, 4u) == PC_HW_E_PROTO);
    const uint8_t trunc3[] = { 0xE4u, 0xBDu };
    assert(pc_ime_validate_utf8(trunc3, 2u) == PC_HW_E_PROTO);
    const uint8_t trunc4[] = { 0xF0u, 0x9Fu, 0x98u };
    assert(pc_ime_validate_utf8(trunc4, 3u) == PC_HW_E_PROTO);

    /* 4. 全部 5 类操作正例 */
    pc_ime_event_t ev;
    memset(&ev, 0, sizeof ev);
    ev.session_id = 1u;
    ev.op = PC_IME_OP_COMPOSING;
    ev.sel_start = 1;
    ev.sel_end = 1;
    ev.text_len = 5u;
    assert(pc_ime_validate_event(&ev, (const uint8_t *)"nihao", 24u + 5u) == PC_HW_OK);

    ev.op = PC_IME_OP_COMMIT;
    ev.text_len = zh_len;
    assert(pc_ime_validate_event(&ev, zh, 24u + zh_len) == PC_HW_OK);

    ev.op = PC_IME_OP_COMMIT;
    ev.text_len = PC_IME_MAX_TEXT_BYTES;
    assert(pc_ime_validate_event(&ev, max_buf, 24u + PC_IME_MAX_TEXT_BYTES) == PC_HW_OK);

    ev.op = PC_IME_OP_DELETE;
    ev.sel_start = 1;
    ev.sel_end = 0;
    ev.text_len = 0u;
    assert(pc_ime_validate_event(&ev, NULL, 24u) == PC_HW_OK);

    ev.op = PC_IME_OP_SELECTION;
    ev.sel_start = 2;
    ev.sel_end = 4;
    ev.text_len = 0u;
    assert(pc_ime_validate_event(&ev, NULL, 24u) == PC_HW_OK);

    ev.op = PC_IME_OP_ACTION;
    ev.sel_start = 0;
    ev.sel_end = 0;
    ev.action_id = 4u;
    ev.text_len = 0u;
    assert(pc_ime_validate_event(&ev, NULL, 24u) == PC_HW_OK);

    /* 5. 异常事件负例 */
    assert(pc_ime_validate_event(NULL, NULL, 0u) == PC_HW_E_PROTO);

    memset(&ev, 0, sizeof ev);
    ev.op = PC_IME_OP_COMMIT;
    ev.flags = 1u;
    assert(pc_ime_validate_event(&ev, NULL, 24u) == PC_HW_E_PROTO);

    ev.flags = 0u;
    ev.op = 99u;
    assert(pc_ime_validate_event(&ev, NULL, 24u) == PC_HW_E_UNSUPPORTED);

    ev.op = PC_IME_OP_COMMIT;
    ev.text_len = PC_IME_MAX_TEXT_BYTES + 1u;
    assert(pc_ime_validate_event(&ev, max_buf, 24u + PC_IME_MAX_TEXT_BYTES + 1u) == PC_HW_E_SIZE);

    ev.text_len = 5u;
    assert(pc_ime_validate_event(&ev, (const uint8_t *)"nihao", 24u + 4u) == PC_HW_E_SIZE);

    ev.op = PC_IME_OP_DELETE;
    ev.sel_start = -1;
    ev.sel_end = 0;
    ev.text_len = 0u;
    assert(pc_ime_validate_event(&ev, NULL, 24u) == PC_HW_E_PROTO);

    ev.op = PC_IME_OP_SELECTION;
    ev.sel_start = 0;
    ev.sel_end = 1;
    ev.text_len = 2u;
    assert(pc_ime_validate_event(&ev, (const uint8_t *)"ab", 24u + 2u) == PC_HW_E_PROTO);

    printf("ime_test: ALL PASS\n");
    return 0;
}
