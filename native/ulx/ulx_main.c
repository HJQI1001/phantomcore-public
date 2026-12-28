/* PhantomCore ULX: 解析参数、装 SIGSYS handler 与过滤器、装载目标 ELF 与 linker64、构造栈并跳转。
 * 两种入口：
 *  1) 监督进程首次启动：libphantom_ulx.so --root=R --run=D --ulx=U --vpid-fd=N --cloak-base=C <guest 路径> [argv...]
 *  2) 引擎 execve 再入：libphantom_ulx.so --exec --inherited ...，argv/envp/目标从 files/run/x/<pid> 读取。 */
#include <elf.h>
#include <asm/unistd.h>
#include <linux/fcntl.h>
#include <sys/mman.h>
#include "ulx_priv.h"

size_t g_pc_host_page_size;          /* freestanding：由 auxv AT_PAGESZ 初始化 */
unsigned long g_ulx_hwcap, g_ulx_hwcap2, g_ulx_minsigstksz;
size_t g_ulx_pagesz;

#ifndef AT_MINSIGSTKSZ
#define AT_MINSIGSTKSZ 51
#endif

int pc_sigsys_install(void);
int pc_filter_install(void);

static const char *opt_val(const char *a, const char *key) {
    size_t n = strlen(key);
    return strncmp(a, key, n) == 0 ? a + n : 0;
}

/* execve 参数文件内容 */
static char g_xbuf[65536];
static const char *g_xargv[512];
static const char *g_xenv[512];

static int load_exec_file(ulx_boot_t *b, const char *run) {
    char path[PC_ENGINE_STR + 48];
    pc_sb_t sb;
    pc_sb_init(&sb, path, sizeof path);
    pc_sb_str(&sb, run);
    pc_sb_str(&sb, "/x/");
    pc_sb_i64(&sb, pc_sys0(__NR_getpid));
    long fd = pc_sys4(__NR_openat, -100, path, O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0) return -1;
    long n = 0, r;
    while (n < (long)sizeof g_xbuf && (r = pc_sys3(__NR_read, fd, g_xbuf + n, sizeof g_xbuf - (size_t)n)) > 0) n += r;
    pc_sys1(__NR_close, fd);
    pc_sys3(__NR_unlinkat, -100, path, 0);
    if (n < 16 + 2 * PC_PATH_MAX) return -1;
    uint32_t hdr[4];
    memcpy(hdr, g_xbuf, sizeof hdr);
    if (hdr[0] != 0x31584c55u) return -1;
    const char *target = g_xbuf + 16;
    const char *execfn = target + PC_PATH_MAX;
    char *p = (char *)execfn + PC_PATH_MAX;
    char *end = g_xbuf + n;
    int argc = 0;
    for (uint32_t i = 0; i < hdr[1] && argc < 511 && p < end; i++) {
        g_xargv[argc++] = p;
        p += strlen(p) + 1;
    }
    g_xargv[argc] = 0;
    int envc = 0;
    for (uint32_t i = 0; i < hdr[2] && envc < 511 && p < end; i++) {
        g_xenv[envc++] = p;
        p += strlen(p) + 1;
    }
    g_xenv[envc] = 0;
    b->target = target;
    b->execfn = execfn;
    b->argv = g_xargv;
    b->argc = argc;
    b->envp = g_xenv;
    b->envc = envc;
    b->shebang_depth = hdr[3];
    return 0;
}

static void die(int code) {
    pc_sys1(__NR_exit_group, code);
    for (;;) { }
}

