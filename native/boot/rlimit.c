/* PhantomCore M1: 把 RLIMIT_NOFILE 软限提到硬限 */
#include <sys/resource.h>

void boot_rlimit(void) {
    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) != 0) return;
    if (rl.rlim_cur < rl.rlim_max) {
        rl.rlim_cur = rl.rlim_max;
        setrlimit(RLIMIT_NOFILE, &rl);
    }
}
