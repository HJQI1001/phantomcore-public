/* PhantomCore M1: /dev/socket/logdw 接收端 -> files/logs/guest.log（代替 logd）。
 * bionic liblog 以 SOCK_DGRAM 向 /dev/log/logdw（即 /dev/socket/logdw）发送日志，
 * 格式：android_log_header_t(11 字节) + priority(1) + tag\0 + message\0。 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include "boot_priv.h"

static int g_sock = -1;
static int g_out = -1;

int boot_logsink_fd(void) { return g_sock; }

int boot_logsink_init(void) {
    char path[512], gs[480];
    snprintf(gs, sizeof gs, "%s/gs", g_boot.run);
    mkdir(gs, 0700);
    snprintf(path, sizeof path, "%s/logdw", gs);
    unlink(path);
    g_sock = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (g_sock < 0) return -1;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path);
    if (bind(g_sock, (struct sockaddr *)&sa, sizeof sa) != 0) return -1;
    chmod(path, 0666);
    snprintf(path, sizeof path, "%s/guest.log", g_boot.logs);
    g_out = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    return g_out < 0 ? -1 : 0;
}

void boot_logsink_read(void) {
    unsigned char buf[8192];
    for (;;) {
        ssize_t n = recv(g_sock, buf, sizeof buf - 1, 0);
        if (n <= 0) return;
        if (n < 12 || g_out < 0) continue;
        buf[n] = 0;
        unsigned char prio = buf[11];
        const char *tag = (const char *)buf + 12;
        size_t tl = strnlen(tag, (size_t)n - 12);
        const char *msg = tag + tl + 1;
        size_t ml = msg < (const char *)buf + n ? strnlen(msg, (size_t)((const char *)buf + n - msg)) : 0;
        static const char lv[] = "??VDIWEF";
        char line[8300];
        int m = snprintf(line, sizeof line, "%c/%.*s: %.*s\n", prio < 8 ? lv[prio] : '?',
                         (int)tl, tag, (int)ml, msg);
        if (m > 0) (void)!write(g_out, line, (size_t)m);
    }
}
