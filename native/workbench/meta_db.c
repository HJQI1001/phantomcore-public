/* PhantomCore M3-2a: Sidecar 元数据 DB（WAL 原子持久化 + 崩溃重放 + 压缩）、_a/_b 槽位管理与净室 SHA-256。 */
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "pc/pc_meta.h"

/* ---------------- 净室 SHA-256（FIPS 180-4） ---------------- */
static const uint32_t g_sha_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

typedef struct pc_sha_ctx {
    uint32_t state[8];
    uint64_t bit_len;
    uint8_t  buf[64];
    size_t   buf_len;
} pc_sha_ctx_t;

static uint32_t sha_rotr(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32u - n));
}

static void sha_transform(pc_sha_ctx_t *ctx, const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) |
               ((uint32_t)block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = sha_rotr(w[i - 15], 7) ^ sha_rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = sha_rotr(w[i - 2], 17) ^ sha_rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];
    for (int i = 0; i < 64; i++) {
        uint32_t s1 = sha_rotr(e, 6) ^ sha_rotr(e, 11) ^ sha_rotr(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + s1 + ch + g_sha_k[i] + w[i];
        uint32_t s0 = sha_rotr(a, 2) ^ sha_rotr(a, 13) ^ sha_rotr(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void sha_init(pc_sha_ctx_t *ctx) {
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
    ctx->bit_len = 0u;
    ctx->buf_len = 0u;
}

static void sha_update(pc_sha_ctx_t *ctx, const uint8_t *data, size_t len) {
    ctx->bit_len += (uint64_t)len * 8u;
    while (len > 0u) {
        size_t take = 64u - ctx->buf_len;
        if (take > len) take = len;
        memcpy(ctx->buf + ctx->buf_len, data, take);
        ctx->buf_len += take;
        data += take;
        len -= take;
        if (ctx->buf_len == 64u) {
            sha_transform(ctx, ctx->buf);
            ctx->buf_len = 0u;
        }
    }
}

static void sha_final(pc_sha_ctx_t *ctx, uint8_t digest[32]) {
    uint8_t pad[64];
    memset(pad, 0, sizeof(pad));
    pad[0] = 0x80u;
    ctx->buf[ctx->buf_len++] = pad[0];
    if (ctx->buf_len > 56u) {
        while (ctx->buf_len < 64u) ctx->buf[ctx->buf_len++] = 0u;
        sha_transform(ctx, ctx->buf);
        ctx->buf_len = 0u;
    }
    while (ctx->buf_len < 56u) ctx->buf[ctx->buf_len++] = 0u;
    uint64_t bl = ctx->bit_len;
    for (int i = 0; i < 8; i++) {
        ctx->buf[56 + i] = (uint8_t)((bl >> (56 - i * 8)) & 0xFFu);
    }
    sha_transform(ctx, ctx->buf);
    for (int i = 0; i < 8; i++) {
        digest[i * 4]     = (uint8_t)((ctx->state[i] >> 24) & 0xFFu);
        digest[i * 4 + 1] = (uint8_t)((ctx->state[i] >> 16) & 0xFFu);
        digest[i * 4 + 2] = (uint8_t)((ctx->state[i] >> 8) & 0xFFu);
        digest[i * 4 + 3] = (uint8_t)(ctx->state[i] & 0xFFu);
    }
}

void pc_sha256_buf(const void *data, size_t len, uint8_t digest[32]) {
    pc_sha_ctx_t ctx;
    sha_init(&ctx);
    if (data && len > 0u) sha_update(&ctx, (const uint8_t *)data, len);
    sha_final(&ctx, digest);
}

int pc_sha256_file(const char *path, uint8_t digest[32]) {
    if (!path || !digest) return -EINVAL;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    pc_sha_ctx_t ctx;
    sha_init(&ctx);
    uint8_t buf[16384];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n == 0) break;
        if (n < 0) {
            if (errno == EINTR) continue;
            int e = -errno;
            close(fd);
            return e;
        }
        sha_update(&ctx, buf, (size_t)n);
    }
    close(fd);
    sha_final(&ctx, digest);
    return 0;
}

void pc_sha256_to_hex(const uint8_t digest[32], char hex_out[65]) {
    static const char kHex[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        hex_out[i * 2]     = kHex[(digest[i] >> 4) & 0x0Fu];
        hex_out[i * 2 + 1] = kHex[digest[i] & 0x0Fu];
    }
    hex_out[64] = '\0';
}

/* ---------------- 跨平台持久化同步辅助 ---------------- */
static int sync_data_fd(int fd) {
#ifdef __APPLE__
    return fsync(fd) == 0 ? 0 : -errno;
#else
    return fdatasync(fd) == 0 ? 0 : -errno;
#endif
}

static int sync_parent_dir(const char *path) {
    const char *slash = strrchr(path, '/');
    char dir[576];
    if (!slash) {
        dir[0] = '.';
        dir[1] = '\0';
    } else if (slash == path) {
        dir[0] = '/';
        dir[1] = '\0';
    } else {
        size_t len = (size_t)(slash - path);
        if (len >= sizeof(dir)) return -ENAMETOOLONG;
        memcpy(dir, path, len);
        dir[len] = '\0';
    }
    int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0) return -errno;
    int r = fsync(dfd) == 0 ? 0 : -errno;
    close(dfd);
    return r;
}

