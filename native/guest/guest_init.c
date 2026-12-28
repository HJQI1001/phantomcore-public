/* PhantomCore M7: guest_init（虚拟 PID 1）。
 * 启动链：linkerconfig -> servicemanager -> pc_testservice -> sh。
 * sh 的 stdin/stdout 由监督进程用管道连接；sh 退出后重启。
 * 参数：guest_init --nonce=<nonce>（本次启动随机 nonce，用于就绪行） */
#define _GNU_SOURCE /* setresuid、setresgid */
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include "guest_common.h"
#include "pc/pc_poly.h"

static pid_t spawn(char *const argv[], char *const envp[]) {
    pid_t p = fork();
    if (p == 0) {
        execve(argv[0], argv, envp);
        fprintf(stderr, "guest_init: exec %s failed: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    return p;
}

int main(int argc, char **argv) {
    const char *nonce = argc > 1 ? argv[1] : "none";
    /* 监督进程传的是 --nonce=<hex>，就绪行只能带 <hex>（init_main.c 按 "PC_READY nonce=<hex>" 匹配） */
    if (strncmp(nonce, "--nonce=", 8) == 0) nonce += 8;
    if (getpid() != 1) fprintf(stderr, "guest_init: warning pid=%d (expected vpid 1)\n", getpid());

    /* dumpsys pc.test 要带本次启动的 nonce，服务进程也需要这个环境变量 */
    static char nonce_env[64];
    snprintf(nonce_env, sizeof nonce_env, PC_POLY_ENV_NONCE "=%s", nonce);
    char *envp[] = {
        "PATH=/system/bin:/system/xbin",
        "HOME=/data/local/tmp",
        "TMPDIR=/data/local/tmp",
        "ANDROID_ROOT=/system",
        "ANDROID_DATA=/data",
        nonce_env,
        0
    };

    /* 1. linkerconfig 生成 /linkerconfig/ld.config.txt */
    {
        char *av[] = { "/apex/com.android.runtime/bin/linkerconfig", "--target", "/linkerconfig", 0 };
        pid_t p = spawn(av, envp);
        int st = 0;
        if (p > 0) waitpid(p, &st, 0);
        printf("guest_init: linkerconfig status=%d\n", st);
    }

    /* 2. servicemanager */
    pid_t sm = -1;
    {
        char *av[] = { "/system/bin/servicemanager", 0 };
        sm = spawn(av, envp);
        printf("guest_init: servicemanager pid=%d\n", sm);
    }
    usleep(500 * 1000);

    /* 3. pc_testservice */
    {
        char *av[] = { "/data/local/tmp/pc_testservice", 0 };
        pid_t p = spawn(av, envp);
        printf("guest_init: pc_testservice pid=%d\n", p);
    }
    usleep(500 * 1000);

    /* 3b. pc_codecd（M2-3a Codec2 代理组件，向 servicemanager 注册 pc.media.c2proxy） */
    if (access("/data/local/tmp/pc_codecd", X_OK) == 0) {
        char *av[] = { "/data/local/tmp/pc_codecd", 0 };
        pid_t p = spawn(av, envp);
        printf("guest_init: pc_codecd pid=%d\n", p);
        usleep(100 * 1000);
    }

    /* 4. sh：循环拉起，打印带 nonce 的就绪行 */
    fflush(stdout);
    for (;;) {
        pid_t sh = fork();
        if (sh == 0) {
            char ps1[64];
            snprintf(ps1, sizeof ps1, "PC_READY nonce=%s", nonce);
            setenv(PC_POLY_ENV_NONCE, nonce, 1);
            char *av[] = { "/system/bin/sh", 0 };
            /* 就绪行先输出，再进入交互式读取 stdin */
            printf("%s\n", ps1);
            fflush(stdout);
            /* 降到 shell 身份（AC-07：id 报 uid=2000(shell)）。只改引擎记账的虚拟 uid/gid；
             * 顺序必须先组后用户。失败就不启动 sh，避免以 uid 0 静默运行。 */
            if (setresgid(2000, 2000, 2000) || setresuid(2000, 2000, 2000)) {
                fprintf(stderr, "guest_init: drop to shell failed: %s\n", strerror(errno));
                _exit(126);
            }
            execve(av[0], av, envp);
            _exit(127);
        }
        int st = 0;
        pid_t r;
        while ((r = waitpid(-1, &st, 0)) > 0) {
            if (r == sh) break;
        }
        if (sh < 0) sleep(1);
        usleep(200 * 1000);
    }
    return 0;
}
