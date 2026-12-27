/* PhantomCore Guest 测试程序公共辅助（运行在 Guest 内，使用 bionic） */
#ifndef PC_GUEST_COMMON_H
#define PC_GUEST_COMMON_H
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/auxv.h>
#include <time.h>
#include <unistd.h>

/* 内联 svc #0 发起系统调用（绕过 libc，验证 SIGSYS 兜底） */
static inline long pc_raw_svc(long nr, long a0, long a1, long a2, long a3, long a4, long a5) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    register long x4 __asm__("x4") = a4;
    register long x5 __asm__("x5") = a5;
    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
                     : "memory", "cc");
    return x0;
}

static inline uint64_t pc_mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* 使用单调时钟绝对截止时间休眠，自动重试 EINTR 防止节拍漂移 */
static inline void pc_sleep_until_mono_ns(uint64_t deadline_ns) {
    struct timespec ts;
    ts.tv_sec = (time_t)(deadline_ns / 1000000000ull);
    ts.tv_nsec = (long)(deadline_ns % 1000000000ull);
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {}
}

/* 解析 "--key value" 或 "--key=value" */
static inline long pc_arg_long(int argc, char **argv, const char *key, long def) {
    size_t kl = strlen(key);
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], key, kl) == 0) {
            if (argv[i][kl] == '=') return strtol(argv[i] + kl + 1, 0, 10);
            if (argv[i][kl] == 0 && i + 1 < argc) return strtol(argv[i + 1], 0, 10);
        }
    }
    return def;
}
static inline int pc_arg_flag(int argc, char **argv, const char *key) {
    for (int i = 1; i < argc; i++) if (strcmp(argv[i], key) == 0) return 1;
    return 0;
}
#endif
