/* PhantomCore M3-2a: freestanding 引擎侧 Sidecar 元数据 DB 与 WAL 持久化钩子。
 * 在零 Root / 零宿主挂载前提下，为 Guest 提供虚拟 uid/gid、04755/02755 特殊权限位、
 * 字符/块设备节点 rdev 与 security.selinux xattr，并通过 meta.wal (fdatasync) + 压缩
 * 实现进程强杀（SIGKILL）重启零丢失。 */
#include <asm/unistd.h>
#include <linux/fcntl.h>
#include <linux/fs.h>
#include <linux/xattr.h>
#include <sys/stat.h>
#include "raw.h"
#include "pc/pc_meta.h"

#define PC_META_AT_FDCWD    (-100)
#define PC_META_MAX_ITEMS   2048u
#define PC_META_IO_SCRATCH  131072u /* 128 KiB 临时读写缓冲 */
#define PC_META_LOCK_EX     2
#define PC_META_LOCK_UN     8
#define PC_META_SELINUX_KEY "security.selinux"
#define PC_META_SELINUX_LEN 16u

typedef struct pc_meta_rt_item {
    uint32_t        key_len;
    char            key[PC_META_KEY_MAX];
    pc_meta_entry_t entry;
} pc_meta_rt_item_t;

static _Atomic int g_meta_lock;
static char g_meta_dir[PC_ENGINE_STR + 32];
static char g_meta_db_path[PC_ENGINE_STR + 48];
static char g_meta_wal_path[PC_ENGINE_STR + 48];
static char g_meta_lock_path[PC_ENGINE_STR + 48];

static pc_meta_rt_item_t *g_meta_items;
static size_t g_meta_count;

static int g_meta_db_present;
static uint64_t g_meta_db_ino;
static int64_t g_meta_db_size;
static int64_t g_meta_db_mtime_sec;
static int64_t g_meta_db_mtime_nsec;

static int g_meta_wal_present;
static uint64_t g_meta_wal_ino;
static uint64_t g_meta_wal_off;

static void meta_lock(void) {
    int expect = 0;
    while (!atomic_compare_exchange_weak(&g_meta_lock, &expect, 1)) {
        expect = 0;
        pc_sys4(__NR_sched_yield, 0, 0, 0, 0);
    }
}

static void meta_unlock(void) {
    atomic_store(&g_meta_lock, 0);
}

static int meta_ensure_buf_locked(void) {
    if (g_meta_items) return 0;
    size_t bytes = PC_META_MAX_ITEMS * sizeof(pc_meta_rt_item_t);
    void *p = pc_scratch_alloc(bytes);
    if (!p) return -ENOMEM;
    g_meta_items = (pc_meta_rt_item_t *)p;
    g_meta_count = 0u;
    return 0;
}

