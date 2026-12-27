/* PhantomCore 宿主单测：rootwalk_test —— rootfs 内符号链接解析不得越出根目录。 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "pc/pc_rootwalk.h"

static int g_fail, g_cases;

static long host_readlink(const char *path, char *buf, size_t cap) { return readlink(path, buf, cap); }

static void expect(const char *root, const char *guest, const char *want) {
    char out[PC_PATH_MAX], full[PC_PATH_MAX];
    int r = pc_rootwalk(root, guest, out, sizeof out, host_readlink);
    snprintf(full, sizeof full, "%s%s", root, want);
    g_cases++;
    if (r != 0 || strcmp(out, full) != 0) { g_fail++; printf("FAIL %s -> %d %s (want %s)\n", guest, r, r ? "" : out, full); }
}

static void link_at(const char *root, const char *name, const char *target) {
    char p[PC_PATH_MAX];
    snprintf(p, sizeof p, "%s/%s", root, name);
    if (symlink(target, p) != 0) { perror("symlink"); exit(1); }
}

int main(void) {
    char root[64];
    /* mkdtemp 模板由字符拼出 */
    snprintf(root, sizeof root, "/tmp/pc-rootwalk-%c%c%c%c%c%c", 'X', 'X', 'X', 'X', 'X', 'X');
    if (!mkdtemp(root)) { perror("mkdtemp"); return 1; }
    char p[PC_PATH_MAX];
    const char *dirs[] = { "system", "system/bin" };
    for (int i = 0; i < 2; i++) { snprintf(p, sizeof p, "%s/%s", root, dirs[i]); mkdir(p, 0700); }
    link_at(root, "bin", "/system/bin");
    link_at(root, "system/bin/up", "../../../../../../etc/passwd");
    link_at(root, "system/bin/rel", "sh");
    link_at(root, "system/bin/dirlink", "../..");
    link_at(root, "loop", "loop");

    expect(root, "/system/bin/sh", "/system/bin/sh");
    expect(root, "/bin/sh", "/system/bin/sh");               /* 中间级绝对链接 */
    expect(root, "/system/bin/rel", "/system/bin/sh");
    expect(root, "/system/bin/up", "/etc/passwd");           /* ../ 到根即止 */
    expect(root, "/../../etc/passwd", "/etc/passwd");
    expect(root, "/system/bin/dirlink/etc/x", "/etc/x");
    expect(root, "system/./bin//sh", "/system/bin/sh");
    char out[PC_PATH_MAX];
    g_cases++;
    if (pc_rootwalk(root, "/loop", out, sizeof out, host_readlink) != -ELOOP) { g_fail++; printf("FAIL loop\n"); }

    const char *del[] = { "bin", "system/bin/up", "system/bin/rel", "system/bin/dirlink", "loop" };
    for (int i = 0; i < 5; i++) { snprintf(p, sizeof p, "%s/%s", root, del[i]); unlink(p); }
    for (int i = 1; i >= 0; i--) { snprintf(p, sizeof p, "%s/%s", root, dirs[i]); rmdir(p); }
    rmdir(root);
    printf("rootwalk_test: cases=%d fail=%d\n", g_cases, g_fail);
    return g_fail != 0;
}
