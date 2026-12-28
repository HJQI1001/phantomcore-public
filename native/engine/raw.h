/* PhantomCore 引擎内部头：trampoline 原型、raw syscall 内联封装、引擎全局状态。
 * 引擎是 freestanding 的：不得调用任何 libc 函数，不得使用 __thread。 */
#ifndef PC_ENGINE_RAW_H
#define PC_ENGINE_RAW_H
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/mman.h>
#include <asm/unistd.h>
#include <linux/errno.h>
#include <linux/fcntl.h>
#include <linux/stat.h>
#include "pc/pc_base.h"
#include "pc/pc_sc.h"
#include "pc/pc_vpid_ops.h"

/* 唯一允许发 svc 的入口，位于 pc_tramp 段，过滤器按该段放行 */
long pc_raw_syscall6(long nr, long a, long b, long c, long d, long e, long f);
#define pc_sys0(n)                pc_raw_syscall6((n), 0, 0, 0, 0, 0, 0)
#define pc_sys1(n, a)             pc_raw_syscall6((n), (long)(a), 0, 0, 0, 0, 0)
#define pc_sys2(n, a, b)          pc_raw_syscall6((n), (long)(a), (long)(b), 0, 0, 0, 0)
#define pc_sys3(n, a, b, c)       pc_raw_syscall6((n), (long)(a), (long)(b), (long)(c), 0, 0, 0)
#define pc_sys4(n, a, b, c, d)    pc_raw_syscall6((n), (long)(a), (long)(b), (long)(c), (long)(d), 0, 0)
#define pc_sys5(n, a, b, c, d, e) pc_raw_syscall6((n), (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), 0)
#define pc_sys6(n, a, b, c, d, e, f) \
    pc_raw_syscall6((n), (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), (long)(f))
#define pc_is_err(r) ((unsigned long)(r) >= (unsigned long)-4095L) /* PC_ALLOW:内核错误码上界，非页大小 */

