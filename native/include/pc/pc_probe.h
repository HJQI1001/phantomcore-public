/* PhantomCore M3-0a: 统一宿主能力探针结构体与辅助函数（AArch64 自然对齐，无 packed） */
#ifndef PC_PROBE_H
#define PC_PROBE_H

#include <stddef.h>
#include <stdint.h>

/* 嵌套 Seccomp-BPF 探测结果枚举 */
typedef enum {
    PC_SC_PROBE_ALLOW   = 0,
    PC_SC_PROBE_TRAP_OK = 1,
    PC_SC_PROBE_EPERM   = 2,
    PC_SC_PROBE_KILL    = 3
} pc_sc_probe_res_e;

/* 共享内存后端探测结果枚举 */
typedef enum {
    PC_SHM_KIND_MEMFD    = 0,
    PC_SHM_KIND_OTMPFILE = 1,
    PC_SHM_KIND_UNLINK   = 2
} pc_shm_kind_e;

/* 宿主机能力快照（PHASE3_ARCH.md §4.1，总长固定 472 字节） */
typedef struct pc_host_caps {
    uint32_t host_api_level;
    uint32_t host_page_size;
    uint32_t kernel_major;
    uint32_t kernel_minor;
    uint32_t kernel_patch;
    uint32_t cpu_core_count;
    uint64_t total_ram_bytes;
    uint64_t total_swap_bytes;
    uint32_t shm_backend;              /* pc_shm_kind_e */
    uint32_t has_pidfd_open;
    uint32_t seccomp_reboot_res;       /* pc_sc_probe_res_e */
    uint32_t seccomp_mount_res;
    uint32_t seccomp_prctl_res;
    uint32_t seccomp_setresuid_res;
    uint32_t recommended_gpu_path;     /* 0:vk 1:gles 2:shm */
    uint32_t vk_api_version;
    uint32_t vk_has_ahb_ext;
    uint32_t vk_has_sync_fd;
    uint32_t quirk_blocked_aggressive; /* 命中高危规则时置 1 */
    uint32_t reserved;
    char     kernel_release[128];
    char     soc_model[64];
    char     host_gl_renderer[128];
    char     quirk_reason_code[64];
} pc_host_caps_t;

_Static_assert(sizeof(pc_host_caps_t) == 472, "pc_host_caps_t abi");

/* 解析 uname().release 前缀中的主/次/补丁版本号，成功返回 0，失败返回 -1 */
static inline int pc_probe_parse_kernel_ver(const char *rel,
                                            uint32_t *maj,
                                            uint32_t *min,
                                            uint32_t *pat) {
    if (!rel || !maj || !min || !pat || rel[0] < '0' || rel[0] > '9') {
        return -1;
    }
    const char *p = rel;
    uint32_t vals[3] = {0u, 0u, 0u};
    int parts = 0;
    while (parts < 3 && *p >= '0' && *p <= '9') {
        uint32_t v = 0u;
        while (*p >= '0' && *p <= '9') {
            uint32_t d = (uint32_t)(*p - '0');
            if (v > (0xFFFFFFFFu - d) / 10u) return -1;
            v = v * 10u + d;
            p++;
        }
        vals[parts++] = v;
        if (*p == '.' && parts < 3) {
            p++;
        } else {
            break;
        }
    }
    if (parts < 2) return -1;
    *maj = vals[0];
    *min = vals[1];
    *pat = (parts >= 3) ? vals[2] : 0u;
    return 0;
}

/* 返回嵌套 Seccomp 探测结果对应的可读名称 */
static inline const char *pc_probe_sc_res_name(uint32_t res) {
    switch (res) {
    case PC_SC_PROBE_ALLOW:   return "ALLOW";
    case PC_SC_PROBE_TRAP_OK: return "TRAP_OK";
    case PC_SC_PROBE_EPERM:   return "EPERM";
    case PC_SC_PROBE_KILL:    return "KILL";
    default:                  return "UNKNOWN";
    }
}

#endif
