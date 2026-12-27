/* PhantomCore ULX: 把 ELF 装入匿名内存。
 * 支持 ET_DYN / ET_EXEC；先按 RW 匿名映射整段范围，逐段复制并清零 .bss，最后按 PF_R/W/X mprotect，绝不出现 W+X。 */
#include <elf.h>
#include <asm/unistd.h>
#include <linux/fcntl.h>
#include <sys/mman.h>
#include "ulx_priv.h"
#include "pc/pc_rootwalk.h"
#include "pc/pc_elf_check.h"

#define PC_HWCAP2_BTI (1ul << 17)
#define PC_PROT_BTI   0x10

static long pread_all(int fd, void *buf, size_t n, long off) {
    size_t got = 0;
    while (got < n) {
        long r = pc_sys4(__NR_pread64, fd, (char *)buf + got, n - got, off + (long)got);
        if (r < 0) return r;
        if (r == 0) break;
        got += (size_t)r;
    }
    return (long)got;
}

static long link_target(const char *path, char *buf, size_t cap) {
    return pc_sys4(__NR_readlinkat, -100, path, buf, cap);
}

/* 在 Guest rootfs 中打开 Guest 路径：各级符号链接都钳制在 rootfs 内解析 */
long ulx_open_guest(const ulx_boot_t *b, const char *guest) {
    char host[PC_PATH_MAX];
    int r = pc_rootwalk(b->root, guest, host, sizeof host, link_target);
    if (r) return r;
    return pc_sys4(__NR_openat, -100, host, O_RDONLY | O_CLOEXEC | O_NOFOLLOW, 0);
}

