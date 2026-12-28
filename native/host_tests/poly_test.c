/* PhantomCore M5-1a 宿主单测：验证编译期多态常量、冻结魔数、Socket 基名与环境变量约束。 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pc/pc_poly.h"
#include "pc/pc_base.h"
#include "pc/pc_ctl.h"
#include "pc/pc_gpu.h"
#include "pc/pc_hw.h"
#include "pc/pc_vpid.h"
#include "pc/pc_gfx.h"
#include "pc/pc_meta.h"
#include "pc/pc_ksu.h"
#if defined(__linux__) || defined(__ANDROID__)
#include "pc/pc_binder_wire.h"
#endif

static int g_fail = 0;

static void check_cond(int ok, const char *name) {
    if (!ok) {
        printf("FAIL %s\n", name);
        g_fail++;
    }
}

static int valid_sock_name(const char *s) {
    size_t n = strlen(s);
    if (n == 0u || n > 32u) return 0;
    if (strstr(s, "..") != NULL) return 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return 0;
    }
    return 1;
}

static int valid_env_name(const char *s) {
    size_t n = strlen(s);
    if (n < 4u || n > 32u) return 0;
    if (!(s[0] >= 'A' && s[0] <= 'Z')) return 0;
    for (size_t i = 1; i < n; i++) {
        char c = s[i];
        int ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        if (!ok) return 0;
    }
    return 1;
}

int main(void) {
    /* 1. 运行时魔数必须与 PC_POLY_* 宏一致且互异 */
    check_cond(PC_CTL_MAGIC == PC_POLY_CTL_MAGIC, "ctl_magic_wired");
    check_cond(PC_GPU_MAGIC == PC_POLY_GPU_MAGIC, "gpu_magic_wired");
    check_cond(PC_HW_MAGIC == PC_POLY_HW_MAGIC, "hw_magic_wired");
    check_cond(PC_RING_MAGIC == PC_POLY_RING_MAGIC, "ring_magic_wired");
    check_cond(PC_VPID_MAGIC == PC_POLY_VPID_MAGIC, "vpid_magic_wired");
    check_cond(PC_FB_MAGIC == PC_POLY_FB_MAGIC, "fb_magic_wired");
#if defined(__linux__) || defined(__ANDROID__)
    check_cond(PC_BW_MAGIC == PC_POLY_BW_MAGIC, "bw_magic_wired");
#endif

    const uint32_t magics[7] = {
        PC_POLY_CTL_MAGIC, PC_POLY_GPU_MAGIC, PC_POLY_HW_MAGIC,
        PC_POLY_RING_MAGIC, PC_POLY_VPID_MAGIC, PC_POLY_BW_MAGIC, PC_POLY_FB_MAGIC
    };
    const uint32_t defaults[7] = {
        0x4C544350u, 0x55504750u, 0x57484350u,
        0x474E5250u, 0x44495056u, 0x52444250u, 0x31424650u
    };
    for (size_t i = 0; i < 7; i++) {
        check_cond(magics[i] != 0u && magics[i] != 0xFFFFFFFFu && magics[i] != 0x12345678u,
                   "magic_non_reserved");
        for (size_t j = i + 1; j < 7; j++) {
            check_cond(magics[i] != magics[j], "magic_pairwise_distinct");
        }
#if PC_POLY_GENERATED == 1
        check_cond(magics[i] != defaults[i], "seeded_magic_differs_from_default");
#else
        check_cond(magics[i] == defaults[i], "default_magic_matches_baseline");
#endif
    }

    /* 2. 冻结磁盘持久化格式与 UAPI/KSU 魔数绝不可变 */
    check_cond(PC_META_WAL_MAGIC == 0x50434D57u, "frozen_meta_wal");
    check_cond(PC_META_DB_MAGIC == 0x50434D44u, "frozen_meta_db");
    check_cond(PC_SPARSE_MAGIC == 0xED26FF3Au, "frozen_sparse");
    check_cond(PC_EROFS_MAGIC == 0xE0F5E1E2u, "frozen_erofs");
    check_cond(PC_KSU_SUPER_MAGIC1 == 0xFEE1DEADu, "frozen_ksu_super1");
    check_cond(PC_KSU_SUPER_MAGIC2 == 0x28121969u, "frozen_ksu_super2");
    check_cond(PC_KSU_IOCTL_MAGIC == (uint32_t)'K', "frozen_ksu_ioctl");

    /* 3. Cloaked FD 偏移范围与预留区间容量检查 */
    check_cond(PC_CLOAK_RESERVE == 256, "cloak_reserve_256");
    check_cond(PC_POLY_CLOAK_DYNAMIC >= 8 && PC_POLY_CLOAK_DYNAMIC <= 128, "cloak_dyn_range");
    check_cond(PC_POLY_CLOAK_DYNAMIC + 64 <= PC_CLOAK_RESERVE, "cloak_dyn_fits_reserve");

    /* 4. 5 个运行时 Socket 基名合规且两两互异 */
    const char *socks[5] = {
        PC_POLY_SOCK_CTL, PC_POLY_SOCK_BINDERD, PC_POLY_SOCK_GPU_OUT,
        PC_POLY_SOCK_GPU, PC_POLY_SOCK_HW
    };
    for (size_t i = 0; i < 5; i++) {
        check_cond(valid_sock_name(socks[i]), "sock_name_valid");
        for (size_t j = i + 1; j < 5; j++) {
            check_cond(strcmp(socks[i], socks[j]) != 0, "sock_name_distinct");
        }
    }

    /* 5. 内部环境变量名合规 */
    check_cond(valid_env_name(PC_POLY_ENV_NONCE), "env_nonce_valid");

    printf("{\"generated\":%d,\"fp\":\"%s\",\"ctl\":\"0x%08x\",\"gpu\":\"0x%08x\","
           "\"hw\":\"0x%08x\",\"ring\":\"0x%08x\",\"vpid\":\"0x%08x\",\"bw\":\"0x%08x\","
           "\"fb\":\"0x%08x\",\"s_ctl\":\"%s\",\"s_bd\":\"%s\",\"s_go\":\"%s\","
           "\"s_gpu\":\"%s\",\"s_hw\":\"%s\",\"cloak_dyn\":%d,\"env_nonce\":\"%s\","
           "\"frozen_wal\":\"0x%08x\",\"frozen_db\":\"0x%08x\"}\n",
           PC_POLY_GENERATED, PC_POLY_FINGERPRINT,
           PC_POLY_CTL_MAGIC, PC_POLY_GPU_MAGIC, PC_POLY_HW_MAGIC,
           PC_POLY_RING_MAGIC, PC_POLY_VPID_MAGIC, PC_POLY_BW_MAGIC, PC_POLY_FB_MAGIC,
           PC_POLY_SOCK_CTL, PC_POLY_SOCK_BINDERD, PC_POLY_SOCK_GPU_OUT,
           PC_POLY_SOCK_GPU, PC_POLY_SOCK_HW,
           PC_POLY_CLOAK_DYNAMIC, PC_POLY_ENV_NONCE,
           PC_META_WAL_MAGIC, PC_META_DB_MAGIC);

    if (g_fail != 0) {
        printf("poly_test: FAIL count=%d\n", g_fail);
        return 1;
    }
    printf("poly_test: ALL PASS\n");
    return 0;
}
