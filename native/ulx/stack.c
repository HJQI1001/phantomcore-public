/* PhantomCore ULX: 在新的匿名栈上构造 argc/argv/envp/auxv/AT_RANDOM/字符串区。
 * 布局（低 -> 高）：argc, argv[], NULL, envp[], NULL, auxv[], AT_NULL, 随机 16 字节, 字符串区 */
#include <elf.h>
#include <asm/unistd.h>
#include <sys/mman.h>
#include "ulx_priv.h"

#ifndef AT_MINSIGSTKSZ
#define AT_MINSIGSTKSZ 51
#endif

#define PC_STACK_SIZE (1u << 20)   /* 1 MiB 初始栈，按页向上取整 */
#define PC_AUX_MAX 32

void *pc_ulx_build_stack(const pc_ulx_req_t *req, const pc_ulx_image_t *exe, const pc_ulx_image_t *interp) {
    size_t ps = g_pc_host_page_size;
    size_t ssz = (PC_STACK_SIZE + ps - 1) & ~(ps - 1);
    /* 栈底预留一页 PROT_NONE 保护页，防止 16KB 页下栈溢出踩踏邻近映射 */
    long m = pc_sys6(__NR_mmap, 0, ssz + ps, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
    if (pc_is_err(m)) return 0;
    (void)pc_sys3(__NR_mprotect, m, ps, PROT_NONE);
    uintptr_t top = ((uintptr_t)m + ssz + ps) & ~(uintptr_t)15;

    int argc = 0, envc = 0;
    while (req->argv && req->argv[argc]) argc++;
    while (req->envp && req->envp[envc]) envc++;

    /* 先把字符串放到栈顶下方 */
    uintptr_t p = top;
    uintptr_t argp[/*argc*/ 512];
    uintptr_t envpp[512];
    if (argc > 511 || envc > 511) return 0;
    const char *execfn = req->guest_path ? req->guest_path : "";
    size_t l = strlen(execfn) + 1;
    p -= l;
    memcpy((void *)p, execfn, l);
    uintptr_t execfn_addr = p;
    for (int i = envc - 1; i >= 0; i--) {
        l = strlen(req->envp[i]) + 1;
        p -= l;
        memcpy((void *)p, req->envp[i], l);
        envpp[i] = p;
    }
    for (int i = argc - 1; i >= 0; i--) {
        l = strlen(req->argv[i]) + 1;
        p -= l;
        memcpy((void *)p, req->argv[i], l);
        argp[i] = p;
    }
    /* AT_RANDOM 16 字节 */
    p -= 16;
    p &= ~(uintptr_t)15;
    uintptr_t random_addr = p;
    if (pc_sys3(__NR_getrandom, (void *)p, 16, 0) != 16) memset((void *)p, 0x5a, 16);
    p -= 16; /* 平台字符串 */
    uintptr_t platform_addr = p;
    memcpy((void *)p, "aarch64", 8);

    /* auxv */
    uint64_t aux[PC_AUX_MAX][2];
    int na = 0;
#define AUX(t, v) do { aux[na][0] = (t); aux[na][1] = (uint64_t)(v); na++; } while (0)
    AUX(AT_PHDR, exe->phdr);
    AUX(AT_PHENT, exe->phent);
    AUX(AT_PHNUM, exe->phnum);
    AUX(AT_PAGESZ, ps);
    AUX(AT_BASE, interp ? interp->load_bias : 0);
    AUX(AT_FLAGS, 0);
    AUX(AT_ENTRY, exe->entry);
    /* AT_UID/EUID/GID/EGID 填虚拟凭据（架构 PRD M2：auxv 填虚拟值）。
     * 来源：ulx_main 在构造栈之前已调用 pc_cred_from_slot()，它从 vpid 表本进程槽位的
     * vuid/vgid 初始化 g_pc 的凭据（servicemanager 槽位为 1000，guest_init/shell 默认 2000），
     * 之后 Guest 的 set*uid/set*gid 也只更新 g_pc，所以这里取 g_pc 的当前虚拟值。
     * 回退：没有 vpid 表或找不到本进程槽位时，pc_cred_from_slot() 把虚拟凭据置为 2000（shell）。 */
    AUX(AT_UID, g_pc.ruid);
    AUX(AT_EUID, g_pc.euid);
    AUX(AT_GID, g_pc.rgid);
    AUX(AT_EGID, g_pc.egid);
    AUX(AT_HWCAP, g_ulx_hwcap);
    AUX(AT_CLKTCK, 100);
    AUX(AT_SECURE, 0);
    AUX(AT_RANDOM, random_addr);
    AUX(AT_HWCAP2, g_ulx_hwcap2);
    if (g_ulx_minsigstksz) AUX(AT_MINSIGSTKSZ, g_ulx_minsigstksz);
    AUX(AT_EXECFN, execfn_addr);
    AUX(AT_PLATFORM, platform_addr);
    AUX(AT_NULL, 0);
#undef AUX

    size_t words = 1 + (size_t)argc + 1 + (size_t)envc + 1 + (size_t)na * 2;
    uintptr_t sp = p - words * 8;
    sp &= ~(uintptr_t)15;
    uint64_t *w = (uint64_t *)sp;
    *w++ = (uint64_t)argc;
    for (int i = 0; i < argc; i++) *w++ = argp[i];
    *w++ = 0;
    for (int i = 0; i < envc; i++) *w++ = envpp[i];
    *w++ = 0;
    for (int i = 0; i < na; i++) { *w++ = aux[i][0]; *w++ = aux[i][1]; }
    return (void *)sp;
}
