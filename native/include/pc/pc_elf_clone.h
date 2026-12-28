/* PhantomCore M3-2d: 免 Root 克隆本机系统所需的 ELF64 PT_DYNAMIC/DT_NEEDED/PT_INTERP 与闭包判定辅助（纯 C17）。 */
#ifndef PC_ELF_CLONE_H
#define PC_ELF_CLONE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "pc_elf_check.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ELF64 动态段与动态表项常量（与 SysV ABI 一致） */
#define PC_PT_DYNAMIC     2u
#define PC_DT_NULL        0ULL
#define PC_DT_NEEDED      1ULL
#define PC_DT_STRTAB      5ULL
#define PC_DT_STRSZ       10ULL

/* 单文件动态依赖解析上限 */
#define PC_CLONE_MAX_NEEDED   128u
#define PC_CLONE_NAME_MAX     128u
#define PC_CLONE_INTERP_MAX   160u
#define PC_CLONE_MAX_STRTAB   (1024u * 1024u)
#define PC_CLONE_MAX_DYN_ENTS 2048u

/* 克隆体检总判定与退出码 */
#define PC_CLONE_READY       0
#define PC_CLONE_INCOMPLETE  2

typedef struct pc_elf_dep_report {
    uint32_t valid_elf;
    uint32_t is_aarch64;
    uint32_t align_host_ok;
    uint32_t align_16k_ok;
    uint64_t min_load_align;
    uint32_t needed_count;
    uint32_t truncated;
    char     interp[PC_CLONE_INTERP_MAX];
    char     needed[PC_CLONE_MAX_NEEDED][PC_CLONE_NAME_MAX];
} pc_elf_dep_report_t;

/* 小端读取整数（避免未对齐访问） */
static inline uint16_t pc_cl_u16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t pc_cl_u32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline uint64_t pc_cl_u64(const uint8_t *p) {
    return (uint64_t)pc_cl_u32(p) | ((uint64_t)pc_cl_u32(p + 4u) << 32);
}

/* 将 PT_LOAD 虚拟地址映射回文件偏移（越界返回 -1） */
static inline int pc_cl_vaddr_to_off(const Elf64_Phdr *ph, int phnum,
                                     uint64_t vaddr, uint64_t *off_out) {
    for (int i = 0; i < phnum; i++) {
        if (ph[i].p_type != PT_LOAD) continue;
        if (vaddr >= ph[i].p_vaddr) {
            uint64_t delta = vaddr - ph[i].p_vaddr;
            if (delta < ph[i].p_filesz && ph[i].p_offset <= UINT64_MAX - delta) {
                if (off_out) *off_out = ph[i].p_offset + delta;
                return 0;
            }
        }
    }
    return -1;
}

/* 从字符串表偏移读取 C 字符串（要求在 strsz 与 file_len 双边界内以 '\0' 结尾） */
static inline int pc_cl_read_cstr(const uint8_t *buf, size_t file_len,
                                  uint64_t strtab_off, uint64_t strsz,
                                  uint64_t name_off, char *dst, size_t dst_cap) {
    if (!buf || !dst || dst_cap < 2u) return -1;
    if (strsz == 0u || strsz > PC_CLONE_MAX_STRTAB) return -1;
    if (name_off >= strsz) return -1;
    if (strtab_off > (uint64_t)file_len) return -1;
    if (strsz > (uint64_t)file_len - strtab_off) return -1;
    size_t abs = (size_t)(strtab_off + name_off);
    size_t end = (size_t)(strtab_off + strsz);
    size_t n = 0u;
    while (abs + n < end && buf[abs + n] != 0u) {
        if (n + 1u >= dst_cap) return -1;
        unsigned char c = buf[abs + n];
        if (c < 0x20u || c == 0x7Fu) return -1;
        dst[n] = (char)c;
        n++;
    }
    if (n == 0u || abs + n >= end) return -1;
    dst[n] = '\0';
    return 0;
}