static int write_all_fd(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t done = 0u;
    while (done < len) {
        ssize_t w = write(fd, p + done, len - done);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -errno;
        }
        done += (size_t)w;
    }
    return 0;
}

static int read_exact_fd(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t done = 0u;
    while (done < len) {
        ssize_t r = read(fd, p + done, len - done);
        if (r == 0) return -EIO;
        if (r < 0) {
            if (errno == EINTR) continue;
            return -errno;
        }
        done += (size_t)r;
    }
    return 0;
}

/* ---------------- Sidecar 内存表 ---------------- */
static int db_find_idx(const pc_meta_db_t *db, const char *key, uint32_t key_len, uint64_t hash) {
    for (size_t i = 0; i < db->count; i++) {
        if (db->items[i].entry.path_hash == hash &&
            db->items[i].key_len == key_len &&
            memcmp(db->items[i].key, key, key_len) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static int db_apply_mem(pc_meta_db_t *db, const char *key, uint32_t key_len, const pc_meta_entry_t *entry) {
    uint64_t h = pc_meta_hash_path(key, key_len);
    int idx = db_find_idx(db, key, key_len, h);
    if ((entry->flags & PC_META_FLAG_DELETED) != 0u) {
        if (idx >= 0) {
            size_t last = db->count - 1u;
            if ((size_t)idx != last) {
                db->items[idx] = db->items[last];
            }
            db->count--;
        }
        return 0;
    }
    pc_meta_entry_t norm = *entry;
    norm.path_hash = h;
    if (idx >= 0) {
        db->items[idx].entry = norm;
        return 0;
    }
    if (db->count == db->cap) {
        size_t ncap = db->cap ? db->cap * 2u : 32u;
        if (ncap > 262144u) return -ENOSPC;
        pc_meta_db_item_t *nptr = (pc_meta_db_item_t *)realloc(db->items, ncap * sizeof(*nptr));
        if (!nptr) return -ENOMEM;
        db->items = nptr;
        db->cap = ncap;
    }
    pc_meta_db_item_t *it = &db->items[db->count++];
    it->key_len = key_len;
    memcpy(it->key, key, key_len);
    it->key[key_len] = '\0';
    it->entry = norm;
    return 0;
}

static int db_load_snapshot(pc_meta_db_t *db) {
    int fd = open(db->db_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) return 0;
        return -errno;
    }
    pc_meta_db_hdr_t hdr;
    if (read_exact_fd(fd, &hdr, sizeof(hdr)) != 0 ||
        hdr.magic != PC_META_DB_MAGIC ||
        hdr.version != PC_META_ABI_VER ||
        hdr.count > 262144u) {
        close(fd);
        return -EBADMSG;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < hdr.count; i++) {
        uint32_t klen = 0u;
        pc_meta_entry_t ent;
        char key[PC_META_KEY_MAX];
        if (read_exact_fd(fd, &klen, sizeof(klen)) != 0 ||
            klen == 0u || klen >= PC_META_KEY_MAX) {
            close(fd);
            return -EBADMSG;
        }
        if (read_exact_fd(fd, &ent, sizeof(ent)) != 0 ||
            read_exact_fd(fd, key, klen) != 0) {
            close(fd);
            return -EBADMSG;
        }
        key[klen] = '\0';
        if (!pc_meta_key_ok(key, klen)) {
            close(fd);
            return -EBADMSG;
        }
        crc = pc_meta_crc32_update(crc, &klen, sizeof(klen));
        crc = pc_meta_crc32_update(crc, &ent, sizeof(ent));
        crc = pc_meta_crc32_update(crc, key, klen);
        int r = db_apply_mem(db, key, klen, &ent);
        if (r != 0) {
            close(fd);
            return r;
        }
    }
    close(fd);
    crc ^= 0xFFFFFFFFu;
    if (crc != hdr.crc32) {
        db->count = 0u;
        return -EBADMSG;
    }
    return 0;
}

/* 重放 WAL：遇到末尾截断或校验失败的半写记录安全停止（保留已提交记录） */
static int db_replay_wal(pc_meta_db_t *db) {
    int fd = open(db->wal_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) return 0;
        return -errno;
    }
    struct stat st;
    if (fstat(fd, &st) != 0) {
        int e = -errno;
        close(fd);
        return e;
    }
    size_t valid_bytes = 0u;
    for (;;) {
        pc_meta_wal_rec_hdr_t hdr;
        ssize_t n = read(fd, &hdr, sizeof(hdr));
        if (n == 0) break;
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if ((size_t)n != sizeof(hdr) ||
            hdr.magic != PC_META_WAL_MAGIC ||
            hdr.version != PC_META_ABI_VER ||
            hdr.key_len == 0u || hdr.key_len >= PC_META_KEY_MAX) {
            break;
        }
        pc_meta_entry_t ent;
        char key[PC_META_KEY_MAX];
        if (read_exact_fd(fd, &ent, sizeof(ent)) != 0 ||
            read_exact_fd(fd, key, hdr.key_len) != 0) {
            break;
        }
        key[hdr.key_len] = '\0';
        uint32_t calc = pc_meta_wal_crc32(hdr.version, hdr.key_len, &ent, key);
        if (calc != hdr.crc32 || !pc_meta_key_ok(key, hdr.key_len)) {
            break;
        }
        int r = db_apply_mem(db, key, hdr.key_len, &ent);
        if (r != 0) {
            close(fd);
            return r;
        }
        valid_bytes += sizeof(hdr) + sizeof(ent) + hdr.key_len;
    }
    close(fd);
    db->wal_bytes = valid_bytes;
    return 0;
}

static int db_append_wal(pc_meta_db_t *db, const char *key, uint32_t key_len, const pc_meta_entry_t *entry) {
    uint8_t rec[sizeof(pc_meta_wal_rec_hdr_t) + sizeof(pc_meta_entry_t) + PC_META_KEY_MAX];
    pc_meta_entry_t norm = *entry;
    norm.path_hash = pc_meta_hash_path(key, key_len);
    pc_meta_wal_rec_hdr_t hdr;
    hdr.magic = PC_META_WAL_MAGIC;
    hdr.version = PC_META_ABI_VER;
    hdr.key_len = key_len;
    hdr.crc32 = pc_meta_wal_crc32(hdr.version, hdr.key_len, &norm, key);
    memcpy(rec, &hdr, sizeof(hdr));
    memcpy(rec + sizeof(hdr), &norm, sizeof(norm));
    memcpy(rec + sizeof(hdr) + sizeof(norm), key, key_len);
    size_t total = sizeof(hdr) + sizeof(norm) + key_len;

    int fd = open(db->wal_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0) return -errno;
    int r = write_all_fd(fd, rec, total);
    if (r == 0) r = sync_data_fd(fd);
    int c = close(fd);
    if (r == 0 && c != 0) r = -errno;
    if (r == 0) db->wal_bytes += total;
    return r;
}

int pc_meta_db_open(pc_meta_db_t *db, const char *meta_dir) {
    if (!db || !meta_dir || !meta_dir[0]) return -EINVAL;
    memset(db, 0, sizeof(*db));
    if (snprintf(db->dir, sizeof(db->dir), "%s", meta_dir) >= (int)sizeof(db->dir))
        return -ENAMETOOLONG;
    if (snprintf(db->db_path, sizeof(db->db_path), "%s/meta.db", meta_dir) >= (int)sizeof(db->db_path) ||
        snprintf(db->wal_path, sizeof(db->wal_path), "%s/meta.wal", meta_dir) >= (int)sizeof(db->wal_path) ||
        snprintf(db->lock_path, sizeof(db->lock_path), "%s/meta.lock", meta_dir) >= (int)sizeof(db->lock_path)) {
        return -ENAMETOOLONG;
    }
    if (mkdir(db->dir, 0700) != 0 && errno != EEXIST) return -errno;
    int r = db_load_snapshot(db);
    if (r != 0) {
        pc_meta_db_close(db);
        return r;
    }
    r = db_replay_wal(db);
    if (r != 0) {
        pc_meta_db_close(db);
        return r;
    }
    return 0;
}

void pc_meta_db_close(pc_meta_db_t *db) {
    if (!db) return;
    free(db->items);
    memset(db, 0, sizeof(*db));
}

int pc_meta_db_put(pc_meta_db_t *db, const char *key, const pc_meta_entry_t *entry) {
    if (!db || !key || !entry) return -EINVAL;
    size_t klen = strlen(key);
    if (!pc_meta_key_ok(key, klen)) return -EINVAL;
    if ((entry->flags & PC_META_FLAG_HAS_SELINUX) != 0u) {
        size_t slen = strnlen(entry->selinux_ctx, sizeof(entry->selinux_ctx));
        if (!pc_meta_selinux_ctx_ok(entry->selinux_ctx, slen)) return -EINVAL;
    }
    int r = db_append_wal(db, key, (uint32_t)klen, entry);
    if (r != 0) return r;
    r = db_apply_mem(db, key, (uint32_t)klen, entry);
    if (r != 0) return r;
    if (db->wal_bytes >= PC_META_WAL_COMPACT_BYTES) {
        (void)pc_meta_db_compact(db);
    }
    return 0;
}

int pc_meta_db_get(const pc_meta_db_t *db, const char *key, pc_meta_entry_t *out) {
    if (!db || !key || !out) return -EINVAL;
    size_t klen = strlen(key);
    if (!pc_meta_key_ok(key, klen)) return -EINVAL;
    uint64_t h = pc_meta_hash_path(key, klen);
    int idx = db_find_idx(db, key, (uint32_t)klen, h);
    if (idx < 0) return -ENOENT;
    *out = db->items[idx].entry;
    return 0;
}

int pc_meta_db_delete(pc_meta_db_t *db, const char *key) {
    if (!db || !key) return -EINVAL;
    size_t klen = strlen(key);
    if (!pc_meta_key_ok(key, klen)) return -EINVAL;
    pc_meta_entry_t tomb;
    memset(&tomb, 0, sizeof(tomb));
    tomb.flags = PC_META_FLAG_DELETED;
    return pc_meta_db_put(db, key, &tomb);
}

static int lock_fd_ex(int fd) {
    struct flock fl;
    memset(&fl, 0, sizeof(fl));
    fl.l_type = F_WRLCK;
    fl.l_whence = SEEK_SET;
    while (fcntl(fd, F_SETLKW, &fl) != 0) {
        if (errno == EINTR) continue;
        return -errno;
    }
    return 0;
}

static void unlock_fd(int fd) {
    struct flock fl;
    memset(&fl, 0, sizeof(fl));
    fl.l_type = F_UNLCK;
    fl.l_whence = SEEK_SET;
    (void)fcntl(fd, F_SETLK, &fl);
}

int pc_meta_db_compact(pc_meta_db_t *db) {
    if (!db || !db->dir[0]) return -EINVAL;
    int lfd = open(db->lock_path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lfd < 0) return -errno;
    int lr = lock_fd_ex(lfd);
    if (lr != 0) {
        close(lfd);
        return lr;
    }

    char tmp_db[576], tmp_wal[576];
    int n1 = snprintf(tmp_db, sizeof(tmp_db), "%s.tmp", db->db_path);
    int n2 = snprintf(tmp_wal, sizeof(tmp_wal), "%s.new", db->wal_path);
    if (n1 >= (int)sizeof(tmp_db) || n2 >= (int)sizeof(tmp_wal)) {
        unlock_fd(lfd);
        close(lfd);
        return -ENAMETOOLONG;
    }

    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < db->count; i++) {
        const pc_meta_db_item_t *it = &db->items[i];
        crc = pc_meta_crc32_update(crc, &it->key_len, sizeof(it->key_len));
        crc = pc_meta_crc32_update(crc, &it->entry, sizeof(it->entry));
        crc = pc_meta_crc32_update(crc, it->key, it->key_len);
    }
    crc ^= 0xFFFFFFFFu;

    pc_meta_db_hdr_t hdr;
    hdr.magic = PC_META_DB_MAGIC;
    hdr.version = PC_META_ABI_VER;
    hdr.count = (uint32_t)db->count;
    hdr.crc32 = crc;

    int fd = open(tmp_db, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        int e = -errno;
        unlock_fd(lfd);
        close(lfd);
        return e;
    }
    int r = write_all_fd(fd, &hdr, sizeof(hdr));
    for (size_t i = 0; r == 0 && i < db->count; i++) {
        const pc_meta_db_item_t *it = &db->items[i];
        r = write_all_fd(fd, &it->key_len, sizeof(it->key_len));
        if (r == 0) r = write_all_fd(fd, &it->entry, sizeof(it->entry));
        if (r == 0) r = write_all_fd(fd, it->key, it->key_len);
    }
    if (r == 0) r = fsync(fd) == 0 ? 0 : -errno;
    if (close(fd) != 0 && r == 0) r = -errno;
    if (r != 0) {
        unlink(tmp_db);
        unlock_fd(lfd);
        close(lfd);
        return r;
    }
    if (rename(tmp_db, db->db_path) != 0) {
        int e = -errno;
        unlink(tmp_db);
        unlock_fd(lfd);
        close(lfd);
        return e;
    }

    int wfd = open(tmp_wal, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (wfd >= 0) {
        if (fsync(wfd) == 0 && close(wfd) == 0 && rename(tmp_wal, db->wal_path) == 0) {
            db->wal_bytes = 0u;
        } else {
            unlink(tmp_wal);
        }
    }
    (void)sync_parent_dir(db->db_path);
    unlock_fd(lfd);
    close(lfd);
    return 0;
}

size_t pc_meta_db_count(const pc_meta_db_t *db) {
    return db ? db->count : 0u;
}

/* ---------------- _a / _b 双槽位描述符（slots.json 原子落盘） ---------------- */
static int is_hex64(const char *s) {
    if (!s || strlen(s) != 64u) return 0;
    for (int i = 0; i < 64; i++) {
        char c = s[i];
        int ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (!ok) return 0;
    }
    return 1;
}

static int rel_path_ok(const char *s) {
    if (!s || !s[0] || s[0] == '/' || strlen(s) >= 256u) return 0;
    for (size_t i = 0; s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x21u || c > 0x7Eu || c == '"' || c == '\\') return 0;
        if (s[i] == '.' && s[i + 1] == '.' &&
            (i == 0u || s[i - 1] == '/') &&
            (s[i + 2] == '\0' || s[i + 2] == '/')) {
            return 0;
        }
    }
    return 1;
}

