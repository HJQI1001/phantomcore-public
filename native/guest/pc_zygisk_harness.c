/* PhantomCore M3-1c: 无调试注入 Zygisk API v4 原生验证夹具（核验回调顺序、DLCLOSE 与 maps 净化） */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "pc/pc_zygisk.h"

static int g_pass, g_fail;
static pc_zygisk_trace_t g_trace;
static const pc_zygisk_module_abi_t *g_mod;

static void check(const char *name, int cond) {
    if (cond) {
        g_pass++;
        printf("pc_zygisk_harness: PASS %s\n", name);
    } else {
        g_fail++;
        printf("pc_zygisk_harness: FAIL %s (errno=%d)\n", name, errno);
    }
}

static int read_tracer_pid(void) {
    FILE *fp = fopen("/proc/self/status", "r");
    if (!fp) return -1;
    char line[256];
    int tracer = -1;
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "TracerPid:", 10) == 0) {
            tracer = atoi(line + 10);
            break;
        }
    }
    fclose(fp);
    return tracer;
}

static int maps_has(const char *needle) {
    int fd = open("/proc/self/maps", O_RDONLY);
    if (fd < 0) return -1;
    char buf[8192];
    size_t carry = 0u;
    size_t nlen = strlen(needle);
    int found = 0;
    for (;;) {
        ssize_t r = read(fd, buf + carry, sizeof(buf) - 1u - carry);
        if (r <= 0) break;
        size_t total = carry + (size_t)r;
        buf[total] = '\0';
        if (strstr(buf, needle) != 0) {
            found = 1;
            break;
        }
        carry = (total > nlen) ? nlen : total;
        memmove(buf, buf + total - carry, carry);
    }
    close(fd);
    return found;
}

static int h_register(pc_zygisk_api_table_t *t, const pc_zygisk_module_abi_t *m) {
    (void)t;
    if (!m || m->api_version != PC_ZYGISK_API_VERSION) return 0;
    g_mod = m;
    g_trace.registered_api = (uint32_t)m->api_version;
    return 1;
}

static void h_set_opt(void *impl, uint32_t opt) {
    pc_zygisk_trace_t *tr = (pc_zygisk_trace_t *)impl;
    if (!tr) return;
    if (opt == PC_ZYGISK_OPTION_FORCE_DENYLIST_UNMOUNT) tr->force_denylist_unmount = 1u;
    if (opt == PC_ZYGISK_OPTION_DLCLOSE_MODULE_LIBRARY) tr->dlclose_requested = 1u;
}

static uint32_t h_get_flags(void *impl) {
    pc_zygisk_trace_t *tr = (pc_zygisk_trace_t *)impl;
    return tr ? tr->flags : 0u;
}

static const char *base_of(const char *path) {
    const char *sl = strrchr(path, '/');
    return sl ? (sl + 1) : path;
}

int main(int argc, char **argv) {
    const char *mod_path = "/data/local/tmp/libpc_zygisk_sample.so";
    const char *mode = "normal";
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], "--module=", 9) == 0) mod_path = argv[i] + 9;
        else if (strncmp(argv[i], "--mode=", 7) == 0) mode = argv[i] + 7;
    }
    int denylist = (strcmp(mode, "denylist") == 0);
    const char *bname = base_of(mod_path);

    check("tracer_pid_zero", read_tracer_pid() == 0);

    void *h = dlopen(mod_path, RTLD_NOW | RTLD_LOCAL);
    check("dlopen_module", h != 0);
    if (!h) {
        printf("pc_zygisk_harness: dlerror=%s\n", dlerror());
        printf("pc_zygisk_harness: summary mode=%s pass=%d fail=%d result=FAIL\n", mode, g_pass, g_fail);
        return 1;
    }
    check("maps_visible_while_loaded", maps_has(bname) == 1);

    pc_zygisk_entry_fn entry = (pc_zygisk_entry_fn)dlsym(h, "zygisk_module_entry");
    check("dlsym_entry", entry != 0);
    if (!entry) {
        dlclose(h);
        printf("pc_zygisk_harness: summary mode=%s pass=%d fail=%d result=FAIL\n", mode, g_pass, g_fail);
        return 1;
    }

    memset(&g_trace, 0, sizeof(g_trace));
    g_mod = 0;
    g_trace.flags = denylist ? PC_ZYGISK_PROCESS_ON_DENYLIST : PC_ZYGISK_PROCESS_GRANTED_ROOT;

    pc_zygisk_api_table_t api;
    memset(&api, 0, sizeof(api));
    api.impl = &g_trace;
    api.registerModule = h_register;
    api.setOption = h_set_opt;
    api.getFlags = h_get_flags;

    entry(&api, &g_trace);
    check("register_api_v4", g_mod != 0 && g_trace.registered_api == (uint32_t)PC_ZYGISK_API_VERSION);

    if (g_mod) {
        pc_zygisk_app_args_t aargs;
        memset(&aargs, 0, sizeof(aargs));
        aargs.uid = 10042;
        aargs.gid = 10042;
        aargs.process_name = "io.example.target";
        g_mod->preAppSpecialize(g_mod->impl, &aargs);
        g_mod->postAppSpecialize(g_mod->impl, &aargs);
        if (!denylist) {
            pc_zygisk_server_args_t sargs;
            memset(&sargs, 0, sizeof(sargs));
            sargs.uid = 1000;
            sargs.gid = 1000;
            g_mod->preServerSpecialize(g_mod->impl, &sargs);
            g_mod->postServerSpecialize(g_mod->impl, &sargs);
        }
    }

    if (!denylist) {
        check("normal_callback_order",
              g_trace.call_count == 4u &&
              g_trace.order[0] == PC_ZYGISK_TRACE_PRE_APP &&
              g_trace.order[1] == PC_ZYGISK_TRACE_POST_APP &&
              g_trace.order[2] == PC_ZYGISK_TRACE_PRE_SERVER &&
              g_trace.order[3] == PC_ZYGISK_TRACE_POST_SERVER);
        check("normal_no_dlclose_flag",
              g_trace.dlclose_requested == 0u && g_trace.force_denylist_unmount == 0u);
        check("dlclose_ok", dlclose(h) == 0);
    } else {
        check("denylist_app_order",
              g_trace.call_count == 2u &&
              g_trace.order[0] == PC_ZYGISK_TRACE_PRE_APP &&
              g_trace.order[1] == PC_ZYGISK_TRACE_POST_APP);
        check("denylist_options_set",
              g_trace.force_denylist_unmount == 1u && g_trace.dlclose_requested == 1u);
        check("denylist_dlclose_ok", dlclose(h) == 0);
        check("denylist_not_loaded", dlopen(mod_path, RTLD_NOLOAD) == 0);
        check("denylist_maps_no_module", maps_has(bname) == 0);
        check("denylist_maps_no_zygisk_dir", maps_has("/zygisk/") == 0);
        check("denylist_maps_no_modules_dir", maps_has("/modules/") == 0);
        check("denylist_maps_no_phantom", maps_has("libphantom_") == 0);
    }
    check("tracer_pid_still_zero", read_tracer_pid() == 0);

    printf("pc_zygisk_harness: summary mode=%s pass=%d fail=%d result=%s\n",
           mode, g_pass, g_fail, g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}
