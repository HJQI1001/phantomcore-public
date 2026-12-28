/* PhantomCore M1: 生成 Guest 属性区（bionic 属性共享内存）。
 * Android 14 bionic 在 /dev/__properties__ 为目录且无 property_info 时走 ContextsSplit：
 *   /dev/__properties__/properties_serial 与 /dev/__properties__/<context>
 * 引擎把 /dev/__properties__ 映射到 files/run/props/__properties__。
 * 属性来源：rootfs 的 /system/build.prop 等；context 由 plat_property_contexts 的最长前缀决定。
 * 属性区格式（与 bionic prop_area 一致）：
 *   头 128 字节：bytes_used, serial, magic=0x504f5250, version=0xfc6ed0ab, reserved[28]
 *   数据区：prop_bt{namelen, prop, left, right, children, name[]}，偏移相对数据区起点
 *           根节点(20 字节)之后固定保留 92 字节 dirty backup area
 *   prop_info{serial, value[92], name[]} 共 96 + namelen + 1 字节
 * 监督进程以 MAP_SHARED 可写映射持有每个属性区（文件权限 0444，Guest 只能只读映射），
 * property_service（<run>/gs/property_service）收到 setprop 后原地更新并 futex 唤醒。 */
#define _GNU_SOURCE /* accept4、struct ucred */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/futex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>
#include "boot_priv.h"

/* 属性区大小：有内容或常用的 context 用 bionic 默认 128KB，其余 32KB（均为稀疏文件）。
 * bionic 按 st_size 映射，大小可以不同。 */
#define PA_SIZE (128 * 1024)
#define PA_SIZE_SMALL (32 * 1024)
_Static_assert((PA_SIZE % 16384u) == 0, "PA_SIZE 16k aligned");
_Static_assert((PA_SIZE_SMALL % 16384u) == 0, "PA_SIZE_SMALL 16k aligned");
#define PA_HDR 128
#define PROP_MAGIC 0x504f5250u
#define PROP_VERSION 0xfc6ed0abu
#define PROP_VALUE_MAX 92

typedef struct pa_bt { uint32_t namelen, prop, left, right, children; char name[]; } pa_bt_t;

typedef struct parea {
    uint8_t *mem;       /* 整个文件（MAP_SHARED） */
    uint32_t used;      /* 数据区已用 */
    uint32_t size;      /* 文件大小 */
} parea_t;

static uint32_t align4(uint32_t v) { return (v + 3u) & ~3u; }

static void publish(uint32_t *link, uint32_t off) { __atomic_store_n(link, off, __ATOMIC_RELEASE); }

static void *pa_alloc(parea_t *a, uint32_t size, uint32_t *off) {
    uint32_t al = align4(size);
    if (PA_HDR + a->used + al > a->size) return 0;
    *off = a->used;
    a->used += al;
    publish((uint32_t *)a->mem, a->used); /* bytes_used */
    return a->mem + PA_HDR + *off;        /* 新文件内容本来就是 0 */
}

static void parea_init(parea_t *a, uint8_t *mem, uint32_t size) {
    a->mem = mem;
    a->size = size;
    a->used = 0;
    uint32_t *h = (uint32_t *)mem;
    h[2] = PROP_MAGIC;
    h[3] = PROP_VERSION;
    uint32_t off;
    pa_alloc(a, sizeof(pa_bt_t), &off);  /* 根节点 */
    pa_alloc(a, PROP_VALUE_MAX, &off);   /* dirty backup area（bionic prop_area 构造函数同样保留） */
}

static pa_bt_t *bt_at(parea_t *a, uint32_t off) { return (pa_bt_t *)(a->mem + PA_HDR + off); }

static pa_bt_t *new_bt(parea_t *a, const char *name, uint32_t len, uint32_t *off) {
    pa_bt_t *b = pa_alloc(a, (uint32_t)sizeof(pa_bt_t) + len + 1, off);
    if (!b) return 0;
    b->namelen = len;
    memcpy(b->name, name, len);
    b->name[len] = 0;
    return b;
}

static int cmp_name(const char *a, uint32_t al, const char *b, uint32_t bl) {
    if (al < bl) return -1;
    if (al > bl) return 1;
    return strncmp(a, b, al);
}

