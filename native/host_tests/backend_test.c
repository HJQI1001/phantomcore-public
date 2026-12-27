/* PhantomCore M3-0b 宿主单测：验证 pc_backend_select 准入矩阵与虚表生命周期分派 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pc/pc_backend.h"

/* 本地测试上下文，用于核验虚表调用顺序与状态转换 */
struct pc_backend_ctx {
    int state;
    int calls;
    int last_mode;
    uint32_t last_timeout_ms;
};

static int test_init(pc_backend_ctx_t **out, const char *instance_dir, const pc_host_caps_t *caps) {
    (void)instance_dir;
    (void)caps;
    pc_backend_ctx_t *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) return -1;
    ctx->state = 1;
    ctx->calls = 1;
    *out = ctx;
    return 0;
}

static int test_start(pc_backend_ctx_t *ctx, int boot_mode) {
    if (!ctx || ctx->state != 1) return -1;
    ctx->state = 2;
    ctx->last_mode = boot_mode;
    ctx->calls++;
    return 0;
}

static int test_pause(pc_backend_ctx_t *ctx) {
    if (!ctx || ctx->state != 2) return -1;
    ctx->state = 3;
    ctx->calls++;
    return 0;
}

static int test_resume(pc_backend_ctx_t *ctx) {
    if (!ctx || ctx->state != 3) return -1;
    ctx->state = 2;
    ctx->calls++;
    return 0;
}

static int test_stop(pc_backend_ctx_t *ctx, uint32_t timeout_ms) {
    if (!ctx || ctx->state < 2) return -1;
    ctx->state = 4;
    ctx->last_timeout_ms = timeout_ms;
    ctx->calls++;
    return 0;
}

static void test_destroy(pc_backend_ctx_t *ctx) {
    free(ctx);
}

static const pc_backend_ops_t g_test_ops = {
    .kind = PC_BACKEND_ULX_C17,
    .init = test_init,
    .start_guest = test_start,
    .pause_guest = test_pause,
    .resume_guest = test_resume,
    .stop_guest = test_stop,
    .destroy = test_destroy,
};

int main(void) {
    /* 1. 名称解析与可读名称 */
    assert(pc_backend_parse_name(NULL) == PC_BACKEND_ULX_C17);
    assert(pc_backend_parse_name("") == PC_BACKEND_ULX_C17);
    assert(pc_backend_parse_name("ulx") == PC_BACKEND_ULX_C17);
    assert(pc_backend_parse_name("unknown") == PC_BACKEND_ULX_C17);
    assert(pc_backend_parse_name("gvisor") == PC_BACKEND_GVISOR_SYSTRAP);
    assert(pc_backend_parse_name("gvisor_systrap") == PC_BACKEND_GVISOR_SYSTRAP);
    assert(strcmp(pc_backend_kind_name(PC_BACKEND_ULX_C17), "ulx") == 0);
    assert(strcmp(pc_backend_kind_name(PC_BACKEND_GVISOR_SYSTRAP), "gvisor") == 0);
    assert(strcmp(pc_backend_reason_name(PC_BACKEND_REASON_FALLBACK_PAGE), "fallback_page_size") == 0);

    /* 2. 准入矩阵：4KB / 16KB / 高危怪癖 / 缺产物 / 未授权 / 空快照 */
    pc_host_caps_t c4k;
    memset(&c4k, 0, sizeof c4k);
    c4k.host_page_size = 4096u; /* PC_ALLOW: 单测构造 4KB 页能力快照 */

    pc_host_caps_t c16k = c4k;
    c16k.host_page_size = 16384u;

    pc_host_caps_t cquirk = c4k;
    cquirk.quirk_blocked_aggressive = 1u;

    pc_backend_decision_t d;
    d = pc_backend_select(PC_BACKEND_ULX_C17, &c4k, 1, 1);
    assert(d.selected == PC_BACKEND_ULX_C17 && d.reason == PC_BACKEND_REASON_DEFAULT_ULX);

    d = pc_backend_select(PC_BACKEND_GVISOR_SYSTRAP, &c4k, 1, 1);
    assert(d.selected == PC_BACKEND_GVISOR_SYSTRAP && d.reason == PC_BACKEND_REASON_GVISOR_SELECTED);

    d = pc_backend_select(PC_BACKEND_GVISOR_SYSTRAP, &c16k, 1, 1);
    assert(d.selected == PC_BACKEND_ULX_C17 && d.reason == PC_BACKEND_REASON_FALLBACK_PAGE);

    d = pc_backend_select(PC_BACKEND_GVISOR_SYSTRAP, &cquirk, 1, 1);
    assert(d.selected == PC_BACKEND_ULX_C17 && d.reason == PC_BACKEND_REASON_FALLBACK_QUIRK);

    d = pc_backend_select(PC_BACKEND_GVISOR_SYSTRAP, &c4k, 0, 1);
    assert(d.selected == PC_BACKEND_ULX_C17 && d.reason == PC_BACKEND_REASON_FALLBACK_MISSING);

    d = pc_backend_select(PC_BACKEND_GVISOR_SYSTRAP, &c4k, 1, 0);
    assert(d.selected == PC_BACKEND_ULX_C17 && d.reason == PC_BACKEND_REASON_FALLBACK_UNAUTH);

    d = pc_backend_select(PC_BACKEND_GVISOR_SYSTRAP, NULL, 1, 1);
    assert(d.selected == PC_BACKEND_ULX_C17 && d.reason == PC_BACKEND_REASON_FALLBACK_PAGE);

    /* 3. 虚表生命周期分派 */
    pc_backend_ctx_t *ctx = NULL;
    assert(g_test_ops.init(&ctx, "/tmp", &c4k) == 0 && ctx != NULL);
    assert(g_test_ops.start_guest(ctx, PC_BACKEND_BOOT_SELFTEST) == 0);
    assert(ctx->last_mode == PC_BACKEND_BOOT_SELFTEST);
    assert(g_test_ops.pause_guest(ctx) == 0 && ctx->state == 3);
    assert(g_test_ops.resume_guest(ctx) == 0 && ctx->state == 2);
    assert(g_test_ops.stop_guest(ctx, 500u) == 0 && ctx->last_timeout_ms == 500u);
    assert(ctx->calls == 5);
    g_test_ops.destroy(ctx);

    printf("backend_test PASS\n");
    return 0;
}