static int meta_find_locked(const char *key, uint32_t klen, uint64_t hash) {
    if (!g_meta_items) return -1;
    for (size_t i = 0; i < g_meta_count; i++) {
        if (g_meta_items[i].entry.path_hash == hash &&
            g_meta_items[i].key_len == klen &&
            memcmp(g_meta_items[i].key, key, klen) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static int meta_apply_mem_locked(const char *key, uint32_t klen, const pc_meta_entry_t *ent) {
    uint64_t h = pc_meta_hash_path(key, klen);
    int idx = meta_find_locked(key, klen, h);
    if ((ent->flags & PC_META_FLAG_DELETED) != 0u) {
        if (idx >= 0) {
            size_t last = g_meta_count - 1u;
            if ((size_t)idx != last) {
                g_meta_items[idx] = g_meta_items[last];
            }
            g_meta_count--;
        }
        return 0;
    }
    if (meta_ensure_buf_locked() != 0) return -ENOMEM;
    pc_meta_entry_t norm = *ent;
    norm.path_hash = h;
    if (idx >= 0) {
        g_meta_items[idx].entry = norm;
        return 0;
    }
    if (g_meta_count >= PC_META_MAX_ITEMS) return -ENOSPC;
    pc_meta_rt_item_t *it = &g_meta_items[g_meta_count++];
    it->key_len = klen;
    memcpy(it->key, key, klen);
    it->key[klen] = '\0';
    it->entry = norm;
    return 0;
}

static long meta_read_all_fd(long fd, uint8_t *buf, size_t cap) {
    size_t got = 0u;
    while (got < cap) {
        long r = pc_sys3(__NR_read, fd, buf + got, cap - got);
        if (r == 0) break;
        if (r < 0) {
            if (r == -EINTR) continue;
            return r;
        }
        got += (size_t)r;
    }
    return (long)got;
}

static int meta_write_all_fd(long fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t done = 0u;
    while (done < len) {
        long w = pc_sys3(__NR_write, fd, p + done, len - done);
        if (w < 0) {
            if (w == -EINTR) continue;
            return (int)w;
        }
        done += (size_t)w;
    }
    return 0;
}

static void meta_load_db_locked(const struct stat *st, int present) {
    g_meta_count = 0u;
    g_meta_db_present = present;
    if (!present || !st) {
        g_meta_db_ino = 0u;
        g_meta_db_size = 0;
        g_meta_db_mtime_sec = 0;
        g_meta_db_mtime_nsec = 0;
        return;
    }
    g_meta_db_ino = (uint64_t)st->st_ino;
    g_meta_db_size = (int64_t)st->st_size;
    g_meta_db_mtime_sec = (int64_t)st->st_mtim.tv_sec;
    g_meta_db_mtime_nsec = (int64_t)st->st_mtim.tv_nsec;
    if (st->st_size < (off_t)sizeof(pc_meta_db_hdr_t) ||
        (uint64_t)st->st_size > PC_META_IO_SCRATCH) {
        return;
    }
    long fd = pc_sys4(__NR_openat, PC_META_AT_FDCWD, g_meta_db_path, O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0) return;
    uint8_t *buf = (uint8_t *)pc_scratch_alloc(PC_META_IO_SCRATCH);
    if (!buf) {
        pc_sys1(__NR_close, fd);
        return;
    }
    long n = meta_read_all_fd(fd, buf, (size_t)st->st_size);
    pc_sys1(__NR_close, fd);
    if (n < (long)sizeof(pc_meta_db_hdr_t)) {
        pc_scratch_free(buf, PC_META_IO_SCRATCH);
        return;
    }

    pc_meta_db_hdr_t hdr;
    memcpy(&hdr, buf, sizeof(hdr));
    if (hdr.magic != PC_META_DB_MAGIC || hdr.version != PC_META_ABI_VER ||
        hdr.count > PC_META_MAX_ITEMS) {
        pc_scratch_free(buf, PC_META_IO_SCRATCH);
        return;
    }
    /* 先校验整文件 CRC-32 再应用到内存表 */
    uint32_t crc = pc_meta_crc32(buf + sizeof(hdr), (size_t)n - sizeof(hdr));
    if (crc != hdr.crc32) {
        pc_scratch_free(buf, PC_META_IO_SCRATCH);
        return;
    }
    size_t pos = sizeof(hdr);
    for (uint32_t i = 0; i < hdr.count; i++) {
        if (pos + sizeof(uint32_t) > (size_t)n) break;
        uint32_t klen = 0u;
        memcpy(&klen, buf + pos, sizeof(klen));
        pos += sizeof(klen);
        if (klen == 0u || klen >= PC_META_KEY_MAX ||
            pos + sizeof(pc_meta_entry_t) + klen > (size_t)n) {
            break;
        }
        pc_meta_entry_t ent;
        memcpy(&ent, buf + pos, sizeof(ent));
        pos += sizeof(ent);
        const char *key = (const char *)(buf + pos);
        pos += klen;
        if (pc_meta_key_ok(key, klen)) {
            (void)meta_apply_mem_locked(key, klen, &ent);
        }
    }
    pc_scratch_free(buf, PC_META_IO_SCRATCH);
}

static void meta_replay_wal_locked(const struct stat *st, int present, uint64_t start_off) {
    g_meta_wal_present = present;
    if (!present || !st) {
        g_meta_wal_ino = 0u;
        g_meta_wal_off = 0u;
        return;
    }
    g_meta_wal_ino = (uint64_t)st->st_ino;
    if ((uint64_t)st->st_size <= start_off) {
        g_meta_wal_off = (uint64_t)st->st_size;
        return;
    }
    long fd = pc_sys4(__NR_openat, PC_META_AT_FDCWD, g_meta_wal_path, O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0) return;
    if (start_off > 0u) {
        long sr = pc_sys3(__NR_lseek, fd, (long)start_off, 0 /* SEEK_SET */);
        if (sr < 0) {
            pc_sys1(__NR_close, fd);
            return;
        }
    }
    size_t remain = (size_t)((uint64_t)st->st_size - start_off);
    if (remain > PC_META_IO_SCRATCH) remain = PC_META_IO_SCRATCH;
    uint8_t *buf = (uint8_t *)pc_scratch_alloc(PC_META_IO_SCRATCH);
    if (!buf) {
        pc_sys1(__NR_close, fd);
        return;
    }
    long n = meta_read_all_fd(fd, buf, remain);
    pc_sys1(__NR_close, fd);
    if (n <= 0) {
        pc_scratch_free(buf, PC_META_IO_SCRATCH);
        return;
    }

    size_t pos = 0u;
    size_t valid_end = 0u;
    while (pos + sizeof(pc_meta_wal_rec_hdr_t) <= (size_t)n) {
        pc_meta_wal_rec_hdr_t hdr;
        memcpy(&hdr, buf + pos, sizeof(hdr));
        if (hdr.magic != PC_META_WAL_MAGIC || hdr.version != PC_META_ABI_VER ||
            hdr.key_len == 0u || hdr.key_len >= PC_META_KEY_MAX) {
            break;
        }
        size_t rsz = sizeof(hdr) + sizeof(pc_meta_entry_t) + hdr.key_len;
        if (pos + rsz > (size_t)n) break;
        pc_meta_entry_t ent;
        memcpy(&ent, buf + pos + sizeof(hdr), sizeof(ent));
        const char *key = (const char *)(buf + pos + sizeof(hdr) + sizeof(ent));
        uint32_t calc = pc_meta_wal_crc32(hdr.version, hdr.key_len, &ent, key);
        if (calc != hdr.crc32 || !pc_meta_key_ok(key, hdr.key_len)) break;
        (void)meta_apply_mem_locked(key, hdr.key_len, &ent);
        pos += rsz;
        valid_end = pos;
    }
    g_meta_wal_off = start_off + (uint64_t)valid_end;
    pc_scratch_free(buf, PC_META_IO_SCRATCH);
}

static void meta_sync_locked(void) {
    if (!g_meta_db_path[0]) return;
    struct stat wst, dst;
    int wp = (pc_sys4(__NR_newfstatat, PC_META_AT_FDCWD, g_meta_wal_path, &wst, AT_SYMLINK_NOFOLLOW) == 0);
    int dp = g_meta_db_present;
    if (!wp || g_meta_db_present || (!g_meta_wal_present && wp)) {
        dp = (pc_sys4(__NR_newfstatat, PC_META_AT_FDCWD, g_meta_db_path, &dst, AT_SYMLINK_NOFOLLOW) == 0);
    }

    int db_changed = 0;
    if (dp != g_meta_db_present) {
        db_changed = 1;
    } else if (dp && (g_meta_db_ino != (uint64_t)dst.st_ino ||
                      g_meta_db_size != (int64_t)dst.st_size ||
                      g_meta_db_mtime_sec != (int64_t)dst.st_mtim.tv_sec ||
                      g_meta_db_mtime_nsec != (int64_t)dst.st_mtim.tv_nsec)) {
        db_changed = 1;
    }

    int wal_reset = 0;
    if (wp != g_meta_wal_present) {
        wal_reset = 1;
    } else if (wp && (g_meta_wal_ino != (uint64_t)wst.st_ino ||
                      (uint64_t)wst.st_size < g_meta_wal_off)) {
        wal_reset = 1;
    }

    if (db_changed || wal_reset) {
        if (!dp) {
            memset(&dst, 0, sizeof(dst));
        } else if (g_meta_db_present && db_changed == 0) {
            dp = (pc_sys4(__NR_newfstatat, PC_META_AT_FDCWD, g_meta_db_path, &dst, AT_SYMLINK_NOFOLLOW) == 0);
        }
        meta_load_db_locked(&dst, dp);
        meta_replay_wal_locked(&wst, wp, 0u);
    } else if (wp && (uint64_t)wst.st_size > g_meta_wal_off) {
        meta_replay_wal_locked(&wst, wp, g_meta_wal_off);
    }
}

static void meta_compact_locked(void) {
    if (!g_meta_items || !g_meta_dir[0]) return;
    long lfd = pc_sys4(__NR_openat, PC_META_AT_FDCWD, g_meta_lock_path,
                       O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lfd < 0) return;
    if (pc_sys2(__NR_flock, lfd, PC_META_LOCK_EX) != 0) {
        pc_sys1(__NR_close, lfd);
        return;
    }

    /* 压缩前先同步其他进程新写入的 WAL 记录，避免覆盖 */
    meta_sync_locked();

    uint8_t *buf = (uint8_t *)pc_scratch_alloc(PC_META_IO_SCRATCH);
    char *tmp_db = (char *)pc_scratch_alloc(PC_PATH_MAX);
    char *tmp_wal = (char *)pc_scratch_alloc(PC_PATH_MAX);
    if (!buf || !tmp_db || !tmp_wal) {
        if (buf) pc_scratch_free(buf, PC_META_IO_SCRATCH);
        if (tmp_db) pc_scratch_free(tmp_db, PC_PATH_MAX);
        if (tmp_wal) pc_scratch_free(tmp_wal, PC_PATH_MAX);
        pc_sys2(__NR_flock, lfd, PC_META_LOCK_UN);
        pc_sys1(__NR_close, lfd);
        return;
    }

    size_t pos = sizeof(pc_meta_db_hdr_t);
    uint32_t written = 0u;
    for (size_t i = 0; i < g_meta_count; i++) {
        const pc_meta_rt_item_t *it = &g_meta_items[i];
        size_t need = sizeof(uint32_t) + sizeof(pc_meta_entry_t) + it->key_len;
        if (pos + need > PC_META_IO_SCRATCH) break;
        memcpy(buf + pos, &it->key_len, sizeof(uint32_t));
        pos += sizeof(uint32_t);
        memcpy(buf + pos, &it->entry, sizeof(pc_meta_entry_t));
        pos += sizeof(pc_meta_entry_t);
        memcpy(buf + pos, it->key, it->key_len);
        pos += it->key_len;
        written++;
    }
    if (written == (uint32_t)g_meta_count) {
        pc_meta_db_hdr_t hdr;
        hdr.magic = PC_META_DB_MAGIC;
        hdr.version = PC_META_ABI_VER;
        hdr.count = written;
        hdr.crc32 = pc_meta_crc32(buf + sizeof(hdr), pos - sizeof(hdr));
        memcpy(buf, &hdr, sizeof(hdr));

        pc_sb_t sb;
        pc_sb_init(&sb, tmp_db, PC_PATH_MAX);
        pc_sb_str(&sb, g_meta_db_path);
        pc_sb_str(&sb, ".tmp");
        pc_sb_t sb2;
        pc_sb_init(&sb2, tmp_wal, PC_PATH_MAX);
        pc_sb_str(&sb2, g_meta_wal_path);
        pc_sb_str(&sb2, ".new");

        if (!sb.overflow && !sb2.overflow) {
            long fd = pc_sys4(__NR_openat, PC_META_AT_FDCWD, tmp_db,
                              O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
            if (fd >= 0) {
                int wr = meta_write_all_fd(fd, buf, pos);
                if (wr == 0) wr = (int)pc_sys1(__NR_fsync, fd);
                pc_sys1(__NR_close, fd);
                if (wr == 0 && pc_sys4(__NR_renameat, PC_META_AT_FDCWD, tmp_db,
                                       PC_META_AT_FDCWD, g_meta_db_path) == 0) {
                    long wfd = pc_sys4(__NR_openat, PC_META_AT_FDCWD, tmp_wal,
                                       O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
                    if (wfd >= 0) {
                        if (pc_sys1(__NR_fsync, wfd) == 0) {
                            pc_sys1(__NR_close, wfd);
                            if (pc_sys4(__NR_renameat, PC_META_AT_FDCWD, tmp_wal,
                                        PC_META_AT_FDCWD, g_meta_wal_path) == 0) {
                                g_meta_wal_off = 0u;
                            } else {
                                pc_sys3(__NR_unlinkat, PC_META_AT_FDCWD, tmp_wal, 0);
                            }
                        } else {
                            pc_sys1(__NR_close, wfd);
                            pc_sys3(__NR_unlinkat, PC_META_AT_FDCWD, tmp_wal, 0);
                        }
                    }
                    struct stat dst, wst;
                    int dp = (pc_sys4(__NR_newfstatat, PC_META_AT_FDCWD, g_meta_db_path, &dst, AT_SYMLINK_NOFOLLOW) == 0);
                    int wp = (pc_sys4(__NR_newfstatat, PC_META_AT_FDCWD, g_meta_wal_path, &wst, AT_SYMLINK_NOFOLLOW) == 0);
                    g_meta_db_present = dp;
                    if (dp) {
                        g_meta_db_ino = (uint64_t)dst.st_ino;
                        g_meta_db_size = (int64_t)dst.st_size;
                        g_meta_db_mtime_sec = (int64_t)dst.st_mtim.tv_sec;
                        g_meta_db_mtime_nsec = (int64_t)dst.st_mtim.tv_nsec;
                    }
                    g_meta_wal_present = wp;
                    if (wp) {
                        g_meta_wal_ino = (uint64_t)wst.st_ino;
                        g_meta_wal_off = (uint64_t)wst.st_size;
                    }
                } else {
                    pc_sys3(__NR_unlinkat, PC_META_AT_FDCWD, tmp_db, 0);
                }
            }
        }
    }

    pc_scratch_free(tmp_wal, PC_PATH_MAX);
    pc_scratch_free(tmp_db, PC_PATH_MAX);
    pc_scratch_free(buf, PC_META_IO_SCRATCH);
    pc_sys2(__NR_flock, lfd, PC_META_LOCK_UN);
    pc_sys1(__NR_close, lfd);
}

static int meta_append_wal_locked(const char *key, uint32_t klen, const pc_meta_entry_t *ent) {
    if (!g_meta_dir[0]) return -ENOENT;
    (void)pc_sys3(__NR_mkdirat, PC_META_AT_FDCWD, g_meta_dir, 0700);

    size_t total = sizeof(pc_meta_wal_rec_hdr_t) + sizeof(pc_meta_entry_t) + klen;
    uint8_t *rec = (uint8_t *)pc_scratch_alloc(total);
    if (!rec) return -ENOMEM;

    pc_meta_entry_t norm = *ent;
    norm.path_hash = pc_meta_hash_path(key, klen);
    pc_meta_wal_rec_hdr_t hdr;
    hdr.magic = PC_META_WAL_MAGIC;
    hdr.version = PC_META_ABI_VER;
    hdr.key_len = klen;
    hdr.crc32 = pc_meta_wal_crc32(hdr.version, hdr.key_len, &norm, key);
    memcpy(rec, &hdr, sizeof(hdr));
    memcpy(rec + sizeof(hdr), &norm, sizeof(norm));
    memcpy(rec + sizeof(hdr) + sizeof(norm), key, klen);

    long fd = pc_sys4(__NR_openat, PC_META_AT_FDCWD, g_meta_wal_path,
                      O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0) {
        pc_scratch_free(rec, total);
        return (int)fd;
    }
    int r = meta_write_all_fd(fd, rec, total);
    if (r == 0) {
        long fr = pc_sys1(__NR_fdatasync, fd);
        if (fr < 0) r = (int)fr;
    }
    struct stat wst;
    if (r == 0 && pc_sys4(__NR_newfstatat, fd, "", &wst, 0x1000 /* PC_ALLOW:AT_EMPTY_PATH */) == 0) {
        g_meta_wal_present = 1;
        g_meta_wal_ino = (uint64_t)wst.st_ino;
        g_meta_wal_off = (uint64_t)wst.st_size;
    }
    pc_sys1(__NR_close, fd);
    pc_scratch_free(rec, total);
    if (r != 0) return r;

    r = meta_apply_mem_locked(key, klen, &norm);
    if (r == 0 && g_meta_wal_off >= PC_META_WAL_COMPACT_BYTES) {
        meta_compact_locked();
    }
    return r;
}

/* ---------------- 对外引擎钩子 ---------------- */

void pc_meta_init(void) {
    atomic_store(&g_meta_lock, 0);
    g_meta_dir[0] = '\0';
    g_meta_db_path[0] = '\0';
    g_meta_wal_path[0] = '\0';
    g_meta_lock_path[0] = '\0';
    g_meta_items = 0;
    g_meta_count = 0u;
    g_meta_db_present = 0;
    g_meta_wal_present = 0;
    g_meta_wal_off = 0u;
    if (!g_pc.run_dir[0]) return;

    pc_sb_t sb;
    pc_sb_init(&sb, g_meta_dir, sizeof(g_meta_dir));
    pc_sb_str(&sb, g_pc.run_dir);
    pc_sb_str(&sb, "/meta");
    if (sb.overflow) { g_meta_dir[0] = '\0'; return; }

    pc_sb_init(&sb, g_meta_db_path, sizeof(g_meta_db_path));
    pc_sb_str(&sb, g_meta_dir);
    pc_sb_str(&sb, "/meta.db");
    if (sb.overflow) { g_meta_db_path[0] = '\0'; return; }

    pc_sb_init(&sb, g_meta_wal_path, sizeof(g_meta_wal_path));
    pc_sb_str(&sb, g_meta_dir);
    pc_sb_str(&sb, "/meta.wal");
    if (sb.overflow) { g_meta_wal_path[0] = '\0'; return; }

    pc_sb_init(&sb, g_meta_lock_path, sizeof(g_meta_lock_path));
    pc_sb_str(&sb, g_meta_dir);
    pc_sb_str(&sb, "/meta.lock");
    if (sb.overflow) { g_meta_lock_path[0] = '\0'; return; }

    meta_lock();
    meta_sync_locked();
    meta_unlock();
}

void pc_meta_after_fork(void) {
    atomic_store(&g_meta_lock, 0);
}

void pc_meta_apply_stat(const char *guest_path, uint32_t *uid, uint32_t *gid,
                        uint32_t *mode, uint64_t *rdev) {
    if (!guest_path || !g_meta_db_path[0]) return;
    size_t klen = strlen(guest_path);
    if (!pc_meta_key_ok(guest_path, klen)) return;
    meta_lock();
    meta_sync_locked();
    int idx = meta_find_locked(guest_path, (uint32_t)klen, pc_meta_hash_path(guest_path, klen));
    if (idx >= 0) {
        const pc_meta_entry_t *e = &g_meta_items[idx].entry;
        if (uid && (e->flags & PC_META_FLAG_HAS_UID_GID) != 0u) *uid = e->uid;
        if (gid && (e->flags & PC_META_FLAG_HAS_UID_GID) != 0u) *gid = e->gid;
        if (mode && (e->flags & PC_META_FLAG_HAS_MODE) != 0u) *mode = e->mode;
        if (rdev && (e->flags & PC_META_FLAG_HAS_RDEV) != 0u) *rdev = e->rdev;
    }
    meta_unlock();
}

void pc_meta_apply_statx(const char *guest_path, struct statx *sx) {
    if (!sx || !guest_path || !g_meta_db_path[0]) return;
    size_t klen = strlen(guest_path);
    if (!pc_meta_key_ok(guest_path, klen)) return;
    meta_lock();
    meta_sync_locked();
    int idx = meta_find_locked(guest_path, (uint32_t)klen, pc_meta_hash_path(guest_path, klen));
    if (idx >= 0) {
        const pc_meta_entry_t *e = &g_meta_items[idx].entry;
        if ((e->flags & PC_META_FLAG_HAS_UID_GID) != 0u) {
            sx->stx_uid = e->uid;
            sx->stx_gid = e->gid;
        }
        if ((e->flags & PC_META_FLAG_HAS_MODE) != 0u) {
            sx->stx_mode = (uint16_t)e->mode;
        }
        if ((e->flags & PC_META_FLAG_HAS_RDEV) != 0u) {
            sx->stx_rdev_major = pc_meta_major(e->rdev);
            sx->stx_rdev_minor = pc_meta_minor(e->rdev);
        }
    }
    meta_unlock();
}

long pc_meta_on_chmod(const char *guest_path, const char *host_path, uint32_t mode) {
    struct stat st;
    long r = pc_sys4(__NR_newfstatat, PC_META_AT_FDCWD, host_path, &st, AT_SYMLINK_NOFOLLOW);
    if (r < 0) return r;

    uint32_t host_mode = mode & ~(uint32_t)(S_ISUID | S_ISGID);
    r = pc_sys4(__NR_fchmodat, PC_META_AT_FDCWD, host_path, host_mode, 0);
    if (r < 0) return r;

    if (!guest_path || !g_meta_db_path[0]) return 0;
    size_t klen = strlen(guest_path);
    if (!pc_meta_key_ok(guest_path, klen)) return 0;

    meta_lock();
    meta_sync_locked();
    int idx = meta_find_locked(guest_path, (uint32_t)klen, pc_meta_hash_path(guest_path, klen));
    int has_special = (mode & (S_ISUID | S_ISGID | S_ISVTX)) != 0u;
    if (has_special || idx >= 0) {
        pc_meta_entry_t ent;
        if (idx >= 0) {
            ent = g_meta_items[idx].entry;
        } else {
            memset(&ent, 0, sizeof(ent));
        }
        uint32_t ftype = ((ent.flags & PC_META_FLAG_HAS_MODE) != 0u)
            ? (ent.mode & (uint32_t)S_IFMT)
            : ((uint32_t)st.st_mode & (uint32_t)S_IFMT);
        ent.mode = ftype | (mode & 07777u);
        ent.flags |= PC_META_FLAG_HAS_MODE;
        r = meta_append_wal_locked(guest_path, (uint32_t)klen, &ent);
    }
    meta_unlock();
    return r;
}

long pc_meta_on_chown(const char *guest_path, const char *host_path, uint32_t uid, uint32_t gid) {
    struct stat st;
    long r = pc_sys4(__NR_newfstatat, PC_META_AT_FDCWD, host_path, &st, AT_SYMLINK_NOFOLLOW);
    if (r < 0) return r;
    if (uid == (uint32_t)-1 && gid == (uint32_t)-1) return 0;
    if (g_pc.euid != 0u) return -EPERM;

    if (!guest_path || !g_meta_db_path[0]) return 0;
    size_t klen = strlen(guest_path);
    if (!pc_meta_key_ok(guest_path, klen)) return -EINVAL;

    meta_lock();
    meta_sync_locked();
    int idx = meta_find_locked(guest_path, (uint32_t)klen, pc_meta_hash_path(guest_path, klen));
    pc_meta_entry_t ent;
    if (idx >= 0) {
        ent = g_meta_items[idx].entry;
    } else {
        memset(&ent, 0, sizeof(ent));
    }
    if (uid != (uint32_t)-1) ent.uid = uid;
    else if ((ent.flags & PC_META_FLAG_HAS_UID_GID) == 0u) ent.uid = 0u;
    if (gid != (uint32_t)-1) ent.gid = gid;
    else if ((ent.flags & PC_META_FLAG_HAS_UID_GID) == 0u) ent.gid = 0u;
    ent.flags |= PC_META_FLAG_HAS_UID_GID;
    r = meta_append_wal_locked(guest_path, (uint32_t)klen, &ent);
    meta_unlock();
    return r;
}

long pc_meta_on_mknod(const char *guest_path, const char *host_path, uint32_t mode, uint64_t rdev) {
    if (g_pc.euid != 0u) return -EPERM;
    if (!guest_path || !host_path || !g_meta_db_path[0]) return -EINVAL;
    size_t klen = strlen(guest_path);
    if (!pc_meta_key_ok(guest_path, klen)) return -EINVAL;

    /* 以普通空文件作为底层实体，类型位与设备号写入 Sidecar WAL */
    long fd = pc_sys4(__NR_openat, PC_META_AT_FDCWD, host_path,
                      O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, (long)(mode & 0777u));
    if (fd < 0) return fd;
    pc_sys1(__NR_close, fd);

    meta_lock();
    meta_sync_locked();
    pc_meta_entry_t ent;
    memset(&ent, 0, sizeof(ent));
    ent.uid = g_pc.fsuid;
    ent.gid = g_pc.fsgid;
    ent.mode = mode;
    ent.rdev = rdev;
    ent.flags = PC_META_FLAG_HAS_UID_GID | PC_META_FLAG_HAS_MODE | PC_META_FLAG_HAS_RDEV;
    long r = meta_append_wal_locked(guest_path, (uint32_t)klen, &ent);
    meta_unlock();
    if (r < 0) {
        pc_sys3(__NR_unlinkat, PC_META_AT_FDCWD, host_path, 0);
        return r;
    }
    return 0;
}

void pc_meta_on_unlink(const char *guest_path) {
    if (!guest_path || !g_meta_db_path[0]) return;
    size_t klen = strlen(guest_path);
    if (!pc_meta_key_ok(guest_path, klen)) return;
    meta_lock();
    meta_sync_locked();
    int idx = meta_find_locked(guest_path, (uint32_t)klen, pc_meta_hash_path(guest_path, klen));
    if (idx >= 0) {
        pc_meta_entry_t tomb;
        memset(&tomb, 0, sizeof(tomb));
        tomb.flags = PC_META_FLAG_DELETED;
        (void)meta_append_wal_locked(guest_path, (uint32_t)klen, &tomb);
    }
    meta_unlock();
}

void pc_meta_on_rename(const char *old_guest, const char *new_guest) {
    if (!old_guest || !new_guest || !g_meta_db_path[0]) return;
    size_t ol = strlen(old_guest), nl = strlen(new_guest);
    if (!pc_meta_key_ok(old_guest, ol) || !pc_meta_key_ok(new_guest, nl)) return;
    if (ol == nl && memcmp(old_guest, new_guest, ol) == 0) return;
    meta_lock();
    meta_sync_locked();
    int idx = meta_find_locked(old_guest, (uint32_t)ol, pc_meta_hash_path(old_guest, ol));
    if (idx >= 0) {
        pc_meta_entry_t saved = g_meta_items[idx].entry;
        (void)meta_append_wal_locked(new_guest, (uint32_t)nl, &saved);
        pc_meta_entry_t tomb;
        memset(&tomb, 0, sizeof(tomb));
        tomb.flags = PC_META_FLAG_DELETED;
        (void)meta_append_wal_locked(old_guest, (uint32_t)ol, &tomb);
    }
    meta_unlock();
}

static int is_listxattr_nr(long nr) {
    return nr == __NR_listxattr || nr == __NR_llistxattr || nr == __NR_flistxattr;
}

static int is_setxattr_nr(long nr) {
    return nr == __NR_setxattr || nr == __NR_lsetxattr || nr == __NR_fsetxattr;
}

static int is_getxattr_nr(long nr) {
    return nr == __NR_getxattr || nr == __NR_lgetxattr || nr == __NR_fgetxattr;
}

static int is_removexattr_nr(long nr) {
    return nr == __NR_removexattr || nr == __NR_lremovexattr || nr == __NR_fremovexattr;
}

static int list_has_name(const char *buf, size_t len, const char *target) {
    size_t pos = 0u;
    while (pos < len) {
        size_t sl = strlen(buf + pos);
        if (strcmp(buf + pos, target) == 0) return 1;
        pos += sl + 1u;
    }
    return 0;
}

long pc_meta_xattr(long nr, const char *guest_path, const char *host_path,
                   const uint64_t a[6], int is_fd) {
    if (!guest_path || !g_meta_db_path[0]) return PC_PASS_DEFAULT;
    size_t klen = strlen(guest_path);
    if (!pc_meta_key_ok(guest_path, klen)) return PC_PASS_DEFAULT;

    if (is_listxattr_nr(nr)) {
        char *ubuf = (char *)a[1];
        size_t usize = (size_t)a[2];
        meta_lock();
        meta_sync_locked();
        int idx = meta_find_locked(guest_path, (uint32_t)klen, pc_meta_hash_path(guest_path, klen));
        int has_sel = (idx >= 0 && (g_meta_items[idx].entry.flags & PC_META_FLAG_HAS_SELINUX) != 0u);
        meta_unlock();
        if (!has_sel) return PC_PASS_DEFAULT;

        char *tmp = (char *)pc_scratch_alloc(PC_PATH_MAX);
        if (!tmp) return -ENOMEM;
        long hn = is_fd
            ? pc_sys3(nr, a[0], tmp, PC_PATH_MAX - 32u)
            : pc_sys3(nr, host_path, tmp, PC_PATH_MAX - 32u);
        if (hn < 0 && hn != -EOPNOTSUPP) {
            pc_scratch_free(tmp, PC_PATH_MAX);
            return hn;
        }
        size_t hlen = (hn > 0) ? (size_t)hn : 0u;
        size_t extra = 0u;
        if (!list_has_name(tmp, hlen, PC_META_SELINUX_KEY)) {
            extra = PC_META_SELINUX_LEN + 1u;
            if (hlen + extra >= PC_PATH_MAX) {
                pc_scratch_free(tmp, PC_PATH_MAX);
                return -E2BIG;
            }
            memcpy(tmp + hlen, PC_META_SELINUX_KEY, extra);
        }
        size_t total = hlen + extra;
        long ret;
        if (usize == 0u) {
            ret = (long)total;
        } else if (usize < total) {
            ret = -ERANGE;
        } else if (!ubuf) {
            ret = -EFAULT;
        } else {
            memcpy(ubuf, tmp, total);
            ret = (long)total;
        }
        pc_scratch_free(tmp, PC_PATH_MAX);
        return ret;
    }

    const char *name = (const char *)a[1];
    if (!name || strcmp(name, PC_META_SELINUX_KEY) != 0) return PC_PASS_DEFAULT;

    if (is_setxattr_nr(nr)) {
        const char *val = (const char *)a[2];
        size_t size = (size_t)a[3];
        long flags = (long)a[4];
        if (g_pc.euid != 0u) return -EPERM;
        if (!is_fd && host_path) {
            struct stat st;
            long sr = pc_sys4(__NR_newfstatat, PC_META_AT_FDCWD, host_path, &st,
                              (nr == __NR_lsetxattr) ? AT_SYMLINK_NOFOLLOW : 0);
            if (sr < 0) return sr;
        }
        if (!val && size > 0u) return -EFAULT;
        if (size == 0u) return -EINVAL;
        size_t vlen = size;
        if (val[vlen - 1u] == '\0') vlen--;
        if (!pc_meta_selinux_ctx_ok(val, vlen)) return -EINVAL;

        meta_lock();
        meta_sync_locked();
        int idx = meta_find_locked(guest_path, (uint32_t)klen, pc_meta_hash_path(guest_path, klen));
        int had = (idx >= 0 && (g_meta_items[idx].entry.flags & PC_META_FLAG_HAS_SELINUX) != 0u);
        if ((flags & XATTR_CREATE) && had) { meta_unlock(); return -EEXIST; }
        if ((flags & XATTR_REPLACE) && !had) { meta_unlock(); return -ENODATA; }
        pc_meta_entry_t ent;
        if (idx >= 0) ent = g_meta_items[idx].entry;
        else memset(&ent, 0, sizeof(ent));
        memset(ent.selinux_ctx, 0, sizeof(ent.selinux_ctx));
        memcpy(ent.selinux_ctx, val, vlen);
        ent.flags |= PC_META_FLAG_HAS_SELINUX;
        long r = meta_append_wal_locked(guest_path, (uint32_t)klen, &ent);
        meta_unlock();
        return r;
    }

    if (is_getxattr_nr(nr)) {
        char *ubuf = (char *)a[2];
        size_t usize = (size_t)a[3];
        meta_lock();
        meta_sync_locked();
        int idx = meta_find_locked(guest_path, (uint32_t)klen, pc_meta_hash_path(guest_path, klen));
        if (idx < 0 || (g_meta_items[idx].entry.flags & PC_META_FLAG_HAS_SELINUX) == 0u) {
            meta_unlock();
            return PC_PASS_DEFAULT;
        }
        size_t slen = strlen(g_meta_items[idx].entry.selinux_ctx) + 1u;
        long ret;
        if (usize == 0u) {
            ret = (long)slen;
        } else if (usize < slen) {
            ret = -ERANGE;
        } else if (!ubuf) {
            ret = -EFAULT;
        } else {
            memcpy(ubuf, g_meta_items[idx].entry.selinux_ctx, slen);
            ret = (long)slen;
        }
        meta_unlock();
        return ret;
    }

    if (is_removexattr_nr(nr)) {
        if (g_pc.euid != 0u) return -EPERM;
        meta_lock();
        meta_sync_locked();
        int idx = meta_find_locked(guest_path, (uint32_t)klen, pc_meta_hash_path(guest_path, klen));
        if (idx < 0 || (g_meta_items[idx].entry.flags & PC_META_FLAG_HAS_SELINUX) == 0u) {
            meta_unlock();
            return PC_PASS_DEFAULT;
        }
        pc_meta_entry_t ent = g_meta_items[idx].entry;
        memset(ent.selinux_ctx, 0, sizeof(ent.selinux_ctx));
        ent.flags &= ~PC_META_FLAG_HAS_SELINUX;
        long r = meta_append_wal_locked(guest_path, (uint32_t)klen, &ent);
        meta_unlock();
        return r;
    }

    return PC_PASS_DEFAULT;
}