static pa_bt_t *find_bt(parea_t *a, pa_bt_t *bt, const char *name, uint32_t len, int create) {
    pa_bt_t *cur = bt;
    while (cur) {
        int r = cmp_name(name, len, cur->name, cur->namelen);
        if (r == 0) return cur;
        uint32_t *link = r < 0 ? &cur->left : &cur->right;
        if (*link) { cur = bt_at(a, *link); continue; }
        if (!create) return 0;
        uint32_t off;
        pa_bt_t *nb = new_bt(a, name, len, &off);
        if (nb) publish(link, off);
        return nb;
    }
    return 0;
}

/* 按点分段走字典树；create=0 时只查找 */
static pa_bt_t *parea_node(parea_t *a, const char *name, int create) {
    pa_bt_t *cur = bt_at(a, 0);
    const char *rem = name;
    for (;;) {
        const char *sep = strchr(rem, '.');
        uint32_t sub = sep ? (uint32_t)(sep - rem) : (uint32_t)strlen(rem);
        if (!sub) return 0;
        pa_bt_t *root;
        if (cur->children) root = bt_at(a, cur->children);
        else {
            if (!create) return 0;
            uint32_t off;
            root = new_bt(a, rem, sub, &off);
            if (!root) return 0;
            publish(&cur->children, off);
        }
        cur = find_bt(a, root, rem, sub, create);
        if (!cur) return 0;
        if (!sep) return cur;
        rem = sep + 1;
    }
}

static void futex_wake_all(uint32_t *addr) {
    syscall(SYS_futex, addr, FUTEX_WAKE, INT_MAX, 0, 0, 0);
}

/* 添加或更新属性。更新走 bionic SystemProperties::Update 的 dirty 协议 */
static int parea_add(parea_t *a, const char *name, const char *value) {
    pa_bt_t *cur = parea_node(a, name, 1);
    if (!cur) return -1;
    uint32_t vl = (uint32_t)strlen(value);
    if (vl >= PROP_VALUE_MAX) vl = PROP_VALUE_MAX - 1;
    if (cur->prop) {
        uint8_t *pi = a->mem + PA_HDR + cur->prop;
        uint32_t *sp = (uint32_t *)pi;
        uint32_t serial = __atomic_load_n(sp, __ATOMIC_RELAXED);
        uint32_t old_len = serial >> 24;
        if (old_len >= PROP_VALUE_MAX) old_len = PROP_VALUE_MAX - 1;
        memcpy(a->mem + PA_HDR + sizeof(pa_bt_t), pi + 4, old_len + 1); /* 备份旧值 */
        serial |= 1;
        __atomic_store_n(sp, serial, __ATOMIC_RELEASE);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        memcpy(pi + 4, value, vl);
        memset(pi + 4 + vl, 0, PROP_VALUE_MAX - vl);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        __atomic_store_n(sp, (vl << 24) | ((serial + 1) & 0x00ffffffu), __ATOMIC_RELEASE);
        futex_wake_all(sp);
        return 0;
    }
    uint32_t nl = (uint32_t)strlen(name), off;
    uint8_t *pi = pa_alloc(a, 96 + nl + 1, &off);
    if (!pi) return -1;
    uint32_t serial = vl << 24;
    memcpy(pi, &serial, 4);
    memcpy(pi + 4, value, vl);
    memcpy(pi + 96, name, nl + 1);
    publish(&cur->prop, off);
    return 0;
}

/* ---------------- context 前缀表 ---------------- */
#define MAX_PREFIX 2048
typedef struct { char prefix[96]; char ctx[96]; } prefix_t;
static prefix_t g_prefixes[MAX_PREFIX];
static int g_nprefix;

static void load_contexts(const char *path) {
    FILE *f = fopen(path, "re");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof line, f) && g_nprefix < MAX_PREFIX) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\n' || !*p) continue;
        char a[96], b[96];
        if (sscanf(p, "%95s %95s", a, b) != 2) continue;
        if (!strncmp(a, "ctl.", 4)) continue;
        snprintf(g_prefixes[g_nprefix].prefix, 96, "%s", a);
        snprintf(g_prefixes[g_nprefix].ctx, 96, "%s", b);
        g_nprefix++;
    }
    fclose(f);
}

/* bionic 按前缀长度降序匹配；"*" 为兜底 */
static const char *context_for(const char *name) {
    const char *best = "u:object_r:default_prop:s0", *star = 0;
    size_t bestlen = 0;
    for (int i = 0; i < g_nprefix; i++) {
        const char *pf = g_prefixes[i].prefix;
        if (pf[0] == '*') { if (!star) star = g_prefixes[i].ctx; continue; }
        size_t l = strlen(pf);
        if (strncmp(pf, name, l) == 0 && l > bestlen) { best = g_prefixes[i].ctx; bestlen = l; }
    }
    if (bestlen == 0 && star) return star;
    return best;
}