int pc_slot_init(pc_slot_state_t *st, const char *image_rel_a, const char *sha256_a, uint32_t ver_a) {
    if (!st || !rel_path_ok(image_rel_a) || !is_hex64(sha256_a)) return -EINVAL;
    memset(st, 0, sizeof(*st));
    st->format_ver = 1u;
    st->active = PC_SLOT_A;
    st->previous = PC_SLOT_A;
    st->generation = 0u;
    snprintf(st->slots[PC_SLOT_A].image_rel, sizeof(st->slots[PC_SLOT_A].image_rel), "%s", image_rel_a);
    snprintf(st->slots[PC_SLOT_A].image_sha256, sizeof(st->slots[PC_SLOT_A].image_sha256), "%s", sha256_a);
    st->slots[PC_SLOT_A].version = ver_a;
    st->slots[PC_SLOT_A].boot_ok = 1u;
    st->slots[PC_SLOT_A].unbootable = 0u;
    return 0;
}

int pc_slot_stage_inactive(pc_slot_state_t *st, const char *image_rel, const char *sha256, uint32_t ver) {
    if (!st || st->active > 1u || !rel_path_ok(image_rel) || !is_hex64(sha256)) return -EINVAL;
    uint32_t target = st->active ^ 1u;
    snprintf(st->slots[target].image_rel, sizeof(st->slots[target].image_rel), "%s", image_rel);
    snprintf(st->slots[target].image_sha256, sizeof(st->slots[target].image_sha256), "%s", sha256);
    st->slots[target].version = ver;
    st->slots[target].boot_ok = 0u;
    st->slots[target].unbootable = 0u;
    return 0;
}

