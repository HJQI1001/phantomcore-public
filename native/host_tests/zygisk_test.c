/* PhantomCore M3-1c 宿主单测：验证 pc_zygisk.h API v4 ABI、版本校验、回调顺序与选项标志 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "pc/pc_zygisk.h"

static pc_zygisk_trace_t g_tr;
static const pc_zygisk_module_abi_t *g_reg;

static void t_pre_app(void *impl, pc_zygisk_app_args_t *args) {
    (void)impl; (void)args;
    g_tr.callback_mask |= PC_ZYGISK_TRACE_PRE_APP;
    g_tr.order[g_tr.call_count++] = PC_ZYGISK_TRACE_PRE_APP;
}
static void t_post_app(void *impl, const pc_zygisk_app_args_t *args) {
    (void)impl; (void)args;
    g_tr.callback_mask |= PC_ZYGISK_TRACE_POST_APP;
    g_tr.order[g_tr.call_count++] = PC_ZYGISK_TRACE_POST_APP;
}
static void t_pre_srv(void *impl, pc_zygisk_server_args_t *args) {
    (void)impl; (void)args;
    g_tr.callback_mask |= PC_ZYGISK_TRACE_PRE_SERVER;
    g_tr.order[g_tr.call_count++] = PC_ZYGISK_TRACE_PRE_SERVER;
}
static void t_post_srv(void *impl, const pc_zygisk_server_args_t *args) {
    (void)impl; (void)args;
    g_tr.callback_mask |= PC_ZYGISK_TRACE_POST_SERVER;
    g_tr.order[g_tr.call_count++] = PC_ZYGISK_TRACE_POST_SERVER;
}

static int t_register(pc_zygisk_api_table_t *t, const pc_zygisk_module_abi_t *m) {
    (void)t;
    if (!m || m->api_version != PC_ZYGISK_API_VERSION) return 0;
    g_reg = m;
    g_tr.registered_api = (uint32_t)m->api_version;
    return 1;
}
static void t_set_opt(void *impl, uint32_t opt) {
    pc_zygisk_trace_t *tr = (pc_zygisk_trace_t *)impl;
    if (opt == PC_ZYGISK_OPTION_FORCE_DENYLIST_UNMOUNT) tr->force_denylist_unmount = 1u;
    if (opt == PC_ZYGISK_OPTION_DLCLOSE_MODULE_LIBRARY) tr->dlclose_requested = 1u;
}
static uint32_t t_get_flags(void *impl) {
    return ((pc_zygisk_trace_t *)impl)->flags;
}

int main(void) {
#if UINTPTR_MAX == 0xFFFFFFFFFFFFFFFFULL
    assert(sizeof(pc_zygisk_module_abi_t) == 48u);
    assert(sizeof(pc_zygisk_api_table_t) == 80u);
#endif
    memset(&g_tr, 0, sizeof(g_tr));
    g_tr.flags = PC_ZYGISK_PROCESS_ON_DENYLIST;

    pc_zygisk_api_table_t api;
    memset(&api, 0, sizeof(api));
    api.impl = &g_tr;
    api.registerModule = t_register;
    api.setOption = t_set_opt;
    api.getFlags = t_get_flags;

    pc_zygisk_module_abi_t bad3 = { .api_version = 3L };
    pc_zygisk_module_abi_t bad5 = { .api_version = 5L };
    assert(api.registerModule(&api, &bad3) == 0);
    assert(api.registerModule(&api, &bad5) == 0);
    assert(g_reg == 0);

    pc_zygisk_module_abi_t ok = {
        .api_version = PC_ZYGISK_API_VERSION,
        .impl = &g_tr,
        .preAppSpecialize = t_pre_app,
        .postAppSpecialize = t_post_app,
        .preServerSpecialize = t_pre_srv,
        .postServerSpecialize = t_post_srv,
    };
    assert(api.registerModule(&api, &ok) == 1);
    assert(g_tr.registered_api == 4u);

    pc_zygisk_app_args_t aargs;
    pc_zygisk_server_args_t sargs;
    memset(&aargs, 0, sizeof(aargs));
    memset(&sargs, 0, sizeof(sargs));
    g_reg->preAppSpecialize(g_reg->impl, &aargs);
    g_reg->postAppSpecialize(g_reg->impl, &aargs);
    g_reg->preServerSpecialize(g_reg->impl, &sargs);
    g_reg->postServerSpecialize(g_reg->impl, &sargs);
    assert(g_tr.call_count == 4u);
    assert(g_tr.order[0] == PC_ZYGISK_TRACE_PRE_APP);
    assert(g_tr.order[1] == PC_ZYGISK_TRACE_POST_APP);
    assert(g_tr.order[2] == PC_ZYGISK_TRACE_PRE_SERVER);
    assert(g_tr.order[3] == PC_ZYGISK_TRACE_POST_SERVER);

    assert(api.getFlags(api.impl) == PC_ZYGISK_PROCESS_ON_DENYLIST);
    api.setOption(api.impl, PC_ZYGISK_OPTION_FORCE_DENYLIST_UNMOUNT);
    api.setOption(api.impl, PC_ZYGISK_OPTION_DLCLOSE_MODULE_LIBRARY);
    assert(g_tr.force_denylist_unmount == 1u && g_tr.dlclose_requested == 1u);

    printf("zygisk_test PASS\n");
    return 0;
}