/* ---------------- 每个 context 一个属性区文件 ---------------- */
#define MAX_CTX 512 /* GSI 的 plat_property_contexts 有 272 个不同 context */
typedef struct { char ctx[96]; parea_t area; } ctxfile_t;
static ctxfile_t g_ctx[MAX_CTX];
static int g_nctx;
static char g_propdir[512];
static parea_t g_serial;          /* properties_serial：全局序号，唤醒等待属性出现/变化的进程 */

/* 新建属性区文件并 MAP_SHARED 映射。先删除旧文件（旧文件是 0444，且可能仍被旧进程映射） */
static int area_create(const char *name, uint32_t size, parea_t *a) {
    char path[640];
    snprintf(path, sizeof path, "%s/%s", g_propdir, name);
    unlink(path);
    int fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    void *m = MAP_FAILED;
    if (ftruncate(fd, (off_t)size) == 0 && fchmod(fd, 0444) == 0)
        m = mmap(0, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd); /* 映射保持可写 */
    if (m == MAP_FAILED) return -1;
    parea_init(a, m, size);
    return 0;
}

static void areas_release(void) {
    for (int i = 0; i < g_nctx; i++)
        if (g_ctx[i].area.mem) munmap(g_ctx[i].area.mem, g_ctx[i].area.size);
    if (g_serial.mem) munmap(g_serial.mem, g_serial.size);
    memset(g_ctx, 0, sizeof g_ctx);
    memset(&g_serial, 0, sizeof g_serial);
    g_nctx = 0;
}

static ctxfile_t *ctx_find(const char *ctx) {
    for (int i = 0; i < g_nctx; i++) if (!strcmp(g_ctx[i].ctx, ctx)) return &g_ctx[i];
    return 0;
}

static ctxfile_t *ctx_file(const char *ctx, uint32_t size) {
    ctxfile_t *c = ctx_find(ctx);
    if (c) return c;
    if (g_nctx >= MAX_CTX || strchr(ctx, '/')) return 0;
    c = &g_ctx[g_nctx];
    snprintf(c->ctx, sizeof c->ctx, "%s", ctx);
    if (area_create(ctx, size, &c->area) != 0) return 0;
    g_nctx++;
    return c;
}

static void set_prop(const char *name, const char *value) {
    ctxfile_t *c = ctx_file(context_for(name), PA_SIZE);
    if (c) parea_add(&c->area, name, value);
}

static void load_build_prop(const char *path) {
    FILE *f = fopen(path, "re");
    if (!f) return;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\n' || !*p) continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = 0;
        char *v = eq + 1;
        size_t vl = strlen(v);
        while (vl && (v[vl - 1] == '\n' || v[vl - 1] == '\r')) v[--vl] = 0;
        char *ke = eq;
        while (ke > p && (ke[-1] == ' ')) *--ke = 0;
        if (*p) set_prop(p, v);
    }
    fclose(f);
}

