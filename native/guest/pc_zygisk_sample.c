/* PhantomCore M3-1c: 示例 Zygisk API v4 模块动态库（仅用于原生夹具 ABI 生命周期验证） */
#include "pc/pc_zygisk.h"

static pc_zygisk_api_table_t *g_api;
static pc_zygisk_trace_t *g_trace;

static void record_cb(uint32_t bit) {
    if (!g_trace) return;
    g_trace->callback_mask |= bit;
    if (g_trace->call_count < 8u) {
        g_trace->order[g_trace->call_count++] = bit;
    }
}

static void on_pre_app(void *impl, pc_zygisk_app_args_t *args) {
    (void)impl;
    (void)args;
    record_cb(PC_ZYGISK_TRACE_PRE_APP);
    if (g_api && g_api->getFlags && g_api->setOption) {
        uint32_t f = g_api->getFlags(g_api->impl);
        if ((f & PC_ZYGISK_PROCESS_ON_DENYLIST) != 0u) {
            g_api->setOption(g_api->impl, PC_ZYGISK_OPTION_FORCE_DENYLIST_UNMOUNT);
            g_api->setOption(g_api->impl, PC_ZYGISK_OPTION_DLCLOSE_MODULE_LIBRARY);
        }
    }
}

static void on_post_app(void *impl, const pc_zygisk_app_args_t *args) {
    (void)impl;
    (void)args;
    record_cb(PC_ZYGISK_TRACE_POST_APP);
}

static void on_pre_server(void *impl, pc_zygisk_server_args_t *args) {
    (void)impl;
    (void)args;
    record_cb(PC_ZYGISK_TRACE_PRE_SERVER);
}

static void on_post_server(void *impl, const pc_zygisk_server_args_t *args) {
    (void)impl;
    (void)args;
    record_cb(PC_ZYGISK_TRACE_POST_SERVER);
}

static const pc_zygisk_module_abi_t g_module_abi = {
    .api_version = PC_ZYGISK_API_VERSION,
    .impl = 0,
    .preAppSpecialize = on_pre_app,
    .postAppSpecialize = on_post_app,
    .preServerSpecialize = on_pre_server,
    .postServerSpecialize = on_post_server,
};

__attribute__((visibility("default")))
void zygisk_module_entry(pc_zygisk_api_table_t *api, void *env) {
    g_api = api;
    g_trace = (pc_zygisk_trace_t *)env;
    if (api && api->registerModule) {
        (void)api->registerModule(api, &g_module_abi);
    }
}