int pc_slot_switch(pc_slot_state_t *st) {
    if (!st || st->active > 1u) return -EINVAL;
    uint32_t target = st->active ^ 1u;
    if (!rel_path_ok(st->slots[target].image_rel) ||
        !is_hex64(st->slots[target].image_sha256) ||
        st->slots[target].unbootable != 0u) {
        return -EINVAL;
    }
    st->previous = st->active;
    st->active = target;
    st->generation++;
    return 0;
}

int pc_slot_mark_boot_ok(pc_slot_state_t *st) {
    if (!st || st->active > 1u) return -EINVAL;
    st->slots[st->active].boot_ok = 1u;
    st->slots[st->active].unbootable = 0u;
    return 0;
}

int pc_slot_rollback(pc_slot_state_t *st) {
    if (!st || st->active > 1u || st->previous > 1u) return -EINVAL;
    if (st->previous == st->active) return -ENOENT;
    uint32_t bad = st->active;
    uint32_t prev = st->previous;
    if (!rel_path_ok(st->slots[prev].image_rel) ||
        !is_hex64(st->slots[prev].image_sha256)) {
        return -EINVAL;
    }
    st->slots[bad].unbootable = 1u;
    st->slots[bad].boot_ok = 0u;
    st->active = prev;
    st->previous = bad;
    st->generation++;
    return 0;
}