int boot_props_init(void) {
    char path[600];
    snprintf(g_propdir, sizeof g_propdir, "%s/props/__properties__", g_boot.run);
    snprintf(path, sizeof path, "%s/props", g_boot.run);
    mkdir(path, 0700);
    mkdir(g_propdir, 0700);

    areas_release();
    /* 与 bionic ContextsSplit 读取同一组 context 文件，顺序一致 */
    static const char *ctx_files[] = {
        "/system/etc/selinux/plat_property_contexts",
        "/system_ext/etc/selinux/system_ext_property_contexts",
        "/vendor/etc/selinux/vendor_property_contexts",
        "/product/etc/selinux/product_property_contexts",
        "/odm/etc/selinux/odm_property_contexts",
    };
    g_nprefix = 0;
    for (size_t i = 0; i < sizeof ctx_files / sizeof ctx_files[0]; i++) {
        snprintf(path, sizeof path, "%s%s", g_boot.root, ctx_files[i]);
        load_contexts(path);
    }

    static const char *files[] = { "/system/build.prop", "/default.prop", "/system/etc/prop.default" };
    for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
        snprintf(path, sizeof path, "%s%s", g_boot.root, files[i]);
        load_build_prop(path);
    }
    /* 命令行基线必需的默认值（若 build.prop 未给出） */
    set_prop("ro.debuggable", "0");
    /* 强制禁用 Guest 内 adbd 与调试端口监听，仅经宿主私有管理通道交互 */
    set_prop("ro.adb.secure", "1");
    set_prop("service.adb.root", "0");
    set_prop("init.svc.adbd", "stopped");
    set_prop("persist.sys.usb.config", "none");
    set_prop("sys.usb.config", "none");
    set_prop("pc.adb_enabled", "0");
    /* bionic 据此选择 PROP_MSG_SETPROP2 协议（真机上由 init 设置） */
    set_prop("ro.property_service.version", "2");

    /* 运行期必需的 context */
    ctx_file("u:object_r:servicemanager_prop:s0", PA_SIZE);
    ctx_file("u:object_r:default_prop:s0", PA_SIZE);
    ctx_file("u:object_r:exported_default_prop:s0", PA_SIZE);
    /* 其余 context 全部预建空区：bionic(ContextsSplit) 对不存在的文件报
     * "Access denied finding property"，并在进程内一直记为无权限 */
    for (int i = 0; i < g_nprefix; i++) ctx_file(g_prefixes[i].ctx, PA_SIZE_SMALL);

    return area_create("properties_serial", PA_SIZE_SMALL, &g_serial);
}

/* ---------------- property_service ---------------- */
#define PROP_MSG_SETPROP 0x00000001u
#define PROP_MSG_SETPROP2 0x00020001u
#define PROP_SUCCESS 0
#define PROP_ERROR_READ_CMD 0x0004
#define PROP_ERROR_READ_DATA 0x0008
#define PROP_ERROR_READ_ONLY_PROPERTY 0x000B
#define PROP_ERROR_INVALID_NAME 0x0010
#define PROP_ERROR_INVALID_VALUE 0x0014
#define PROP_ERROR_INVALID_CMD 0x001B
#define PROP_ERROR_HANDLE_CONTROL_MESSAGE 0x0020
#define PROP_ERROR_SET_FAILED 0x0024
#define PROP_NAME_LIMIT 256

static int g_svc = -1;

