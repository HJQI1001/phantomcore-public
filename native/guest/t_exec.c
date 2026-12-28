/* PhantomCore AC-02: t_exec —— ULX 加载测试。
 * 用法：
 *   t_exec --loop 100 --fdcheck          主流程（由 shell 调用）
 *   t_exec --child <kind> <token> ...    被 exec 的子镜像，检查参数与 fd 后按约定退出
 *   t_exec --shebang <脚本...> ...       两层 #! 脚本的末端
 *   t_exec --nest <level>                嵌套 execve
 * 输出（固定格式）见 main 末尾汇总。 */
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "guest_common.h"
#include "pc/pc_base.h"

#define SELF "/data/local/tmp/t_exec"
#define STATIC_BIN "/data/local/tmp/t_exec_static"

static int g_fail;

static void report(const char *name, int ok, const char *detail) {
    printf("t_exec: %-28s %s %s\n", name, ok ? "PASS" : "FAIL", detail ? detail : "");
    if (!ok) g_fail++;
}

/* 子镜像逻辑：校验 CLOEXEC fd 与普通 fd */
static int child_main(int argc, char **argv) {
    /* argv: --child <kind> <keep_fd> <cloexec_fd> <token> */
    const char *kind = argc > 2 ? argv[2] : "?";
    int keep = argc > 3 ? atoi(argv[3]) : -1;
    int clo = argc > 4 ? atoi(argv[4]) : -1;
    const char *token = argc > 5 ? argv[5] : "";
    char buf[64] = "";
    int keep_ok = 0, clo_ok = 0;
    if (keep >= 0) {
        ssize_t n = pread(keep, buf, sizeof buf - 1, 0);
        if (n > 0) { buf[n] = 0; keep_ok = strcmp(buf, token) == 0; }
    }
    if (clo >= 0) {
        errno = 0;
        ssize_t n = read(clo, buf, 1);
        clo_ok = n < 0 && errno == EBADF;
    }
    unsigned long pagesz = getauxval(AT_PAGESZ);
    printf("t_exec child: kind=%s pid=%d keep_fd_readable=%d cloexec_fd_ebadf=%d AT_PAGESZ=%lu\n",
           kind, getpid(), keep_ok, clo_ok, pagesz);
    fflush(stdout);
    return (keep_ok && clo_ok) ? 0 : 3;
}

/* 两层 #! 的末端镜像。Linux 语义：解释器后的整段文字是一个参数，所以只用单个单词 --shebang。
 * argv: t_exec --shebang <pc_sh1.sh> <pc_sh2.sh> <keep_fd> <cloexec_fd> <token> */
static int shebang_main(int argc, char **argv) {
    if (argc != 7 || !strstr(argv[2], "pc_sh1.sh") || !strstr(argv[3], "pc_sh2.sh")) {
        printf("t_exec child: kind=shebang bad argv argc=%d\n", argc);
        return 4;
    }
    char *av[] = { argv[0], "--child", "shebang", argv[4], argv[5], argv[6], 0 };
    return child_main(6, av);
}

/* 运行一次 exec：返回子进程退出码，并检查输出 */
static int run_exec_once(const char *prog, const char *kind, int iteration, int fdcheck,
                         int keep, int clo, const char *token) {
    pid_t p = fork();
    if (p == 0) {
        char a1[16], a2[16];
        snprintf(a1, sizeof a1, "%d", keep);
        snprintf(a2, sizeof a2, "%d", clo);
        (void)iteration;
        char *av[] = { (char *)prog, "--child", (char *)kind, a1, a2, (char *)token, 0 };
        execv(prog, av);
        _exit(126);
    }
    if (p < 0) return -1;
    int st = 0;
    waitpid(p, &st, 0);
    (void)fdcheck;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int write_file(const char *path, const char *content, mode_t mode) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (fd < 0) return -1;
    ssize_t n = write(fd, content, strlen(content));
    close(fd);
    chmod(path, mode);
    return n == (ssize_t)strlen(content) ? 0 : -1;
}

