/* PhantomCore Phase 4 (M4-0b): Guest 侧 AC-402 冻结/唤醒验证夹具
 * 用法：pc_freeze_test --mode=worker [--sec <秒数，默认 30>]
 * 作用：持续消耗适量 CPU 以产生可观测的 /proc/<pid>/stat ticks 增量，便于验证 SIGSTOP 后 delta_ticks == 0。
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

int main(int argc, char **argv) {
    const char *mode = "worker";
    uint32_t sec = 30u;
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], "--mode=", 7) == 0) {
            mode = argv[i] + 7;
        } else if (strcmp(argv[i], "--sec") == 0 && i + 1 < argc) {
            sec = (uint32_t)strtoul(argv[++i], NULL, 10);
        }
    }
    if (strcmp(mode, "worker") != 0) {
        fprintf(stderr, "usage: pc_freeze_test --mode=worker [--sec N]\n");
        return 2;
    }
    if (sec == 0u || sec > 300u) sec = 30u;

    uint64_t start = mono_ms();
    uint64_t end = start + (uint64_t)sec * 1000u;
    volatile uint64_t acc = 0u;
    uint64_t rounds = 0u;

    printf("FREEZE_WORKER_START pid=%d sec=%u\n", (int)getpid(), sec);
    fflush(stdout);

    /* 每轮执行确定性忙等待，保证被 SIGSTOP 冻结期间 utime+stime 停止增长 */
    while (mono_ms() < end) {
        for (uint32_t j = 0; j < 200000u; j++) {
            acc = acc * 6364136223846793005ull + 1442695040888963407ull + j;
        }
        rounds++;
        if ((rounds % 100u) == 0u) {
            struct timespec ts = { 0, 1000000 }; /* 1ms 轻量让出调度片 */
            nanosleep(&ts, NULL);
        }
    }

    printf("FREEZE_WORKER_DONE pid=%d rounds=%llu acc=%llu elapsed_ms=%llu\n",
           (int)getpid(),
           (unsigned long long)rounds,
           (unsigned long long)acc,
           (unsigned long long)(mono_ms() - start));
    fflush(stdout);
    return 0;
}