static int name_ok(const char *n) {
    size_t l = strlen(n);
    if (!l || n[0] == '.' || n[l - 1] == '.' || strstr(n, "..")) return 0;
    return strspn(n, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-@:") == l;
}

int boot_prop_set(const char *name, const char *value) {
    if (!name_ok(name)) return PROP_ERROR_INVALID_NAME;
    if (!strncmp(name, "ctl.", 4)) return PROP_ERROR_HANDLE_CONTROL_MESSAGE; /* 没有可控制的 init 服务 */
    if (strlen(value) >= PROP_VALUE_MAX) return PROP_ERROR_INVALID_VALUE;
    ctxfile_t *c = ctx_find(context_for(name));
    if (!c || !g_serial.mem) return PROP_ERROR_SET_FAILED;
    pa_bt_t *node = parea_node(&c->area, name, 0);
    if (node && node->prop && !strncmp(name, "ro.", 3)) return PROP_ERROR_READ_ONLY_PROPERTY;
    if (parea_add(&c->area, name, value) != 0) return PROP_ERROR_SET_FAILED;
    uint32_t *serial = (uint32_t *)g_serial.mem + 1;
    __atomic_store_n(serial, __atomic_load_n(serial, __ATOMIC_RELAXED) + 1, __ATOMIC_RELEASE);
    futex_wake_all(serial);
    return PROP_SUCCESS;
}

static int value_safe(const char *v) {
    size_t l = strlen(v);
    if (l >= PROP_VALUE_MAX) return 0;
    for (size_t i = 0; i < l; i++) {
        unsigned char c = (unsigned char)v[i];
        if (c < 0x20u || c == 0x7Fu) return 0;
    }
    return 1;
}

/* M3-1c: 虚拟 resetprop 原地更新（仅绕过 ro.* 限制，保留名称/控制字符/长度校验） */
int boot_prop_reset(const char *name, const char *value) {
    if (!name || !value || !name_ok(name)) return -EINVAL;
    if (!strncmp(name, "ctl.", 4)) return -EPERM;
    if (!value_safe(value)) return -EINVAL;
    if (!g_serial.mem) return -EIO;
    ctxfile_t *c = ctx_file(context_for(name), PA_SIZE);
    if (!c) return -EIO;
    if (parea_add(&c->area, name, value) != 0) return -ENOSPC;
    uint32_t *serial = (uint32_t *)g_serial.mem + 1;
    __atomic_store_n(serial, __atomic_load_n(serial, __ATOMIC_RELAXED) + 1, __ATOMIC_RELEASE);
    futex_wake_all(serial);
    return 0;
}

/* M3-1c: 从共享属性区读取属性当前值 */
int boot_prop_get(const char *name, char *out, size_t cap) {
    if (!name || !out || cap == 0u || !name_ok(name)) return -EINVAL;
    ctxfile_t *c = ctx_find(context_for(name));
    if (!c) return -ENOENT;
    pa_bt_t *node = parea_node(&c->area, name, 0);
    if (!node || !node->prop) return -ENOENT;
    const uint8_t *pi = c->area.mem + PA_HDR + node->prop;
    const char *val = (const char *)(pi + 4);
    size_t vl = strnlen(val, PROP_VALUE_MAX - 1);
    if (vl + 1u > cap) return -ENOSPC;
    memcpy(out, val, vl);
    out[vl] = '\0';
    return 0;
}

int boot_propsvc_fd(void) { return g_svc; }

int boot_propsvc_init(void) {
    char gs[480];
    snprintf(gs, sizeof gs, "%s/gs", g_boot.run);
    mkdir(gs, 0700);
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    int n = snprintf(sa.sun_path, sizeof sa.sun_path, "%s/property_service", gs);
    if (n < 0 || (size_t)n >= sizeof sa.sun_path) return -1;
    unlink(sa.sun_path);
    g_svc = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (g_svc < 0) return -1;
    if (bind(g_svc, (struct sockaddr *)&sa, sizeof sa) != 0 || chmod(sa.sun_path, 0666) != 0 ||
        listen(g_svc, 16) != 0) {
        close(g_svc);
        g_svc = -1;
        return -1;
    }
    return 0;
}

static int read_full(int fd, void *buf, size_t n) {
    size_t got = 0;
    while (got < n) {
        ssize_t r = recv(fd, (char *)buf + got, n - got, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

/* SETPROP2 的字符串：uint32 长度 + 内容（不含 NUL） */
static int read_string(int fd, char *out, size_t cap) {
    uint32_t len;
    if (read_full(fd, &len, sizeof len) != 0 || len >= cap) return -1;
    if (len && read_full(fd, out, len) != 0) return -1;
    out[len] = 0;
    return 0;
}

static void serve_client(int c) {
    uint32_t cmd = 0;
    if (read_full(c, &cmd, sizeof cmd) != 0) return;
    if (cmd == PROP_MSG_SETPROP2) {
        char name[PROP_NAME_LIMIT], value[1024];
        int32_t res = PROP_ERROR_READ_DATA;
        if (read_string(c, name, sizeof name) == 0 && read_string(c, value, sizeof value) == 0)
            res = boot_prop_set(name, value);
        (void)!send(c, &res, sizeof res, MSG_NOSIGNAL);
    } else if (cmd == PROP_MSG_SETPROP) {
        /* 旧协议：cmd 之后是 name[32] + value[92]，不回结果，客户端等连接关闭 */
        struct { char name[32]; char value[PROP_VALUE_MAX]; } m;
        if (read_full(c, &m, sizeof m) != 0) return;
        m.name[sizeof m.name - 1] = 0;
        m.value[sizeof m.value - 1] = 0;
        (void)boot_prop_set(m.name, m.value);
    } else {
        int32_t res = cmd ? PROP_ERROR_INVALID_CMD : PROP_ERROR_READ_CMD;
        (void)!send(c, &res, sizeof res, MSG_NOSIGNAL);
    }
}

/* 监听 fd 可读时调用：逐个处理等待中的连接 */
void boot_propsvc_read(void) {
    for (;;) {
        int c = accept4(g_svc, 0, 0, SOCK_CLOEXEC);
        if (c < 0) return;
        struct ucred cr;
        socklen_t cl = sizeof cr;
        if (getsockopt(c, SOL_SOCKET, SO_PEERCRED, &cr, &cl) == 0 && cr.uid == getuid()) {
            struct timeval tv = { 0, 200 * 1000 }; /* 不让异常客户端卡住监督循环 */
            setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
            serve_client(c);
        }
        close(c);
    }
}