/* SIGSYS 回调里的大缓冲按调用单独映射：线程安全、异步信号安全，且不占信号栈 */
static inline void *pc_scratch_alloc(size_t n) {
    long m = pc_sys6(__NR_mmap, 0, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return pc_is_err(m) ? 0 : (void *)m;
}
static inline void pc_scratch_free(void *p, size_t n) { pc_sys2(__NR_munmap, p, n); }

/* ---- libc_min.c ---- */
void *memcpy(void *d, const void *s, size_t n);
void *memmove(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
char *strchr(const char *s, int c);
char *strstr(const char *h, const char *n);
size_t pc_strlcpy(char *d, const char *s, size_t cap);
/* 定长字符串拼接器：溢出时置 overflow，内容始终以 NUL 结尾 */
typedef struct pc_sb { char *buf; size_t cap, len; int overflow; } pc_sb_t;
void pc_sb_init(pc_sb_t *sb, char *buf, size_t cap);
void pc_sb_str(pc_sb_t *sb, const char *s);
void pc_sb_mem(pc_sb_t *sb, const void *s, size_t n);
void pc_sb_u64(pc_sb_t *sb, uint64_t v);
void pc_sb_i64(pc_sb_t *sb, int64_t v);
int pc_parse_u64(const char *s, uint64_t *out, const char **end); /* 成功返回 1 */
int pc_has_prefix_dir(const char *path, const char *dir);         /* path == dir 或 dir/... */

/* ---- 引擎全局状态（每进程一份，fork 复制、execve 后由 ulx 重建） ---- */
#define PC_ENGINE_STR 512
#define PC_NGROUPS 32
typedef struct pc_engine {
    char root[PC_ENGINE_STR];       /* 宿主侧 Guest rootfs 绝对路径，无尾斜杠 */
    size_t root_len;
    char run_dir[PC_ENGINE_STR];    /* files/run */
    char ulx[PC_ENGINE_STR];        /* nativeLibraryDir/libphantom_ulx.so */
    char exe[PC_PATH_MAX];          /* 本进程 Guest 可执行文件路径 */
    int cloak_base;
    int vpid_fd;
    pc_vpid_table_t *vpid;
    int self_slot;
    uint32_t host_uid;
    uint32_t ruid, euid, suid, fsuid;
    uint32_t rgid, egid, sgid, fsgid;
    uint32_t ngroups, groups[PC_NGROUPS];
    int filter_on;                  /* 0 仅用于 --no-filter 自测 */
    int debuggable;                 /* 1 仅 debuggable 包允许测试开关 */
} pc_engine_t;
extern pc_engine_t g_pc;

/* 路径缓冲池：handler 栈紧张，PATH_MAX 级缓冲一律从静态池按 CAS 申请 */
typedef struct pc_pathbuf {
    char a[PC_PATH_MAX];   /* 解析后的 Guest 路径 */
    char b[PC_PATH_MAX];   /* 宿主路径 */
    char c[PC_PATH_MAX];   /* 解析过程中的剩余串 */
    char d[PC_PATH_MAX];   /* 临时 */
} pc_pathbuf_t;
pc_pathbuf_t *pc_buf_get(void);
void pc_buf_put(pc_pathbuf_t *b);
void pc_buf_reset_after_fork(void);

/* ---- path.c ---- */
enum pc_path_kind {
    PC_PK_ROOT = 0, /* rootfs 内普通文件 */
    PC_PK_HOST,     /* 直通宿主 / 映射到 files/run */
    PC_PK_PROC,
    PC_PK_SELINUX,
    PC_PK_BINDER,
    PC_PK_FB
};
/* follow: 是否跟随最后一级符号链接。成功返回 0：a=Guest 绝对路径，b=宿主路径 */
int pc_path_resolve(long dirfd, const char *path, int follow, pc_pathbuf_t *pb, int *kind);
int pc_path_resolve_ex(long dirfd, const char *path, int follow, pc_pathbuf_t *pb, int *kind, int for_write);
/* 宿主路径 -> Guest 路径（去掉 rootfs 前缀，/proc 数字段换回 vpid） */
void pc_path_to_guest(const char *host, char *out, size_t cap);
int pc_fd_guest_path(long fd, char *out, size_t cap);
long pc_path_syscall(long nr, const uint64_t a[6]);
long pc_sys_openat(long dirfd, const char *path, long flags, long mode);
long pc_sys_socketaddr(long nr, const uint64_t a[6]);

/* ---- procfs.c / proc_sanitize.c ---- */
long pc_proc_open(const char *guest, long flags, long mode);
int pc_proc_map_path(const char *guest, char *out, size_t cap); /* /proc/<vpid>/.. -> 宿主 /proc 路径 */
long pc_proc_readlink(const char *guest, char *out, size_t cap); /* 返回长度、-errno 或 1<<30=走默认 */
#define PC_PASS_DEFAULT (1L << 30)
long pc_proc_getdents(long fd, void *ubuf, size_t count);
void pc_proc_open_stat_prepare(pc_pathbuf_t *pb);
void pc_proc_fix_stat(const char *guest, uint32_t *uid, uint32_t *gid);
long pc_memfd_from(const void *data, size_t n, long flags);
long pc_shm_engine(const char *name, long flags);
long pc_sys_uname(void *ubuf);
long pc_proc_open_mounts(int is_mountinfo, long flags);
long pc_proc_open_cmdline(long flags);
long pc_proc_open_version(long flags);
struct stat;
long pc_proc_synth_global_stat(const char *guest, struct stat *st);
long pc_proc_synth_global_statx(const char *guest, struct statx *sx);

/* ---- selinuxfs.c ---- */
long pc_selinux_open(const char *guest, const char *host, long flags, long mode);
long pc_selinux_attr_current(int32_t vpid, long flags);

/* ---- cred.c ---- */
long pc_cred_syscall(long nr, const uint64_t a[6]);
void pc_cred_from_slot(void);
void pc_cred_grant_ksu(uint32_t target_uid, uint32_t target_gid);

/* ---- proc.c ---- */
long pc_sys_clone(const uint64_t a[6], void *uc);
long pc_proc_syscall(long nr, const uint64_t a[6], void *uc);
long pc_sys_execve(const char *path, char *const argv[], char *const envp[], void *uc);
uint64_t pc_host_starttime(int32_t host_pid);
int32_t pc_self_vpid(void);
int32_t pc_host_of_vpid(int32_t vpid); /* 校验 starttime；找不到返回 0 */

/* ---- binder_client.c ---- */
long pc_binder_open(long flags);
long pc_binder_ioctl(long fd, unsigned long cmd, void *arg);
long pc_binder_mmap(const uint64_t a[6]);
int pc_binder_is_fd(long fd);
void pc_binder_after_fork(void);
long pc_fb_open(long flags);

/* ---- overlay.c ---- */
void pc_overlay_init(void);
void pc_overlay_reload(void);
void pc_overlay_after_fork(void);
int  pc_overlay_active(void);
int  pc_overlay_strip_host_prefix(const char *host, char *out, size_t cap);
int  pc_overlay_resolve_host(const char *guest_path, char *host_out, size_t cap, int *out_layer);
int  pc_overlay_prepare_open_write(const char *guest_path, long flags, char *host_out, size_t cap);
int  pc_overlay_prepare_create(const char *guest_path, char *host_out, size_t cap);
long pc_overlay_unlinkat(const char *guest_path, long flags);
long pc_overlay_rename(const char *old_guest, const char *new_guest, long flags);
void pc_overlay_on_fd_open(long fd, const char *guest_path);
int  pc_overlay_dirfd_guest_path(long fd, char *out, size_t cap);
long pc_overlay_getdents64(long fd, void *ubuf, size_t count);
int  pc_overlay_should_filter_maps(void);
int  pc_overlay_hide_maps_line(const char *line, size_t len);

/* ---- ksu_trap.c ---- */
void pc_ksu_init(void);
void pc_ksu_after_fork(void);
int  pc_ksu_is_fd(long fd);
long pc_ksu_ioctl(long fd, unsigned long cmd, void *arg);
long pc_ksu_reboot(const uint64_t a[6]);
long pc_ksu_prctl(const uint64_t a[6]);

/* ---- meta_hook.c ---- */
void pc_meta_init(void);
void pc_meta_after_fork(void);
void pc_meta_apply_stat(const char *guest_path, uint32_t *uid, uint32_t *gid,
                        uint32_t *mode, uint64_t *rdev);
void pc_meta_apply_statx(const char *guest_path, struct statx *sx);
long pc_meta_on_chmod(const char *guest_path, const char *host_path, uint32_t mode);
long pc_meta_on_chown(const char *guest_path, const char *host_path, uint32_t uid, uint32_t gid);
long pc_meta_on_mknod(const char *guest_path, const char *host_path, uint32_t mode, uint64_t rdev);
void pc_meta_on_unlink(const char *guest_path);
void pc_meta_on_rename(const char *old_guest, const char *new_guest);
long pc_meta_xattr(long nr, const char *guest_path, const char *host_path,
                   const uint64_t a[6], int is_fd);

/* ---- fdcloak.c ---- */
long pc_cloak_fd(long fd);    /* 搬到高槽位（不带 CLOEXEC，execve 后仍有效）并关闭原 fd，返回新 fd 或 -errno */
void pc_uncloak_close(long fd);
long pc_cloak_guard(long nr, const uint64_t a[6]);

/* ---- net_filter.c ---- */
long pc_net_socket(const uint64_t a[6]);
long pc_net_getsockopt(const uint64_t a[6]);
long pc_net_recvfrom(const uint64_t a[6]);
long pc_net_recvmsg(const uint64_t a[6]);

#endif
