/* PhantomCore: 属性区 + property_service 的宿主单测
 * 直接编译 boot/props.c：客户端进程走 AF_UNIX 协议 setprop，再以只读映射读回属性区。 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <linux/futex.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "../boot/boot_priv.h"

boot_cfg_t g_boot;

static int g_fail;
#define CHECK(c, m) do { if (c) printf("  ok   %s\n", m); else { printf("  FAIL %s\n", m); g_fail++; } } while (0)

static void put_file(const char *rel, const char *text) {
    char p[900];
    snprintf(p, sizeof p, "%s/%s", g_boot.root, rel);
    for (char *s = p + strlen(g_boot.root) + 1; (s = strchr(s, '/')) != 0; s++) { *s = 0; mkdir(p, 0700); *s = '/'; }
    FILE *f = fopen(p, "w");
    if (!f) { perror(p); exit(1); }
    fputs(text, f);
    fclose(f);
}

static const uint8_t *map_area(const char *ctx) {
    char p[900];
    snprintf(p, sizeof p, "%s/props/__properties__/%s", g_boot.run, ctx);
    int fd = open(p, O_RDONLY);
    if (fd < 0) return 0;
    struct stat st;
    fstat(fd, &st);
    void *m = mmap(0, (size_t)st.st_size, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    return m == MAP_FAILED ? 0 : m;
}

/* 按 bionic 的字典树布局查找，返回 prop_info 指针 */
static const uint8_t *lookup(const uint8_t *area, const char *name) {
    const uint8_t *data = area + 128;
    uint32_t cur = 0;
    for (const char *rem = name;;) {
        const char *sep = strchr(rem, '.');
        uint32_t len = sep ? (uint32_t)(sep - rem) : (uint32_t)strlen(rem);
        uint32_t n = __atomic_load_n((const uint32_t *)(data + cur + 16), __ATOMIC_ACQUIRE); /* children */
        for (;;) {
            if (!n) return 0;
            const uint32_t *b = (const uint32_t *)(data + n);
            const char *bn = (const char *)(data + n + 20);
            int r = len < b[0] ? -1 : len > b[0] ? 1 : strncmp(rem, bn, len);
            if (!r) break;
            n = r < 0 ? b[2] : b[3];
        }
        cur = n;
        if (!sep) break;
        rem = sep + 1;
    }
    uint32_t pi = *(const uint32_t *)(data + cur + 4);
    return pi ? data + pi : 0;
}

static const char *value_of(const uint8_t *area, const char *name) {
    const uint8_t *pi = area ? lookup(area, name) : 0;
    return pi ? (const char *)pi + 4 : "<none>";
}

static int svc_connect(void) {
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    snprintf(sa.sun_path, sizeof sa.sun_path, "%.80s/gs/property_service", g_boot.run);
    if (connect(s, (struct sockaddr *)&sa, sizeof sa)) { perror("connect"); exit(1); }
    return s;
}

static int32_t set2(const char *name, const char *value) {
    int s = svc_connect();
    uint32_t cmd = 0x00020001u, nl = (uint32_t)strlen(name), vl = (uint32_t)strlen(value);
    int32_t res = -1;
    send(s, &cmd, 4, 0); send(s, &nl, 4, 0); send(s, name, nl, 0); send(s, &vl, 4, 0); send(s, value, vl, 0);
    if (recv(s, &res, 4, MSG_WAITALL) != 4) res = -1;
    close(s);
    return res;
}

static void set_legacy(const char *name, const char *value) {
    int s = svc_connect();
    struct { uint32_t cmd; char name[32]; char value[92]; } m;
    memset(&m, 0, sizeof m);
    m.cmd = 1;
    snprintf(m.name, sizeof m.name, "%s", name);
    snprintf(m.value, sizeof m.value, "%s", value);
    send(s, &m, sizeof m, 0);
    char c;
    (void)!recv(s, &c, 1, 0); /* 等服务端关闭连接 */
    close(s);
}