int pc_slot_save_atomic(const char *path, const pc_slot_state_t *st) {
    if (!path || !st || st->active > 1u || st->previous > 1u) return -EINVAL;
    char tmp[576];
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) return -ENAMETOOLONG;
    char json[2048];
    int n = snprintf(json, sizeof(json),
        "{\n"
        "  \"format_ver\": %u,\n"
        "  \"active\": \"%s\",\n"
        "  \"previous\": \"%s\",\n"
        "  \"generation\": %llu,\n"
        "  \"slots\": {\n"
        "    \"_a\": {\"image_rel\": \"%s\", \"image_sha256\": \"%s\", \"version\": %u, \"boot_ok\": %u, \"unbootable\": %u},\n"
        "    \"_b\": {\"image_rel\": \"%s\", \"image_sha256\": \"%s\", \"version\": %u, \"boot_ok\": %u, \"unbootable\": %u}\n"
        "  }\n"
        "}\n",
        st->format_ver,
        st->active == PC_SLOT_A ? "_a" : "_b",
        st->previous == PC_SLOT_A ? "_a" : "_b",
        (unsigned long long)st->generation,
        st->slots[0].image_rel, st->slots[0].image_sha256,
        st->slots[0].version, st->slots[0].boot_ok, st->slots[0].unbootable,
        st->slots[1].image_rel, st->slots[1].image_sha256,
        st->slots[1].version, st->slots[1].boot_ok, st->slots[1].unbootable);
    if (n <= 0 || n >= (int)sizeof(json)) return -ENOMEM;

    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return -errno;
    int r = write_all_fd(fd, json, (size_t)n);
    if (r == 0) r = fsync(fd) == 0 ? 0 : -errno;
    if (close(fd) != 0 && r == 0) r = -errno;
    if (r != 0) {
        unlink(tmp);
        return r;
    }
    if (rename(tmp, path) != 0) {
        int e = -errno;
        unlink(tmp);
        return e;
    }
    (void)sync_parent_dir(path);
    return 0;
}

