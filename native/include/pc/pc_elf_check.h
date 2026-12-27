/* PhantomCore: 可移植 ELF64 对齐与 PT_GNU_PROPERTY 校验辅助（ULX / rootfs_gate / 宿主单测共用） */
#ifndef PC_ELF_CHECK_H
#define PC_ELF_CHECK_H
#include <stddef.h>
#include <stdint.h>
#include "pc_base.h"

#if !defined(EI_NIDENT)
/* 宿主无 <elf.h>（如 macOS）时提供最小 ELF64 结构与常量定义 */
#define EI_NIDENT 16
#define EI_CLASS 4
#define EI_DATA 5
#define ELFCLASS32 1
#define ELFCLASS64 2
#define ELFDATA2LSB 1
#define ET_EXEC 2
#define ET_DYN 3
#define EM_AARCH64 183
#define PT_LOAD 1
#define PT_INTERP 3
#define PF_X 1
#define PF_W 2
#define PF_R 4

typedef struct {
    unsigned char e_ident[EI_NIDENT];
    uint16_t e_type, e_machine;
    uint32_t e_version;
    uint64_t e_entry, e_phoff, e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
} Elf64_Ehdr;

typedef struct {
    uint32_t p_type, p_flags;
    uint64_t p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align;
} Elf64_Phdr;

typedef struct {
    uint32_t n_namesz, n_descsz, n_type;
} Elf64_Nhdr;
#endif

#define PC_PT_GNU_PROPERTY                 0x6474e553u
#define PC_NT_GNU_PROPERTY_TYPE_0          5u
#define PC_GNU_PROPERTY_AARCH64_FEATURE_1  0xc0000000u
#define PC_GNU_FEATURE_BTI                 1u
#define PC_GNU_FEATURE_PAC                 2u
#define PC_MAX_LOAD_ALIGN                  (2u << 20)

/* 0 或 2 的幂返回 1 */
static inline int pc_elf_is_pow2(uint64_t v) {
    return v == 0 || (v & (v - 1u)) == 0;
}

/* 校验 PT_LOAD 表（R1 / R2 / R3 / F-3）：
 *   strict_diff_flags=0（ULX 运行时）：允许同页 R+RW 等非 W+X 合并；仅拒绝非法对齐、>4KB 偏移错位、同页 W+X。
 *   strict_diff_flags=1（rootfs 门禁）：额外要求 p_align >= ps，且权限不同的段不得落在同一宿主页。 */
static inline pc_err_t pc_elf_check_phdrs(const Elf64_Phdr *ph, int phnum, size_t ps,
                                          int strict_diff_flags, int *bad_idx,
                                          uint64_t *min_align_out) {
    if (!ph || phnum <= 0 || ps == 0 || (ps & (ps - 1u)) != 0) return PC_E_ELF;
    uint64_t min_al = UINT64_MAX;
    int saw_load = 0;

    for (int i = 0; i < phnum; i++) {
        if (ph[i].p_type != PT_LOAD) continue;
        saw_load = 1;
        if (ph[i].p_memsz > UINT64_MAX - ph[i].p_vaddr ||
            ph[i].p_vaddr + ph[i].p_memsz > UINT64_MAX - (uint64_t)(ps - 1u)) {
            if (bad_idx) *bad_idx = i;
            return PC_E_ELF;
        }
        uint64_t al = ph[i].p_align;
        if (!pc_elf_is_pow2(al) || al > PC_MAX_LOAD_ALIGN) {
            if (bad_idx) *bad_idx = i;
            return PC_E_ALIGN;
        }
        uint64_t eff_al = al == 0 ? 1u : al;
        if (eff_al < min_al) min_al = eff_al;
        if (strict_diff_flags && eff_al < ps) {
            if (bad_idx) *bad_idx = i;
            if (min_align_out) *min_align_out = min_al;
            return PC_E_ALIGN;
        }
        if (ps > 4096u) { /* PC_ALLOW: 判定宿主页大于 4KB 时启用严格偏移模同余校验 */
            if (((ph[i].p_vaddr - ph[i].p_offset) & (ps - 1u)) != 0) {
                if (bad_idx) *bad_idx = i;
                if (min_align_out) *min_align_out = min_al;
                return PC_E_ALIGN;
            }
        }
    }
    if (!saw_load) return PC_E_ELF;
    if (min_align_out) *min_align_out = min_al;

    for (int i = 0; i < phnum; i++) {
        if (ph[i].p_type != PT_LOAD) continue;
        uintptr_t si = (uintptr_t)(ph[i].p_vaddr & ~(uint64_t)(ps - 1u));
        uintptr_t ei = (uintptr_t)((ph[i].p_vaddr + ph[i].p_memsz + ps - 1u) & ~(uint64_t)(ps - 1u));
        uint32_t fi = ph[i].p_flags & (PF_R | PF_W | PF_X);
        if ((fi & PF_W) && (fi & PF_X)) {
            if (bad_idx) *bad_idx = i;
            return PC_E_ALIGN;
        }
        for (int j = i + 1; j < phnum; j++) {
            if (ph[j].p_type != PT_LOAD) continue;
            uintptr_t sj = (uintptr_t)(ph[j].p_vaddr & ~(uint64_t)(ps - 1u));
            uintptr_t ej = (uintptr_t)((ph[j].p_vaddr + ph[j].p_memsz + ps - 1u) & ~(uint64_t)(ps - 1u));
            if (!(sj < ei && si < ej)) continue;
            uint32_t fj = ph[j].p_flags & (PF_R | PF_W | PF_X);
            uint32_t comb = fi | fj;
            /* F-3：同页合并出现 W+X 必须明确报错，禁止静默去 W */
            if ((comb & PF_W) && (comb & PF_X)) {
                if (bad_idx) *bad_idx = j;
                return PC_E_ALIGN;
            }
            /* R3：门禁模式下权限不同的 PT_LOAD 不得共享宿主页 */
            if (strict_diff_flags && fi != fj) {
                if (bad_idx) *bad_idx = j;
                return PC_E_ALIGN;
            }
        }
    }
    return PC_OK;
}

