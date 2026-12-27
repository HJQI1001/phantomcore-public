/* PhantomCore M3-0a: 统一能力探针 ABI 与 device-quirks.json 校验单测 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pc/pc_probe.h"

#ifndef PC_QUIRKS_JSON_PATH
#define PC_QUIRKS_JSON_PATH "profiles/device-quirks.json"
#endif

static int g_fail = 0;

static void check(int cond, const char *name) {
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", name);
        g_fail++;
    }
}

static char *read_all(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz <= 0 || sz > (1L << 20)) { fclose(fp); return NULL; }
    if (fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return NULL; }
    char *buf = (char *)malloc((size_t)sz + 1u);
    if (!buf) { fclose(fp); return NULL; }
    size_t n = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    if (n != (size_t)sz) { free(buf); return NULL; }
    buf[sz] = '\0';
    return buf;
}

int main(void) {
    /* 1. 验证 ABI 结构体尺寸与自然对齐 */
    check(sizeof(pc_host_caps_t) == 472u, "sizeof(pc_host_caps_t) == 472");
    check((sizeof(pc_host_caps_t) % 8u) == 0u, "pc_host_caps_t 8-byte aligned");

    /* 2. 验证内核版本解析（正常、两段式、非法输入与溢出） */
    uint32_t maj = 0, min = 0, pat = 0;
    check(pc_probe_parse_kernel_ver("5.4.281-qgki-gbfef221370b4", &maj, &min, &pat) == 0, "parse 5.4.281");
    check(maj == 5u && min == 4u && pat == 281u, "5.4.281 values");
    check(pc_probe_parse_kernel_ver("6.6", &maj, &min, &pat) == 0, "parse 6.6");
    check(maj == 6u && min == 6u && pat == 0u, "6.6 values");
    check(pc_probe_parse_kernel_ver("5.10.43", &maj, &min, &pat) == 0, "parse 5.10.43");
    check(maj == 5u && min == 10u && pat == 43u, "5.10.43 values");
    check(pc_probe_parse_kernel_ver("", &maj, &min, &pat) != 0, "reject empty");
    check(pc_probe_parse_kernel_ver("invalid", &maj, &min, &pat) != 0, "reject invalid");
    check(pc_probe_parse_kernel_ver("5", &maj, &min, &pat) != 0, "reject single number");
    check(pc_probe_parse_kernel_ver("99999999999999.1.0", &maj, &min, &pat) != 0, "reject overflow");

    /* 3. 验证 Seccomp 四态名称映射 */
    check(strcmp(pc_probe_sc_res_name(PC_SC_PROBE_ALLOW), "ALLOW") == 0, "name ALLOW");
    check(strcmp(pc_probe_sc_res_name(PC_SC_PROBE_TRAP_OK), "TRAP_OK") == 0, "name TRAP_OK");
    check(strcmp(pc_probe_sc_res_name(PC_SC_PROBE_EPERM), "EPERM") == 0, "name EPERM");
    check(strcmp(pc_probe_sc_res_name(PC_SC_PROBE_KILL), "KILL") == 0, "name KILL");
    check(strcmp(pc_probe_sc_res_name(99u), "UNKNOWN") == 0, "name UNKNOWN");

    /* 4. 验证 profiles/device-quirks.json 基础结构与规则关键字 */
    char *json = read_all(PC_QUIRKS_JSON_PATH);
    check(json != NULL, "read device-quirks.json");
    if (json) {
        check(strstr(json, "\"pc-device-quirks-v1\"") != NULL, "schema pc-device-quirks-v1");
        check(strstr(json, "\"MIT\"") != NULL, "license MIT");
        check(strstr(json, "\"hisilicon_k51043_direct_panic\"") != NULL, "rule hisilicon_k51043_direct_panic");
        check(strstr(json, "\"FORCE_SAFE_BACKEND\"") != NULL, "action FORCE_SAFE_BACKEND");
        check(strstr(json, "\"adreno5xx_legacy_vk_fallback\"") != NULL, "rule adreno5xx_legacy_vk_fallback");
        check(strstr(json, "\"FORCE_GLES_TRANSLATE\"") != NULL, "action FORCE_GLES_TRANSLATE");
        free(json);
    }

    if (g_fail != 0) {
        fprintf(stderr, "quirks_test: FAIL (%d)\n", g_fail);
        return 1;
    }
    printf("quirks_test: PASS\n");
    return 0;
}
