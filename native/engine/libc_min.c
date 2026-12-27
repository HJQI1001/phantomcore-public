/* PhantomCore: 引擎自带的最小字符串/内存函数（freestanding，不依赖 libc） */
#include "raw.h"

void *memcpy(void *d, const void *s, size_t n) {
    unsigned char *p = d;
    const unsigned char *q = s;
    while (n--) *p++ = *q++;
    return d;
}
void *memmove(void *d, const void *s, size_t n) {
    unsigned char *p = d;
    const unsigned char *q = s;
    if (p < q) {
        while (n--) *p++ = *q++;
    } else {
        p += n;
        q += n;
        while (n--) *--p = *--q;
    }
    return d;
}
void *memset(void *d, int c, size_t n) {
    unsigned char *p = d;
    while (n--) *p++ = (unsigned char)c;
    return d;
}
int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *p = a, *q = b;
    for (; n; n--, p++, q++)
        if (*p != *q) return *p - *q;
    return 0;
}
size_t strlen(const char *s) {
    const char *p = s;
    while (*p) p++;
    return (size_t)(p - s);
}
int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) a++, b++;
    return (unsigned char)*a - (unsigned char)*b;
}
int strncmp(const char *a, const char *b, size_t n) {
    for (; n; n--, a++, b++) {
        if (*a != *b) return (unsigned char)*a - (unsigned char)*b;
        if (!*a) break;
    }
    return 0;
}
char *strchr(const char *s, int c) {
    for (;; s++) {
        if (*s == (char)c) return (char *)s;
        if (!*s) return 0;
    }
}
size_t pc_strlcpy(char *d, const char *s, size_t cap) {
    size_t n = strlen(s);
    if (cap) {
        size_t c = n < cap - 1 ? n : cap - 1;
        memcpy(d, s, c);
        d[c] = 0;
    }
    return n;
}
void pc_sb_init(pc_sb_t *sb, char *buf, size_t cap) {
    sb->buf = buf;
    sb->cap = cap;
    sb->len = 0;
    sb->overflow = 0;
    if (cap) buf[0] = 0;
}
void pc_sb_mem(pc_sb_t *sb, const void *s, size_t n) {
    if (sb->len + n + 1 > sb->cap) {
        sb->overflow = 1;
        n = sb->cap > sb->len + 1 ? sb->cap - sb->len - 1 : 0;
    }
    memcpy(sb->buf + sb->len, s, n);
    sb->len += n;
    if (sb->cap) sb->buf[sb->len] = 0;
}
void pc_sb_str(pc_sb_t *sb, const char *s) { pc_sb_mem(sb, s, strlen(s)); }
void pc_sb_u64(pc_sb_t *sb, uint64_t v) {
    char t[24];
    int i = (int)sizeof t;
    do { t[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    pc_sb_mem(sb, t + i, sizeof t - (size_t)i);
}
void pc_sb_i64(pc_sb_t *sb, int64_t v) {
    if (v < 0) {
        pc_sb_str(sb, "-");
        pc_sb_u64(sb, (uint64_t)0 - (uint64_t)v);
    } else {
        pc_sb_u64(sb, (uint64_t)v);
    }
}
int pc_parse_u64(const char *s, uint64_t *out, const char **end) {
    uint64_t v = 0;
    const char *p = s;
    while (*p >= '0' && *p <= '9') v = v * 10 + (uint64_t)(*p++ - '0');
    if (end) *end = p;
    *out = v;
    return p != s;
}
int pc_has_prefix_dir(const char *path, const char *dir) {
    size_t n = strlen(dir);
    return strncmp(path, dir, n) == 0 && (path[n] == 0 || path[n] == '/');
}

/* 子串查找 */
char *strstr(const char *h, const char *n) {
    if (!*n) return (char *)h;
    for (; *h; h++) {
        const char *a = h, *b = n;
        while (*a && *b && *a == *b) a++, b++;
        if (!*b) return (char *)h;
    }
    return 0;
}

/* freestanding 下没有 libc 的 __cmsg_nxthdr：按 Linux cmsg 布局遍历辅助数据 */
#include <sys/socket.h>
struct cmsghdr *__cmsg_nxthdr(struct msghdr *m, struct cmsghdr *c) {
    size_t len = (c->cmsg_len + 7u) & ~(size_t)7u;   /* CMSG_ALIGN */
    unsigned char *next = (unsigned char *)c + len;
    unsigned char *end = (unsigned char *)m->msg_control + m->msg_controllen;
    if (next + sizeof(struct cmsghdr) > end) return 0;
    if (next + (((struct cmsghdr *)next)->cmsg_len + 7u) / 8u * 8u > end && next + sizeof(struct cmsghdr) > end) return 0;
    if (next + sizeof(struct cmsghdr) > end) return 0;
    return (struct cmsghdr *)next;
}