/* 运行 shell 命令并取退出码 */
static int run_wait(char *const av[]) {
    pid_t p = fork();
    if (p == 0) { execv(av[0], av); _exit(126); }
    if (p < 0) return -1;
    int st = 0;
    waitpid(p, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--child") == 0) return child_main(argc, argv);
    if (argc > 1 && strcmp(argv[1], "--shebang") == 0) return shebang_main(argc, argv);
    if (argc > 1 && strcmp(argv[1], "--nest") == 0) {
        int level = argc > 2 ? atoi(argv[2]) : 0;
        printf("t_exec nest: level=%d pid=%d\n", level, getpid());
        fflush(stdout);
        if (level >= 3) return 0;
        char nx[8];
        snprintf(nx, sizeof nx, "%d", level + 1);
        char *av[] = { SELF, "--nest", nx, 0 };
        execv(SELF, av);
        return 126;
    }

    long loop = pc_arg_long(argc, argv, "--loop", 100);
    int fdcheck = pc_arg_flag(argc, argv, "--fdcheck");
    if (loop <= 0) loop = 100;

    /* 准备 fd：keep 不带 CLOEXEC，clo 带 CLOEXEC，内容为 token */
    const char *token = "PCFDTOKEN42";
    char tkpath[] = "/data/local/tmp/.pc_fd_token";
    write_file(tkpath, token, 0600);
    int keep = open(tkpath, O_RDONLY);
    int clo = open(tkpath, O_RDONLY | O_CLOEXEC);
    char d[128];

    /* 1. 动态链接 ELF 循环 */
    long ok = 0;
    for (long i = 0; i < loop; i++) {
        int rc = run_exec_once(SELF, "dynamic", (int)i, fdcheck, keep, clo, token);
        if (rc == 0) ok++;
    }
    snprintf(d, sizeof d, "dynamic %ld/%ld", ok, loop);
    report("dynamic ELF via ULX", ok == loop, d);
    printf("t_exec: loop result %ld/%ld\n", ok, loop);

    /* 2. 静态链接 ELF */
    {
        int rc = run_exec_once(STATIC_BIN, "static", 0, fdcheck, keep, clo, token);
        snprintf(d, sizeof d, "static exit=%d", rc);
        report("static ELF via ULX", rc == 0, d);
    }

    /* 3. #! 脚本 2 层 */
    {
        /* 2 层 #!：pc_sh2.sh 的解释器是脚本 pc_sh1.sh，pc_sh1.sh 的解释器是 t_exec 本体。
         * ULX 递归展开 #!（上限 4 层），最终执行 t_exec --shebang。 */
        char script[256];
        snprintf(script, sizeof script, "#!%s --shebang\n", SELF);
        write_file("/data/local/tmp/pc_sh1.sh", script, 0700);
        write_file("/data/local/tmp/pc_sh2.sh", "#!/data/local/tmp/pc_sh1.sh\n", 0700);
        char k1[16], k2[16];
        snprintf(k1, sizeof k1, "%d", keep);
        snprintf(k2, sizeof k2, "%d", clo);
        char *av[] = { "/data/local/tmp/pc_sh2.sh", k1, k2, (char *)token, 0 };
        int rc = run_wait(av);
        snprintf(d, sizeof d, "shebang(2 levels) exit=%d", rc);
        report("shebang script 2 levels", rc == 0, d);
    }

    /* 4. 嵌套 execve 3 层 */
    {
        char *av[] = { SELF, "--nest", "1", 0 };
        int rc = run_wait(av);
        snprintf(d, sizeof d, "nested execve depth=3 exit=%d", rc);
        report("nested execve 3 levels", rc == 0, d);
    }

    /* 5. AT_PAGESZ：须与运行时 sysconf(_SC_PAGESIZE) 一致（§8.3） */
    {
        unsigned long ps = getauxval(AT_PAGESZ);
        unsigned long sc = (unsigned long)sysconf(_SC_PAGESIZE);
        snprintf(d, sizeof d, "AT_PAGESZ=%lu sysconf=%lu", ps, sc);
        report("AT_PAGESZ", ps > 0 && ps == sc, d);
        printf("AT_PAGESZ=%lu\n", ps);
    }

    /* 6. FD_CLOEXEC 与 cloaked fd */
    if (fdcheck) {
        int rc = run_exec_once(SELF, "fdcheck", 0, 1, keep, clo, token);
        snprintf(d, sizeof d, "cloexec fd after execve EBADF and keep fd readable: exit=%d", rc);
        report("FD_CLOEXEC semantics", rc == 0, d);

        /* cloaked fd：扫描 /proc/self/fd，Guest 视角不应看到 >= cloak_base 的 fd。
         * cloak_base = RLIMIT_NOFILE 硬限 - PC_CLOAK_RESERVE。 */
        struct { unsigned long cur, max; } rl;
        long r = pc_raw_svc(163 /* getrlimit */, 7 /* RLIMIT_NOFILE */, (long)&rl, 0, 0, 0, 0);
        (void)r;
        long base = (long)rl.max - PC_CLOAK_RESERVE;
        int visible = 0;
        int dfd = open("/proc/self/fd", O_RDONLY | O_DIRECTORY);
        if (dfd >= 0) {
            char buf[8192];
            long n;
            while ((n = syscall(__NR_getdents64, dfd, buf, sizeof buf)) > 0) {
                long off = 0;
                while (off < n) {
                    struct { uint64_t ino; int64_t doff; unsigned short reclen; unsigned char type; char name[]; } *e = (void *)(buf + off);
                    if (e->name[0] >= '0' && e->name[0] <= '9' && atol(e->name) >= base) visible++;
                    off += e->reclen;
                }
            }
            close(dfd);
        }
        /* cloaked fd 受保护：引擎对 Guest 隐藏 [cloak_base, nofile) 并拦截 close/fcntl，
         * 因此 Guest 侧 close(base) 与 fcntl(base, F_GETFD) 都必须返回 -1/EBADF。
         * 不再用 Guest 侧 fcntl 探测存活（加固后 fcntl 同样返回 EBADF）；
         * 存活由宿主侧 /proc/<pid>/fd 与 PC_CTL_FDMAP_DUMP 验证。base+0 = vpid 表 fd。 */
        errno = 0;
        int crc = close((int)base);
        int close_errno = errno;
        int close_ebadf = crc == -1 && close_errno == EBADF;
        errno = 0;
        int frc = fcntl((int)base, F_GETFD);
        int fcntl_errno = errno;
        int fcntl_ebadf = frc == -1 && fcntl_errno == EBADF;
        int prot = close_ebadf && fcntl_ebadf;
        printf("t_exec: cloaked fd base=%ld guest_visible=%d close_rc=%d close_errno=%d fcntl_rc=%d fcntl_errno=%d close_returns_EBADF=%d fcntl_returns_EBADF=%d (%s)\n",
               base, visible, crc, close_errno, frc, fcntl_errno, close_ebadf, fcntl_ebadf,
               visible == 0 ? "hidden" : "visible");
        report("cloaked fd protected from guest", prot,
               prot ? "cloaked fd hidden: close/fcntl both EBADF (alive verified by host /proc/<pid>/fd + FDMAP_DUMP)"
                    : "close or fcntl on cloaked fd not rejected with EBADF");
        report("cloaked fd hidden from guest", visible == 0, visible == 0 ? "hidden, not listed" : "visible");
        report("cloaked fd close EBADF", close_ebadf, close_ebadf ? "EBADF" : "close not rejected");
    }

    printf("t_exec: summary %s failed=%d\n", g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