static int json_find_str(const char *json, const char *key, char *out, size_t cap) {
    const char *p = strstr(json, key);
    if (!p) return -ENOENT;
    p += strlen(key);
    while (*p == ' ' || *p == '\t' || *p == ':') p++;
    if (*p != '"') return -EBADMSG;
    p++;
    size_t i = 0u;
    while (*p && *p != '"') {
        if (i + 1u >= cap) return -ENAMETOOLONG;
        out[i++] = *p++;
    }
    if (*p != '"') return -EBADMSG;
    out[i] = '\0';
    return 0;
}

static int json_find_u64(const char *json, const char *key, uint64_t *out) {
    const char *p = strstr(json, key);
    if (!p) return -ENOENT;
    p += strlen(key);
    while (*p == ' ' || *p == '\t' || *p == ':') p++;
    if (*p < '0' || *p > '9') return -EBADMSG;
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(p, &end, 10);
    if (errno != 0 || end == p) return -EBADMSG;
    *out = (uint64_t)v;
    return 0;
}

static int parse_slot_obj(const char *section, pc_slot_info_t *info) {
    uint64_t v = 0u;
    if (json_find_str(section, "\"image_rel\"", info->image_rel, sizeof(info->image_rel)) != 0)
        return -EBADMSG;
    if (json_find_str(section, "\"image_sha256\"", info->image_sha256, sizeof(info->image_sha256)) != 0)
        return -EBADMSG;
    if (json_find_u64(section, "\"version\"", &v) != 0) return -EBADMSG;
    info->version = (uint32_t)v;
    if (json_find_u64(section, "\"boot_ok\"", &v) != 0) return -EBADMSG;
    info->boot_ok = (uint32_t)v;
    if (json_find_u64(section, "\"unbootable\"", &v) != 0) return -EBADMSG;
    info->unbootable = (uint32_t)v;
    if (info->image_rel[0] != '\0' && (!rel_path_ok(info->image_rel) || !is_hex64(info->image_sha256))) {
        return -EBADMSG;
    }
    return 0;
}