static int client(void) {
    const uint8_t *sm = map_area("u:object_r:servicemanager_prop:s0");
    const uint8_t *def = map_area("u:object_r:default_prop:s0");
    const uint8_t *serial = map_area("properties_serial");
    CHECK(sm && def && serial, "guest can mmap areas read-only");
    CHECK(map_area("u:object_r:log_prop:s0") != 0, "empty context area pre-created");
    CHECK(!strcmp(value_of(def, "ro.property_service.version"), "2"), "ro.property_service.version=2");

    /* 模拟 WaitForProperty：另一个进程在全局序号上 futex 等待 */
    const uint32_t *gs = (const uint32_t *)serial + 1;
    uint32_t before = __atomic_load_n(gs, __ATOMIC_ACQUIRE);
    pid_t w = fork();
    if (w == 0) {
        struct timespec ts = { 5, 0 };
        long r = syscall(SYS_futex, gs, FUTEX_WAIT, before, &ts, 0, 0);
        _exit(r == 0 || __atomic_load_n(gs, __ATOMIC_ACQUIRE) != before ? 0 : 1);
    }
    usleep(100 * 1000);
    CHECK(set2("servicemanager.ready", "true") == 0, "SETPROP2 servicemanager.ready=true -> 0");
    int st = 0;
    waitpid(w, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "futex waiter on global serial woken");
    CHECK(!strcmp(value_of(sm, "servicemanager.ready"), "true"), "existing mapping sees value immediately");

    const uint8_t *pi = lookup(sm, "servicemanager.ready");
    uint32_t s1 = pi ? *(const uint32_t *)pi : 0;
    CHECK(set2("servicemanager.ready", "false") == 0, "update existing property");
    uint32_t s2 = pi ? *(const uint32_t *)pi : 0;
    CHECK(!strcmp(value_of(sm, "servicemanager.ready"), "false") && s2 != s1 && !(s2 & 1) && (s2 >> 24) == 5,
          "in-place update: serial changed, clean, length=5");

    set_legacy("debug.legacy.key", "v1");
    CHECK(!strcmp(value_of(def, "debug.legacy.key"), "v1"), "legacy SETPROP");

    CHECK(set2("ro.debuggable", "1") == 0x0B, "ro.* cannot be overwritten");
    CHECK(set2("ctl.start", "x") == 0x20, "ctl.* refused");
    CHECK(set2("bad..name", "x") == 0x10, "invalid name refused");
    char big[100];
    memset(big, 'a', 92);
    big[92] = 0;
    CHECK(set2("debug.big", big) == 0x14, "value >= 92 refused");
    return g_fail ? 1 : 0;
}

int main(void) {
    setvbuf(stdout, 0, _IONBF, 0);
    char tmp[] = "/tmp/pcprops.XXXXXX";
    char alt[128];
    const char *base = tmp;
    if (!mkdtemp(tmp)) {
        snprintf(alt, sizeof alt, "/data/local/tmp/pcprops-%ld", (long)getpid());
        if (mkdir(alt, 0700) != 0) return 1;
        base = alt;
    }
    snprintf(g_boot.root, sizeof g_boot.root, "%s/root", base);
    snprintf(g_boot.run, sizeof g_boot.run, "%s/run", base);
    mkdir(g_boot.root, 0700);
    mkdir(g_boot.run, 0700);
    put_file("system/etc/selinux/plat_property_contexts",
             "* u:object_r:default_prop:s0\n"
             "servicemanager.ready u:object_r:servicemanager_prop:s0 exact bool\n"
             "log. u:object_r:log_prop:s0\n");
    put_file("system/build.prop", "ro.build.version.sdk=34\n");

    CHECK(boot_props_init() == 0, "boot_props_init");
    CHECK(boot_props_init() == 0, "boot_props_init again (guest restart)");
    CHECK(boot_propsvc_init() == 0, "property_service listen");

    pid_t c = fork();
    if (c == 0) _exit(client());
    int st = 0;
    while (waitpid(c, &st, WNOHANG) == 0) {
        struct pollfd pf = { boot_propsvc_fd(), POLLIN, 0 };
        if (poll(&pf, 1, 20) > 0) boot_propsvc_read();
    }
    if (!WIFEXITED(st) || WEXITSTATUS(st)) g_fail++;

    /* M3-1c: 验证 boot_prop_reset 可原地更新 ro.* 属性，且不破坏普通 setprop 的只读语义 */
    const uint8_t *def_map = map_area("u:object_r:default_prop:s0");
    CHECK(def_map != 0, "default_prop map for resetprop check");
    CHECK(boot_prop_reset("ro.debuggable", "1") == 0, "boot_prop_reset ro.debuggable=1");
    char got_val[64];
    CHECK(boot_prop_get("ro.debuggable", got_val, sizeof got_val) == 0 && strcmp(got_val, "1") == 0,
          "boot_prop_get returns updated ro.debuggable=1");
    CHECK(def_map && strcmp(value_of(def_map, "ro.debuggable"), "1") == 0,
          "shared mapping sees resetprop ro.debuggable=1");
    CHECK(boot_prop_reset("ctl.start", "x") != 0, "boot_prop_reset rejects ctl.*");
    CHECK(boot_prop_reset("ro.bad\nname", "1") != 0, "boot_prop_reset rejects invalid name");
    CHECK(boot_prop_reset("ro.badval", "a\nb") != 0, "boot_prop_reset rejects control char value");
    CHECK(boot_prop_set("ro.debuggable", "0") == 0x0B, "regular setprop still blocks ro.*");

    char cmd[128];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", base);
    if (system(cmd)) g_fail++;
    printf("props_test: %s\n", g_fail ? "FAILED" : "PASS");
    return g_fail ? 1 : 0;
}
