/* PhantomCore ULX: #! 解析（首次启动场景；execve 再入时由引擎预先展开）。递归上限 4。 */
#include <asm/unistd.h>
#include "ulx_priv.h"

/* 若 target 是脚本，展开一层并返回 1；不是脚本返回 0；错误返回负数 */
int ulx_shebang(const ulx_boot_t *b, ulx_boot_t *out, char *store, size_t store_cap) {
    long fd = ulx_open_guest(b, b->target);
    if (fd < 0) return (int)fd;
    char head[256];
    long n = pc_sys4(__NR_pread64, fd, head, sizeof head - 1, 0);
    pc_sys1(__NR_close, fd);
    if (n < 2 || head[0] != '#' || head[1] != '!') return 0;
    head[n] = 0;
    if (b->shebang_depth + 1 > 4) return -ELOOP;
    char *p = head + 2;
    while (*p == ' ' || *p == '\t') p++;
    char *interp = p;
    while (*p && *p != ' ' && *p != '\t' && *p != '\n') p++;
    char save = *p;
    *p = 0;
    char *arg = 0;
    if (save && save != '\n') {
        p++;
        while (*p == ' ' || *p == '\t') p++;
        arg = p;
        while (*p && *p != '\n') p++;
        while (p > arg && (p[-1] == ' ' || p[-1] == '\t')) p--;
        *p = 0;
        if (!*arg) arg = 0;
    }
    if (!*interp) return -ENOEXEC;
    *out = *b;
    /* 在 store 中保存新 argv 指针数组与字符串 */
    size_t off = 0;
    const char **nav = (const char **)store;
    int cnt = 1 + (arg ? 1 : 0) + 1 + (b->argc > 0 ? b->argc - 1 : 0);
    off = (size_t)(cnt + 1) * sizeof(char *);
    int k = 0;
#define PUT(s) do { size_t _l = strlen(s) + 1; if (off + _l > store_cap) return -E2BIG; \
        memcpy(store + off, (s), _l); nav[k++] = store + off; off += _l; } while (0)
    PUT(interp);
    if (arg) PUT(arg);
    PUT(b->target);
    for (int i = 1; i < b->argc; i++) PUT(b->argv[i]);
#undef PUT
    nav[k] = 0;
    out->argv = nav;
    out->argc = k;
    /* target 指向存储中的解释器字符串 */
    out->target = nav[0];
    out->shebang_depth = b->shebang_depth + 1;
    return 1;
}
