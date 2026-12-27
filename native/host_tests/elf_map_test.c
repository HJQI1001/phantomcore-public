/* PhantomCore M2-1 P1b: ELF64 对齐、F-3、PT_GNU_PROPERTY 与超额裁剪单测（§4.2 / §4.4） */
#include <stdio.h>
#include <string.h>
#include "pc/pc_elf_check.h"

static int g_pass, g_fail;

static void expect(const char *name, int cond) {
    if (cond) {
        g_pass++;
        printf("PASS %s\n", name);
    } else {
        g_fail++;
        printf("FAIL %s\n", name);
    }
}

static Elf64_Phdr mk_load(uint32_t flags, uint64_t off, uint64_t va, uint64_t sz, uint64_t align) {
    Elf64_Phdr p;
    memset(&p, 0, sizeof p);
    p.p_type = PT_LOAD;
    p.p_flags = flags;
    p.p_offset = off;
    p.p_vaddr = va;
    p.p_paddr = va;
    p.p_filesz = sz;
    p.p_memsz = sz;
    p.p_align = align;
    return p;
}

int main(void) {
    /* 1. F-3：4KB 对齐的 RX + RW 在 4KB 宿主通过，在 16KB 宿主同页 W+X 返回 PC_E_ALIGN */
    {
        Elf64_Phdr ph[2] = {
            mk_load(PF_R | PF_X, 0x1000, 0x1000, 0x1000, 0x1000), /* PC_ALLOW: 单测构造 4KB 段 */
            mk_load(PF_R | PF_W, 0x2000, 0x2000, 0x1000, 0x1000), /* PC_ALLOW: 单测构造 4KB 段 */
        };
        expect("f3_4k_ok_on_4k", pc_elf_check_phdrs(ph, 2, 4096, 0, 0, 0) == PC_OK); /* PC_ALLOW: 单测 4KB 页场景 */
        expect("f3_4k_wx_rejected_on_16k", pc_elf_check_phdrs(ph, 2, 16384, 0, 0, 0) == PC_E_ALIGN);
    }

    /* 2. 16KB 对齐的 RX + RW 在 4KB / 16KB 均通过 */
    {
        Elf64_Phdr ph[2] = {
            mk_load(PF_R | PF_X, 0x0, 0x0, 0x2000, 0x4000),
            mk_load(PF_R | PF_W, 0x4000, 0x4000, 0x2000, 0x4000),
        };
        expect("aligned_16k_on_4k", pc_elf_check_phdrs(ph, 2, 4096, 1, 0, 0) == PC_OK); /* PC_ALLOW: 单测 4KB 页场景 */
        expect("aligned_16k_on_16k", pc_elf_check_phdrs(ph, 2, 16384, 1, 0, 0) == PC_OK);
    }

    /* 3. R1：非 2 的幂对齐、超过 2 MiB、门禁模式下 p_align < ps */
    {
        Elf64_Phdr bad1[1] = { mk_load(PF_R | PF_X, 0, 0, 0x1000, 12288) }; /* PC_ALLOW: 单测非法对齐 */
        Elf64_Phdr bad2[1] = { mk_load(PF_R | PF_X, 0, 0, 0x1000, 4u << 20) }; /* PC_ALLOW: 单测超大对齐 */
        Elf64_Phdr small[1] = { mk_load(PF_R | PF_X, 0, 0, 0x1000, 0x1000) }; /* PC_ALLOW: 单测小于宿主页 */
        expect("r1_non_pow2_rejected", pc_elf_check_phdrs(bad1, 1, 16384, 0, 0, 0) == PC_E_ALIGN);
        expect("r1_gt_2m_rejected", pc_elf_check_phdrs(bad2, 1, 16384, 0, 0, 0) == PC_E_ALIGN);
        expect("r1_strict_lt_ps_rejected", pc_elf_check_phdrs(small, 1, 16384, 1, 0, 0) == PC_E_ALIGN);
    }

    /* 4. R2：>4KB 宿主上 (p_vaddr - p_offset) % ps != 0 必须拒绝 */
    {
        Elf64_Phdr ph[1] = { mk_load(PF_R | PF_X, 0x1000, 0x2000, 0x1000, 0x4000) }; /* PC_ALLOW: 单测错位偏移 */
        expect("r2_offset_mismatch_on_16k", pc_elf_check_phdrs(ph, 1, 16384, 0, 0, 0) == PC_E_ALIGN);
    }

    /* 5. R3：同页 R + RW 在 ULX（strict=0）放行，在门禁（strict=1）拒绝 */
    {
        Elf64_Phdr ph[2] = {
            mk_load(PF_R, 0x0, 0x0, 0x200, 0x4000), /* PC_ALLOW: 单测同页不同权限 */
            mk_load(PF_R | PF_W, 0x4000, 0x800, 0x200, 0x4000), /* PC_ALLOW: 单测同页不同权限 */
        };
        expect("r3_r_rw_ulx_ok", pc_elf_check_phdrs(ph, 2, 4096, 0, 0, 0) == PC_OK); /* PC_ALLOW: 单测 4KB 页场景 */
        expect("r3_r_rw_gate_rejected", pc_elf_check_phdrs(ph, 2, 4096, 1, 0, 0) == PC_E_ALIGN); /* PC_ALLOW: 单测 4KB 页场景 */
    }

    /* 6. PT_GNU_PROPERTY 解析 BTI|PAC 与截断输入安全 */
    {
        const uint8_t note[36] = {
            4, 0, 0, 0,     /* namesz = 4 */
            16, 0, 0, 0,    /* descsz = 16（含 4 字节 8 字节对齐填充） */
            5, 0, 0, 0,     /* NT_GNU_PROPERTY_TYPE_0 */
            'G', 'N', 'U', 0, 0, 0, 0, 0,
            0x00, 0x00, 0x00, 0xc0, /* GNU_PROPERTY_AARCH64_FEATURE_1_AND */
            4, 0, 0, 0,     /* pr_datasz = 4 */
            3, 0, 0, 0,     /* BTI | PAC */
            0, 0, 0, 0      /* 8 字节对齐填充 */
        };
        expect("gnu_prop_bti_pac",
               pc_elf_parse_gnu_property(note, sizeof note) == (PC_GNU_FEATURE_BTI | PC_GNU_FEATURE_PAC));
        expect("gnu_prop_truncated_safe", pc_elf_parse_gnu_property(note, 10) == 0);
        expect("gnu_prop_null_safe", pc_elf_parse_gnu_property(0, 0) == 0);
    }

    /* 7. max_align > ps（GSI 0x10000）超额映射裁剪 */
    {
        uintptr_t al = 0;
        size_t lead = 0, trail = 0;
        pc_elf_align_trim(0x12340000u + 0x4000u, 0x20000u, 0x10000u, &al, &lead, &trail);
        expect("align_trim_64k_on_16k",
               al == 0x12350000u && lead == 0xc000u && trail == 0x4000u);
    }

    /* 8. p_vaddr + p_memsz 溢出回绕拒绝 */
    {
        Elf64_Phdr ov[1] = { mk_load(PF_R | PF_X, 0x0, UINT64_MAX - 0x100u, 0x1000u, 0x4000u) }; /* PC_ALLOW: 单测构造溢出长度 */
        expect("vaddr_memsz_overflow_rejected", pc_elf_check_phdrs(ov, 1, 16384, 0, 0, 0) == PC_E_ELF);
    }

    printf("elf_map_test: pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