/* 解析内存中的 ELF64 镜像：校验对齐、提取 PT_INTERP 与全部 DT_NEEDED */
static inline int pc_elf_inspect_bytes(const uint8_t *buf, size_t len, size_t host_ps,
                                       pc_elf_dep_report_t *out) {
    if (!buf || !out) return -1;
    memset(out, 0, sizeof(*out));
    if (len < 64u) return -1;
    if (buf[0] != 0x7Fu || buf[1] != 'E' || buf[2] != 'L' || buf[3] != 'F') return -1;
    if (buf[EI_CLASS] != ELFCLASS64 || buf[EI_DATA] != ELFDATA2LSB) return -1;
    out->valid_elf = 1u;

    uint16_t e_type = pc_cl_u16(buf + 16u);
    uint16_t e_machine = pc_cl_u16(buf + 18u);
    if (e_machine != EM_AARCH64) return -1;
    if (e_type != ET_EXEC && e_type != ET_DYN) return -1;
    out->is_aarch64 = 1u;

    uint64_t e_phoff = pc_cl_u64(buf + 32u);
    uint16_t e_phentsize = pc_cl_u16(buf + 54u);
    uint16_t e_phnum = pc_cl_u16(buf + 56u);
    if (e_phentsize < 56u || e_phnum == 0u || e_phnum > 128u) return -1;
    if (e_phoff > (uint64_t)len) return -1;
    uint64_t ph_bytes = (uint64_t)e_phentsize * (uint64_t)e_phnum;
    if (ph_bytes > (uint64_t)len - e_phoff) return -1;

    Elf64_Phdr ph[128];
    uint64_t dyn_off = 0u, dyn_sz = 0u;
    int has_dyn = 0;
    for (uint16_t i = 0u; i < e_phnum; i++) {
        const uint8_t *p = buf + (size_t)e_phoff + (size_t)i * (size_t)e_phentsize;
        ph[i].p_type   = pc_cl_u32(p + 0u);
        ph[i].p_flags  = pc_cl_u32(p + 4u);
        ph[i].p_offset = pc_cl_u64(p + 8u);
        ph[i].p_vaddr  = pc_cl_u64(p + 16u);
        ph[i].p_paddr  = pc_cl_u64(p + 24u);
        ph[i].p_filesz = pc_cl_u64(p + 32u);
        ph[i].p_memsz  = pc_cl_u64(p + 40u);
        ph[i].p_align  = pc_cl_u64(p + 48u);

        if (ph[i].p_type == PC_PT_DYNAMIC) {
            if (ph[i].p_offset > (uint64_t)len || ph[i].p_filesz > (uint64_t)len - ph[i].p_offset) {
                return -1;
            }
            dyn_off = ph[i].p_offset;
            dyn_sz = ph[i].p_filesz;
            has_dyn = 1;
        } else if (ph[i].p_type == PT_INTERP && out->interp[0] == '\0') {
            if (ph[i].p_offset > (uint64_t)len || ph[i].p_filesz > (uint64_t)len - ph[i].p_offset) {
                return -1;
            }
            if (ph[i].p_filesz > 1u && ph[i].p_filesz <= PC_CLONE_INTERP_MAX) {
                size_t ilen = (size_t)ph[i].p_filesz;
                if (buf[(size_t)ph[i].p_offset + ilen - 1u] != 0u) return -1;
                memcpy(out->interp, buf + (size_t)ph[i].p_offset, ilen);
                out->interp[ilen - 1u] = '\0';
            }
        }
    }

    uint64_t min_al = 0u;
    if (host_ps > 0u) {
        out->align_host_ok = (pc_elf_check_phdrs(ph, (int)e_phnum, host_ps, 1, 0, &min_al) == PC_OK) ? 1u : 0u;
    }
    out->align_16k_ok = (pc_elf_check_phdrs(ph, (int)e_phnum, 16384u, 1, 0, &min_al) == PC_OK) ? 1u : 0u;
    out->min_load_align = min_al;

    if (!has_dyn || dyn_sz == 0u) return 0;

    uint64_t max_ents = dyn_sz / 16ULL;
    if (max_ents > PC_CLONE_MAX_DYN_ENTS) {
        max_ents = PC_CLONE_MAX_DYN_ENTS;
        out->truncated = 1u;
    }

    uint64_t strtab_va = 0u;
    uint64_t strsz = 0u;
    int has_strtab = 0;
    uint64_t needed_offs[PC_CLONE_MAX_NEEDED];
    uint32_t n_offs = 0u;
    for (uint64_t i = 0u; i < max_ents; i++) {
        const uint8_t *d = buf + (size_t)(dyn_off + i * 16ULL);
        uint64_t tag = pc_cl_u64(d);
        uint64_t val = pc_cl_u64(d + 8u);
        if (tag == PC_DT_NULL) break;
        if (tag == PC_DT_STRTAB) {
            strtab_va = val;
            has_strtab = 1;
        } else if (tag == PC_DT_STRSZ) {
            strsz = val;
        } else if (tag == PC_DT_NEEDED) {
            if (n_offs < PC_CLONE_MAX_NEEDED) {
                needed_offs[n_offs++] = val;
            } else {
                out->truncated = 1u;
            }
        }
    }

    if (n_offs == 0u) return 0;
    if (!has_strtab || strsz == 0u) return -1;
    uint64_t strtab_off = 0u;
    if (pc_cl_vaddr_to_off(ph, (int)e_phnum, strtab_va, &strtab_off) != 0) return -1;
    if (strtab_off > (uint64_t)len || strsz > (uint64_t)len - strtab_off || strsz > PC_CLONE_MAX_STRTAB) {
        return -1;
    }

    for (uint32_t i = 0u; i < n_offs; i++) {
        if (pc_cl_read_cstr(buf, len, strtab_off, strsz, needed_offs[i],
                            out->needed[out->needed_count], PC_CLONE_NAME_MAX) != 0) {
            return -1;
        }
        out->needed_count++;
    }
    return 0;
}

/* 综合闭包计数给出克隆判定：任一缺口均严格返回 CLONE_INCOMPLETE */
static inline int pc_clone_verdict(uint32_t missing_required,
                                   uint32_t denied_required,
                                   uint32_t missing_needed,
                                   uint32_t align_failures,
                                   uint32_t invalid_elfs) {
    if (missing_required == 0u && denied_required == 0u &&
        missing_needed == 0u && align_failures == 0u && invalid_elfs == 0u) {
        return PC_CLONE_READY;
    }
    return PC_CLONE_INCOMPLETE;
}

#ifdef __cplusplus
}
#endif

#endif /* PC_ELF_CLONE_H */
