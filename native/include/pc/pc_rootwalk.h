/* PhantomCore: 在 Guest rootfs 内逐级解析符号链接。
 * 绝对链接回到 rootfs 根，".." 到根即止，任何链接都无法把结果带出 rootfs。
 * 不依赖 libc，读链接动作由调用方提供（ULX 用裸系统调用，宿主单测用 readlink）。 */
#ifndef PC_ROOTWALK_H
#define PC_ROOTWALK_H
#include <linux/errno.h>
#include <stddef.h>
#include "pc/pc_base.h"

#define PC_ROOTWALK_MAX_LINKS 40

/* 返回链接目标长度；不是符号链接或不存在时返回 <= 0 */
typedef long (*pc_readlink_fn)(const char *path, char *buf, size_t cap);

/* 成功返回 0，out = root + 解析后的路径；失败返回 -ELOOP / -ENAMETOOLONG */
static inline int pc_rootwalk(const char *root, const char *guest, char *out, size_t cap, pc_readlink_fn rl) {
    char rest[PC_PATH_MAX], tgt[PC_PATH_MAX], next[PC_PATH_MAX];
    size_t base = 0, len, i, r = 0;
    int links = 0;
    while (root[base]) {
        if (base + 1 >= cap) return -ENAMETOOLONG;
        out[base] = root[base];
        base++;
    }
    while (base > 0 && out[base - 1] == '/') base--;
    len = base;
    out[len] = 0;
    for (i = 0; guest[i]; i++) {
        if (i + 1 >= sizeof rest) return -ENAMETOOLONG;
        rest[i] = guest[i];
    }
    rest[i] = 0;
    for (;;) {
        while (rest[r] == '/') r++;
        if (!rest[r]) break;
        size_t s = r;
        while (rest[r] && rest[r] != '/') r++;
        size_t n = r - s;
        if (n == 1 && rest[s] == '.') continue;
        if (n == 2 && rest[s] == '.' && rest[s + 1] == '.') {
            while (len > base && out[--len] != '/') { }
            out[len] = 0;
            continue;
        }
        size_t parent = len;
        if (len + n + 2 > cap) return -ENAMETOOLONG;
        out[len++] = '/';
        for (i = 0; i < n; i++) out[len++] = rest[s + i];
        out[len] = 0;
        long t = rl(out, tgt, sizeof tgt - 1);
        if (t <= 0) continue;
        if (++links > PC_ROOTWALK_MAX_LINKS) return -ELOOP;
        /* 剩余串 = 链接目标 + 尚未解析部分 */
        size_t m = 0;
        for (i = 0; i < (size_t)t; i++) next[m++] = tgt[i];
        for (i = r; rest[i]; i++) {
            if (m + 1 >= sizeof next) return -ENAMETOOLONG;
            next[m++] = rest[i];
        }
        next[m] = 0;
        for (i = 0; i <= m; i++) rest[i] = next[i];
        r = 0;
        len = tgt[0] == '/' ? base : parent;
        out[len] = 0;
    }
    if (len == base) { /* 解析结果就是根目录 */
        if (len + 2 > cap) return -ENAMETOOLONG;
        out[len++] = '/';
        out[len] = 0;
    }
    return 0;
}
#endif
