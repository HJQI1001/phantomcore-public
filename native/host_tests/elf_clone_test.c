/* PhantomCore M3-2d: ELF64 DT_NEEDED / PT_INTERP / 对齐与克隆闭包判定宿主机单测。 */
#include <stdio.h>
#include <string.h>
#include "pc/pc_elf_clone.h"

static int g_pass = 0;
static int g_fail = 0;

static void check_cond(int ok, const char *name) {
    if (ok) {
        g_pass++;
        printf("elf_clone_test: PASS %s\n", name);
    } else {
        g_fail++;
        printf("elf_clone_test: FAIL %s\n", name);
    }
}

static void put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void put_u64(uint8_t *p, uint64_t v) {
    put_u32(p, (uint32_t)(v & 0xFFFFFFFFULL));
    put_u32(p + 4u, (uint32_t)(v >> 32));
}

static void put_phdr(uint8_t *p, uint32_t type, uint32_t flags,
                     uint64_t off, uint64_t vaddr, uint64_t fsz, uint64_t msz, uint64_t align) {
    put_u32(p + 0u, type);
    put_u32(p + 4u, flags);
    put_u64(p + 8u, off);
    put_u64(p + 16u, vaddr);
    put_u64(p + 24u, vaddr);
    put_u64(p + 32u, fsz);
    put_u64(p + 40u, msz);
    put_u64(p + 48u, align);
}

/* 构造最小合法 AArch64 ELF64（2 个不同权限 PT_LOAD + PT_INTERP + PT_DYNAMIC + STRTAB） */
static size_t build_elf_fixture(uint8_t *buf, size_t cap, uint16_t machine,
                                uint64_t load_align, uint64_t strtab_va_override,
                                int terminate_strtab) {
    memset(buf, 0, cap);
    const char *interp = "/system/bin/linker64";
    const size_t interp_len = strlen(interp) + 1u;
    const char *s1 = "libc.so";
    const char *s2 = "liblog.so";
    const uint64_t rx_off = 0u, rx_sz = 0x400u;
    const uint64_t rw_off = load_align, rw_sz = 0x200u;
    const uint64_t interp_off = 0x200u;
    const uint64_t str_off = 0x280u;
    const uint64_t dyn_off = rw_off;
    const uint64_t total = rw_off + rw_sz;
    if (total > cap) return 0u;

    buf[0] = 0x7Fu; buf[1] = 'E'; buf[2] = 'L'; buf[3] = 'F';
    buf[EI_CLASS] = ELFCLASS64;
    buf[EI_DATA] = ELFDATA2LSB;
    buf[6] = 1u;
    put_u16(buf + 16u, ET_DYN);
    put_u16(buf + 18u, machine);
    put_u32(buf + 20u, 1u);
    put_u64(buf + 32u, 64u);
    put_u16(buf + 52u, 64u);
    put_u16(buf + 54u, 56u);
    put_u16(buf + 56u, 4u);

    put_phdr(buf + 64u + 0u * 56u, PT_LOAD, PF_R | PF_X, rx_off, 0u, rx_sz, rx_sz, load_align);
    put_phdr(buf + 64u + 1u * 56u, PT_LOAD, PF_R | PF_W, rw_off, rw_off, rw_sz, rw_sz, load_align);
    put_phdr(buf + 64u + 2u * 56u, PT_INTERP, PF_R, interp_off, interp_off, interp_len, interp_len, 1u);
    put_phdr(buf + 64u + 3u * 56u, PC_PT_DYNAMIC, PF_R | PF_W, dyn_off, dyn_off, 4u * 16u, 4u * 16u, 8u);

    memcpy(buf + interp_off, interp, interp_len);
    size_t pos = 1u;
    memcpy(buf + str_off + pos, s1, strlen(s1) + (terminate_strtab ? 1u : 0u));
    uint64_t off1 = pos;
    pos += strlen(s1) + 1u;
    memcpy(buf + str_off + pos, s2, strlen(s2) + (terminate_strtab ? 1u : 0u));
    uint64_t off2 = pos;
    uint64_t strsz = (uint64_t)(pos + strlen(s2) + 1u);
    if (!terminate_strtab) {
        memset(buf + str_off, 'X', (size_t)strsz);
    }

    uint64_t strtab_va = strtab_va_override ? strtab_va_override : str_off;
    put_u64(buf + dyn_off + 0u, PC_DT_NEEDED); put_u64(buf + dyn_off + 8u, off1);
    put_u64(buf + dyn_off + 16u, PC_DT_NEEDED); put_u64(buf + dyn_off + 24u, off2);
    put_u64(buf + dyn_off + 32u, PC_DT_STRTAB); put_u64(buf + dyn_off + 40u, strtab_va);
    put_u64(buf + dyn_off + 48u, PC_DT_STRSZ); put_u64(buf + dyn_off + 56u, strsz);
    return (size_t)total;
}