int pc_slot_load(const char *path, pc_slot_state_t *st) {
    if (!path || !st) return -EINVAL;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    char buf[2048];
    ssize_t n = read(fd, buf, sizeof(buf) - 1u);
    close(fd);
    if (n <= 0) return n == 0 ? -EBADMSG : -errno;
    buf[n] = '\0';

    memset(st, 0, sizeof(*st));
    uint64_t v = 0u;
    char active_s[8], prev_s[8];
    if (json_find_u64(buf, "\"format_ver\"", &v) != 0 || v != 1u) return -EBADMSG;
    st->format_ver = (uint32_t)v;
    if (json_find_str(buf, "\"active\"", active_s, sizeof(active_s)) != 0) return -EBADMSG;
    if (json_find_str(buf, "\"previous\"", prev_s, sizeof(prev_s)) != 0) return -EBADMSG;
    if (strcmp(active_s, "_a") == 0) st->active = PC_SLOT_A;
    else if (strcmp(active_s, "_b") == 0) st->active = PC_SLOT_B;
    else return -EBADMSG;
    if (strcmp(prev_s, "_a") == 0) st->previous = PC_SLOT_A;
    else if (strcmp(prev_s, "_b") == 0) st->previous = PC_SLOT_B;
    else return -EBADMSG;
    if (json_find_u64(buf, "\"generation\"", &st->generation) != 0) return -EBADMSG;

    const char *sa = strstr(buf, "\"_a\":");
    const char *sb = strstr(buf, "\"_b\":");
    if (!sa || !sb || sb <= sa) return -EBADMSG;
    if (parse_slot_obj(sa, &st->slots[PC_SLOT_A]) != 0) return -EBADMSG;
    if (parse_slot_obj(sb, &st->slots[PC_SLOT_B]) != 0) return -EBADMSG;
    return 0;
}
