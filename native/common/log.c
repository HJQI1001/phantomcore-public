/* PhantomCore: 日志双写（logcat + files/logs 下文件） */
#include <android/log.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int g_log_fd = -1;

void pc_log_open_file(const char *path) {
    if (g_log_fd >= 0) close(g_log_fd);
    g_log_fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
}

void pc_log(int prio, const char *tag, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= sizeof buf - 1) n = (int)sizeof buf - 2;
    buf[n] = '\n';
    __android_log_write(prio, tag, buf);
    if (g_log_fd >= 0) {
        char line[1100];
        int m = snprintf(line, sizeof line, "%s: ", tag);
        if (m > 0) (void)!write(g_log_fd, line, (size_t)m);
        (void)!write(g_log_fd, buf, (size_t)n + 1);
    }
}