void ulx_start(unsigned long *sp) {
    int argc = (int)sp[0];
    const char **argv = (const char **)&sp[1];
    const char **envp = argv + argc + 1;
    unsigned long *aux = (unsigned long *)envp;
    while (*aux) aux++;
    aux++;
    unsigned long at_random = 0;
    for (; aux[0]; aux += 2) {
        switch (aux[0]) {
        case AT_PAGESZ: g_pc_host_page_size = aux[1]; break;
        case AT_HWCAP: g_ulx_hwcap = aux[1]; break;
        case AT_HWCAP2: g_ulx_hwcap2 = aux[1]; break;
        case AT_MINSIGSTKSZ: g_ulx_minsigstksz = aux[1]; break;
        case AT_RANDOM: at_random = aux[1]; break;
        default: break;
        }
    }
    (void)at_random;
    if (!g_pc_host_page_size) die(126);

    ulx_boot_t b;
    memset(&b, 0, sizeof b);
    b.vpid_fd = -1;
    int i = 1;
    for (; i < argc; i++) {
        const char *v;
        if ((v = opt_val(argv[i], "--root="))) b.root = v;
        else if ((v = opt_val(argv[i], "--run="))) b.run = v;
        else if ((v = opt_val(argv[i], "--ulx="))) b.ulx = v;
        else if ((v = opt_val(argv[i], "--vpid-fd="))) { uint64_t x; pc_parse_u64(v, &x, 0); b.vpid_fd = (int)x; }
        else if ((v = opt_val(argv[i], "--cloak-base="))) { uint64_t x; pc_parse_u64(v, &x, 0); b.cloak_base = (int)x; }
        else if (strcmp(argv[i], "--inherited") == 0) b.inherited = 1;
        else if (strcmp(argv[i], "--nofilter") == 0) b.nofilter = 1;
        else if (strcmp(argv[i], "--debuggable") == 0) b.debuggable = 1;
        else if (strcmp(argv[i], "--exec") == 0) b.from_exec = 1;
        else break;
    }
    if (!b.root || !b.run) die(125);

    static const char *first_argv[512];
    if (b.from_exec) {
        if (load_exec_file(&b, b.run) != 0) die(124);
    } else {
        if (i >= argc) die(123);
        b.target = argv[i];
        b.execfn = argv[i];
        int k = 0;
        for (int j = i; j < argc && k < 511; j++) first_argv[k++] = argv[j];
        first_argv[k] = 0;
        b.argv = first_argv;
        b.argc = k;
        b.envp = envp;
        b.envc = 0;
        while (envp[b.envc]) b.envc++;
        /* #! 展开：最多 4 层，第 5 次调用返回 -ELOOP。
         * 新 argv 引用上一层的字符串，两块缓冲交替使用避免原地覆写。 */
        static char sbstore[2][16384];
        for (int d = 0; d < 5; d++) {
            ulx_boot_t nb;
            int s = ulx_shebang(&b, &nb, sbstore[d & 1], sizeof sbstore[0]);
            if (s == -ELOOP) die(ELOOP);
            if (s < 0) die(121);
            if (s == 0) break;
            b = nb;
        }
    }

    /* ---- 初始化引擎全局状态 ---- */
    memset(&g_pc, 0, sizeof g_pc);
    pc_strlcpy(g_pc.root, b.root, sizeof g_pc.root);
    g_pc.root_len = strlen(g_pc.root);
    while (g_pc.root_len > 1 && g_pc.root[g_pc.root_len - 1] == '/') g_pc.root[--g_pc.root_len] = 0;
    pc_strlcpy(g_pc.run_dir, b.run, sizeof g_pc.run_dir);
    pc_strlcpy(g_pc.ulx, b.ulx ? b.ulx : argv[0], sizeof g_pc.ulx);
    pc_strlcpy(g_pc.exe, b.target, sizeof g_pc.exe);
    g_pc.cloak_base = b.cloak_base;
    g_pc.vpid_fd = b.vpid_fd;
    /* vpid 表 fd 搬到 cloaked 槽位 cloak_base+0，execve 后仍保留且对 Guest 隐藏 */
    if (b.vpid_fd >= 0 && b.cloak_base > 0 && b.vpid_fd < (long)b.cloak_base) {
        long nf = pc_sys3(__NR_fcntl, b.vpid_fd, 0 /* F_DUPFD */, (long)b.cloak_base);
        if (nf >= 0) {
            pc_sys1(__NR_close, b.vpid_fd);
            b.vpid_fd = (int)nf;
            g_pc.vpid_fd = (int)nf;
        }
    }
    g_pc.filter_on = !b.nofilter;
    g_pc.debuggable = b.debuggable;
    g_pc.self_slot = -1;
    g_pc.host_uid = (uint32_t)pc_sys0(__NR_getuid);

    if (b.vpid_fd >= 0) {
        size_t tsz = (sizeof(pc_vpid_table_t) + g_pc_host_page_size - 1) & ~(g_pc_host_page_size - 1);
        long m = pc_sys6(__NR_mmap, 0, tsz, PROT_READ | PROT_WRITE, MAP_SHARED, b.vpid_fd, 0);
        if (!pc_is_err(m)) {
            g_pc.vpid = (pc_vpid_table_t *)m;
            int32_t pid = (int32_t)pc_sys0(__NR_getpid);
            int slot = pc_vpid_find_host(g_pc.vpid, pid);
            if (slot < 0) {
                /* 首次启动：监督进程预留的槽位，host_pid 尚未写入 */
                for (uint32_t s = 0; s < PC_VPID_SLOTS; s++)
                    if (atomic_load(&g_pc.vpid->e[s].state) == PC_VP_RESERVED && g_pc.vpid->e[s].vpid == 1) {
                        slot = (int)s;
                        pc_vpid_publish(g_pc.vpid, slot, 1, pid, pc_host_starttime(pid));
                        break;
                    }
            }
            g_pc.self_slot = slot;
            if (slot >= 0) {
                /* 记录 Guest 可执行路径与 argv，供 /proc/<vpid>/cmdline、exe 合成 */
                char *dst = g_pc.vpid->e[slot].guest_exe;
                pc_sb_t sb;
                pc_sb_init(&sb, dst, sizeof g_pc.vpid->e[slot].guest_exe);
                pc_sb_str(&sb, b.target);
                pc_sb_mem(&sb, "", 1);
                for (int j = 0; j < b.argc; j++) {
                    size_t l = strlen(b.argv[j]);
                    if (sb.len + l + 2 >= sizeof g_pc.vpid->e[slot].guest_exe) break;
                    pc_sb_mem(&sb, b.argv[j], l);
                    pc_sb_mem(&sb, "", 1);
                }
            }
        }
    }
    pc_cred_from_slot();
    pc_overlay_init();
    pc_ksu_init();
    pc_meta_init();

    /* ---- 先装 handler，再装过滤器（已继承则不重复安装） ---- */
    if (pc_sigsys_install() != 0) die(120);
    if (!b.nofilter && !b.inherited) {
        if (pc_filter_install() != 0) die(119);
    }

    /* ---- 装载目标 ELF 与解释器 ---- */
    long fd = ulx_open_guest(&b, b.target);
    if (fd < 0) die(127);
    pc_ulx_image_t exe, interp;
    pc_err_t mr = pc_ulx_map((int)fd, &exe);
    if (mr != PC_OK) {
        if (mr == PC_E_ALIGN) {
            static const char pfx[] = "ulx: PC_E_ALIGN: ";
            pc_sys3(__NR_write, 2, pfx, sizeof pfx - 1);
            pc_sys3(__NR_write, 2, b.target, strlen(b.target));
            pc_sys3(__NR_write, 2, "\n", 1);
        }
        die(126);
    }
    pc_sys1(__NR_close, fd);
    int has_interp = 0;
    long ir = ulx_load_interp(&b, &exe, &interp, &has_interp);
    if (ir != 0) {
        if (ir == PC_E_ALIGN) {
            static const char pfx[] = "ulx: PC_E_ALIGN: ";
            pc_sys3(__NR_write, 2, pfx, sizeof pfx - 1);
            pc_sys3(__NR_write, 2, exe.interp, strlen(exe.interp));
            pc_sys3(__NR_write, 2, "\n", 1);
        }
        die(126);
    }

    pc_ulx_req_t req;
    memset(&req, 0, sizeof req);
    req.guest_root = b.root;
    req.guest_path = b.execfn ? b.execfn : b.target;
    req.argv = b.argv;
    req.envp = b.envp;
    req.vpid_fd = b.vpid_fd;
    req.cloak_base = b.cloak_base;
    void *nsp = pc_ulx_build_stack(&req, &exe, has_interp ? &interp : 0);
    if (!nsp) die(126);
    uintptr_t entry = has_interp ? interp.entry : exe.entry;
    pc_ulx_enter(nsp, entry);
}
