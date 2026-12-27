/* PhantomCore AC-05: t_vpid —— fork/exec/wait/kill 与 vpid 翻译压力测试。
 * 用法：t_vpid --n 1000
 * 组成：exec 500、posix_spawn 100、孤儿 50，其余普通 fork/exit；并检查 kill/wait 命中。
 * 输出：
 *   t_vpid: self pid=<vpid> ppid=<vpid>
 *   t_vpid: fork_exit=<n> exec=<n> spawn=<n> orphan=<n>
 *   t_vpid: summary n=<n> ok=<n> failed=<n> mismatch=<n> result=<PASS|FAIL> */
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include "guest_common.h"

extern char **environ;

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--exit") == 0) return argc > 2 ? atoi(argv[2]) : 0;
    long n = pc_arg_long(argc, argv, "--n", 1000);
    if (n <= 0) n = 1000;
    long n_exec = n / 2, n_spawn = n / 10, n_orphan = n / 20;
    long n_plain = n - n_exec - n_spawn - n_orphan;
    long ok = 0, failed = 0, mismatch = 0;
    long c_plain = 0, c_exec = 0, c_spawn = 0, c_orphan = 0;

    printf("t_vpid: self pid=%d ppid=%d\n", getpid(), getppid());

    /* 普通 fork/exit，waitpid 校验返回 pid 与退出码 */
    for (long i = 0; i < n_plain; i++) {
        pid_t p = fork();
        if (p == 0) _exit((int)(i % 100));
        if (p < 0) { failed++; continue; }
        int st = 0;
        pid_t r = waitpid(p, &st, 0);
        if (r == p && WIFEXITED(st) && WEXITSTATUS(st) == (int)(i % 100)) { ok++; c_plain++; }
        else { failed++; mismatch++; }
    }
    /* exec */
    for (long i = 0; i < n_exec; i++) {
        pid_t p = fork();
        if (p == 0) {
            char code[8];
            snprintf(code, sizeof code, "%d", (int)(i % 100));
            execl("/data/local/tmp/t_vpid", "t_vpid", "--exit", code, (char *)0);
            _exit(126);
        }
        if (p < 0) { failed++; continue; }
        int st = 0;
        pid_t r = waitpid(p, &st, 0);
        if (r == p && WIFEXITED(st) && WEXITSTATUS(st) == (int)(i % 100)) { ok++; c_exec++; }
        else { failed++; mismatch++; }
    }
    /* posix_spawn */
    for (long i = 0; i < n_spawn; i++) {
        pid_t p = -1;
        char code[8];
        snprintf(code, sizeof code, "%d", (int)(i % 100));
        char *av[] = { "t_vpid", "--exit", code, 0 };
        if (posix_spawn(&p, "/data/local/tmp/t_vpid", 0, 0, av, environ) != 0) { failed++; continue; }
        int st = 0;
        pid_t r = waitpid(p, &st, 0);
        if (r == p && WIFEXITED(st) && WEXITSTATUS(st) == (int)(i % 100)) { ok++; c_spawn++; }
        else { failed++; mismatch++; }
    }
    /* 孤儿：子进程再 fork 孙进程后立即退出，孙进程由 init/subreaper 回收 */
    for (long i = 0; i < n_orphan; i++) {
        pid_t p = fork();
        if (p == 0) {
            pid_t g = fork();
            if (g == 0) { usleep(20 * 1000); _exit(0); }
            _exit(g > 0 ? 0 : 1);
        }
        if (p < 0) { failed++; continue; }
        int st = 0;
        pid_t r = waitpid(p, &st, 0);
        if (r == p && WIFEXITED(st) && WEXITSTATUS(st) == 0) { ok++; c_orphan++; }
        else { failed++; mismatch++; }
    }
    /* kill 命中：不存在的 vpid 返回 ESRCH；kill 自己 pid 0 信号成功 */
    {
        errno = 0;
        int r = kill(0x3fffffff, 0);
        int good = r == -1 && errno == ESRCH;
        printf("t_vpid: kill nonexistent vpid -> %s\n", good ? "ESRCH ok" : "unexpected");
        if (!good) { failed++; mismatch++; }
        if (kill(getpid(), 0) == 0) printf("t_vpid: kill self ok\n"); else { failed++; }
    }
    usleep(300 * 1000); /* 等孤儿被回收 */

    printf("t_vpid: fork_exit=%ld exec=%ld spawn=%ld orphan=%ld\n", c_plain, c_exec, c_spawn, c_orphan);
    printf("t_vpid: summary n=%ld ok=%ld failed=%ld mismatch=%ld result=%s\n", n, ok, failed, mismatch,
           failed == 0 ? "PASS" : "FAIL");
    return failed == 0 ? 0 : 1;
}