int main(void) {
    static uint8_t buf[32768];
    pc_elf_dep_report_t rep;

    /* 16KB 对齐合法 AArch64 ELF */
    size_t len = build_elf_fixture(buf, sizeof(buf), EM_AARCH64, 16384u, 0u, 1);
    check_cond(pc_elf_inspect_bytes(buf, len, 16384u, &rep) == 0, "elf_16k_valid_rc");
    check_cond(rep.valid_elf == 1u && rep.is_aarch64 == 1u, "elf_16k_flags");
    check_cond(rep.align_host_ok == 1u && rep.align_16k_ok == 1u, "elf_16k_align_ok");
    check_cond(strcmp(rep.interp, "/system/bin/linker64") == 0, "elf_16k_interp");
    check_cond(rep.needed_count == 2u, "elf_16k_needed_cnt");
    check_cond(strcmp(rep.needed[0], "libc.so") == 0 && strcmp(rep.needed[1], "liblog.so") == 0,
               "elf_16k_needed_names");

    /* 4KB 对齐 ELF：4KB 宿主通过，16KB 门禁不通过 */
    len = build_elf_fixture(buf, sizeof(buf), EM_AARCH64, 4096u /* PC_ALLOW: 单测 4KB 对齐样本 */, 0u, 1);
    check_cond(pc_elf_inspect_bytes(buf, len, 4096u /* PC_ALLOW: 单测 4KB 宿主页 */, &rep) == 0, "elf_4k_parse_ok");
    check_cond(rep.align_host_ok == 1u && rep.align_16k_ok == 0u, "elf_4k_fails_16k_gate");

    /* 非 AArch64 架构拒收 */
    len = build_elf_fixture(buf, sizeof(buf), 62u /* x86_64 */, 16384u, 0u, 1);
    check_cond(pc_elf_inspect_bytes(buf, len, 16384u, &rep) == -1, "elf_reject_non_arm64");

    /* 截断 / 非 ELF 魔数拒收 */
    check_cond(pc_elf_inspect_bytes(buf, 32u, 16384u, &rep) == -1, "elf_reject_short");
    len = build_elf_fixture(buf, sizeof(buf), EM_AARCH64, 16384u, 0u, 1);
    buf[0] = 'X';
    check_cond(pc_elf_inspect_bytes(buf, len, 16384u, &rep) == -1, "elf_reject_bad_magic");

    /* DT_STRTAB 虚拟地址越界拒收 */
    len = build_elf_fixture(buf, sizeof(buf), EM_AARCH64, 16384u, 0x99990000ULL, 1);
    check_cond(pc_elf_inspect_bytes(buf, len, 16384u, &rep) == -1, "elf_reject_oob_strtab");

    /* 未以 '\0' 结尾字符串表拒收 */
    len = build_elf_fixture(buf, sizeof(buf), EM_AARCH64, 16384u, 0u, 0);
    check_cond(pc_elf_inspect_bytes(buf, len, 16384u, &rep) == -1, "elf_reject_unterminated_str");

    /* PT_DYNAMIC 文件长度越界拒收 */
    len = build_elf_fixture(buf, sizeof(buf), EM_AARCH64, 16384u, 0u, 1);
    put_u64(buf + 64u + 3u * 56u + 32u, 0x10000ULL);
    check_cond(pc_elf_inspect_bytes(buf, len, 16384u, &rep) == -1, "elf_reject_oob_dyn");

    /* 克隆闭包总判定 */
    check_cond(pc_clone_verdict(0u, 0u, 0u, 0u, 0u) == PC_CLONE_READY, "verdict_ready");
    check_cond(pc_clone_verdict(1u, 0u, 0u, 0u, 0u) == PC_CLONE_INCOMPLETE, "verdict_missing_exec");
    check_cond(pc_clone_verdict(0u, 1u, 0u, 0u, 0u) == PC_CLONE_INCOMPLETE, "verdict_denied_exec");
    check_cond(pc_clone_verdict(0u, 0u, 1u, 0u, 0u) == PC_CLONE_INCOMPLETE, "verdict_missing_needed");
    check_cond(pc_clone_verdict(0u, 0u, 0u, 1u, 0u) == PC_CLONE_INCOMPLETE, "verdict_align_fail");
    check_cond(pc_clone_verdict(0u, 0u, 0u, 0u, 1u) == PC_CLONE_INCOMPLETE, "verdict_invalid_elf");

    printf("elf_clone_test: summary pass=%d fail=%d result=%s\n",
           g_pass, g_fail, g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}