pc_err_t pc_ulx_map_host(int fd, pc_ulx_image_t *out) {
    Elf64_Ehdr eh;
    memset(out, 0, sizeof *out);
    if (pread_all(fd, &eh, sizeof eh, 0) != (long)sizeof eh) return PC_E_ELF;
    if (memcmp(eh.e_ident, "\177ELF", 4) != 0 || eh.e_ident[EI_CLASS] != ELFCLASS64 ||
        eh.e_ident[EI_DATA] != ELFDATA2LSB || eh.e_machine != EM_AARCH64)
        return PC_E_ELF;
    if (eh.e_type != ET_DYN && eh.e_type != ET_EXEC) return PC_E_ELF;
    if (eh.e_phentsize != sizeof(Elf64_Phdr) || eh.e_phnum == 0 || eh.e_phnum > 64) return PC_E_ELF;

    Elf64_Phdr ph[64];
    if (pread_all(fd, ph, sizeof(Elf64_Phdr) * eh.e_phnum, (long)eh.e_phoff) !=
        (long)(sizeof(Elf64_Phdr) * eh.e_phnum))
        return PC_E_ELF;

    size_t ps = g_pc_host_page_size;
    uintptr_t lo = UINTPTR_MAX, hi = 0;
    uint64_t max_align = ps;
    for (int i = 0; i < eh.e_phnum; i++) {
        if (ph[i].p_type == PT_INTERP) {
            size_t n = ph[i].p_filesz < sizeof out->interp - 1 ? ph[i].p_filesz : sizeof out->interp - 1;
            if (pread_all(fd, out->interp, n, (long)ph[i].p_offset) != (long)n) return PC_E_ELF;
            out->interp[n] = 0;
        }
        if (ph[i].p_type == PC_PT_GNU_PROPERTY && ph[i].p_filesz > 0 && ph[i].p_filesz <= 4096u) { /* PC_ALLOW: PT_GNU_PROPERTY 节读取缓冲上限，与页大小无关 */
            uint8_t nb[4096]; /* PC_ALLOW: PT_GNU_PROPERTY 节读取缓冲，与页大小无关 */
            if (pread_all(fd, nb, ph[i].p_filesz, (long)ph[i].p_offset) == (long)ph[i].p_filesz) {
                out->gnu_features |= pc_elf_parse_gnu_property(nb, (size_t)ph[i].p_filesz);
            }
        }
        if (ph[i].p_type != PT_LOAD) continue;
        if (ph[i].p_vaddr < lo) lo = ph[i].p_vaddr;
        if (ph[i].p_vaddr + ph[i].p_memsz > hi) hi = ph[i].p_vaddr + ph[i].p_memsz;
        if (ph[i].p_align > max_align) max_align = ph[i].p_align;
    }
    if (lo == UINTPTR_MAX) return PC_E_ELF;
    /* F-3 / R1 / R2：映射前统一校验对齐与同页 W+X 冲突 */
    pc_err_t cerr = pc_elf_check_phdrs(ph, eh.e_phnum, ps, 0, 0, 0);
    if (cerr != PC_OK) return cerr;
    uintptr_t vlo = lo & ~(uintptr_t)(ps - 1);
    uintptr_t vhi = (hi + ps - 1) & ~(uintptr_t)(ps - 1);
    size_t span = vhi - vlo;

    /* 预留整段：先 RW，便于复制；禁止回落 MAP_FIXED 以防老内核覆盖 ULX 自身（F-4） */
    uintptr_t hint = eh.e_type == ET_EXEC ? vlo : 0;
    long base = pc_sys6(__NR_mmap, hint, span, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | (eh.e_type == ET_EXEC ? MAP_FIXED_NOREPLACE : 0), -1, 0);
    if (pc_is_err(base)) return PC_E_NOMEM;
    if (eh.e_type == ET_EXEC && (uintptr_t)base != hint) {
        pc_sys2(__NR_munmap, base, span);
        return PC_E_NOMEM;
    }
    uintptr_t bias = (uintptr_t)base - vlo;
    if (eh.e_type == ET_DYN) {
        /* 基址按 max(p_align, 页) 对齐：匿名映射天然按页对齐；更大对齐用超额映射裁剪 */
        if (max_align > ps) {
            pc_sys2(__NR_munmap, base, span);
            size_t big = span + max_align;
            long r = pc_sys6(__NR_mmap, 0, big, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (pc_is_err(r)) return PC_E_NOMEM;
            uintptr_t al = 0;
            size_t lead = 0, trail = 0;
            pc_elf_align_trim((uintptr_t)r, span, (size_t)max_align, &al, &lead, &trail);
            if (lead) pc_sys2(__NR_munmap, r, lead);
            if (trail) pc_sys2(__NR_munmap, al + span, trail);
            long m = pc_sys6(__NR_mmap, al, span, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
            if (pc_is_err(m)) return PC_E_NOMEM;
            bias = al - vlo;
        }
    }

    for (int i = 0; i < eh.e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD) continue;
        uintptr_t dst = bias + ph[i].p_vaddr;
        if (ph[i].p_filesz) {
            if (pread_all(fd, (void *)dst, ph[i].p_filesz, (long)ph[i].p_offset) != (long)ph[i].p_filesz)
                return PC_E_ELF;
        }
        if (ph[i].p_memsz > ph[i].p_filesz)
            memset((void *)(dst + ph[i].p_filesz), 0, ph[i].p_memsz - ph[i].p_filesz);
        if (ph[i].p_type == PT_LOAD && eh.e_phoff >= ph[i].p_offset &&
            eh.e_phoff < ph[i].p_offset + ph[i].p_filesz)
            out->phdr = dst + (eh.e_phoff - ph[i].p_offset);
    }
    /* 按最终权限设置，逐段 mprotect；不同段共享页时取权限并集，但不允许同时 W+X */
    for (int i = 0; i < eh.e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD) continue;
        int prot = 0;
        if (ph[i].p_flags & PF_R) prot |= PROT_READ;
        if (ph[i].p_flags & PF_W) prot |= PROT_WRITE;
        if (ph[i].p_flags & PF_X) prot |= PROT_EXEC;
        uintptr_t s = (bias + ph[i].p_vaddr) & ~(uintptr_t)(ps - 1);
        uintptr_t e = (bias + ph[i].p_vaddr + ph[i].p_memsz + ps - 1) & ~(uintptr_t)(ps - 1);
        /* 合并与相邻段重叠页的权限 */
        for (int j = 0; j < eh.e_phnum; j++) {
            if (j == i || ph[j].p_type != PT_LOAD) continue;
            uintptr_t js = (bias + ph[j].p_vaddr) & ~(uintptr_t)(ps - 1);
            uintptr_t je = (bias + ph[j].p_vaddr + ph[j].p_memsz + ps - 1) & ~(uintptr_t)(ps - 1);
            if (js < e && s < je) {
                if (ph[j].p_flags & PF_R) prot |= PROT_READ;
                if (ph[j].p_flags & PF_W) prot |= PROT_WRITE;
                if (ph[j].p_flags & PF_X) prot |= PROT_EXEC;
            }
        }
        if ((prot & PROT_WRITE) && (prot & PROT_EXEC)) {
            pc_sys2(__NR_munmap, bias + vlo, span);
            return PC_E_ALIGN; /* F-3：禁止静默去 W */
        }
        if ((prot & PROT_EXEC) && (out->gnu_features & PC_GNU_FEATURE_BTI) &&
            (g_ulx_hwcap2 & PC_HWCAP2_BTI)) {
            long mr = pc_sys3(__NR_mprotect, s, e - s, prot | PC_PROT_BTI);
            if (mr == -EINVAL) {
                static const char wmsg[] = "ulx: PROT_BTI EINVAL, retry without BTI\n";
                pc_sys3(__NR_write, 2, wmsg, sizeof wmsg - 1);
                mr = pc_sys3(__NR_mprotect, s, e - s, prot);
            }
            if (mr != 0) return PC_E_SYS;
        } else {
            if (pc_sys3(__NR_mprotect, s, e - s, prot) != 0) return PC_E_SYS;
        }
    }
    out->load_bias = bias;
    out->map_lo = bias + vlo;
    out->map_hi = bias + vhi;
    out->entry = bias + eh.e_entry;
    out->phnum = eh.e_phnum;
    out->phent = eh.e_phentsize;
    out->e_type = eh.e_type;
    out->max_align = max_align;
    if (!out->phdr) out->phdr = bias + eh.e_phoff;
    return PC_OK;
}

pc_err_t pc_ulx_map(int fd, pc_ulx_image_t *out) { return pc_ulx_map_host(fd, out); }

/* 装载解释器（PT_INTERP）。无解释器返回 0 且 *has=0 */
long ulx_load_interp(const ulx_boot_t *b, const pc_ulx_image_t *exe, pc_ulx_image_t *interp, int *has) {
    *has = 0;
    if (!exe->interp[0]) return 0;
    long fd = ulx_open_guest(b, exe->interp);
    if (fd < 0) return PC_E_INTERP;
    pc_err_t r = pc_ulx_map_host((int)fd, interp);
    pc_sys1(__NR_close, fd);
    if (r != PC_OK) return r;
    *has = 1;
    return 0;
}