/* 解析 PT_GNU_PROPERTY 节中的 AArch64 FEATURE_1_AND 位（越界安全，不触发未对齐读取） */
static inline uint32_t pc_elf_parse_gnu_property(const uint8_t *buf, size_t len) {
    uint32_t feats = 0;
    size_t off = 0;
    while (buf && off + 12 <= len) {
        uint32_t n_namesz = 0, n_descsz = 0, n_type = 0;
        for (int k = 0; k < 4; k++) {
            n_namesz |= (uint32_t)buf[off + k] << (k * 8);
            n_descsz |= (uint32_t)buf[off + 4 + k] << (k * 8);
            n_type   |= (uint32_t)buf[off + 8 + k] << (k * 8);
        }
        size_t name_off = off + 12;
        size_t name_pad = (n_namesz + 7u) & ~(size_t)7u;
        size_t desc_pad = (n_descsz + 7u) & ~(size_t)7u;
        if (name_pad > len - name_off) break;
        size_t desc_off = name_off + name_pad;
        if (desc_pad > len - desc_off) break;
        if (n_type == PC_NT_GNU_PROPERTY_TYPE_0 && n_namesz == 4 &&
            buf[name_off] == 'G' && buf[name_off + 1] == 'N' &&
            buf[name_off + 2] == 'U' && buf[name_off + 3] == '\0') {
            size_t p = desc_off;
            size_t dend = desc_off + n_descsz;
            while (p + 8 <= dend) {
                uint32_t pt = 0, ds = 0;
                for (int k = 0; k < 4; k++) {
                    pt |= (uint32_t)buf[p + k] << (k * 8);
                    ds |= (uint32_t)buf[p + 4 + k] << (k * 8);
                }
                p += 8;
                size_t p_pad = (ds + 7u) & ~(size_t)7u;
                if (p_pad > dend - p) break;
                if (pt == PC_GNU_PROPERTY_AARCH64_FEATURE_1 && ds >= 4) {
                    uint32_t val = 0;
                    for (int k = 0; k < 4; k++) val |= (uint32_t)buf[p + k] << (k * 8);
                    feats |= val;
                }
                p += p_pad;
            }
        }
        off = desc_off + desc_pad;
    }
    return feats;
}

/* 计算 max_align > ps 超额映射的对齐基址与前后裁剪长度 */
static inline void pc_elf_align_trim(uintptr_t raw, size_t span, size_t max_align,
                                     uintptr_t *out_al, size_t *out_lead, size_t *out_trail) {
    size_t big = span + max_align;
    uintptr_t al = (raw + max_align - 1u) & ~(uintptr_t)(max_align - 1u);
    if (out_al) *out_al = al;
    if (out_lead) *out_lead = al > raw ? (size_t)(al - raw) : 0;
    if (out_trail) *out_trail = (al + span < raw + big) ? (size_t)(raw + big - al - span) : 0;
}

#endif
