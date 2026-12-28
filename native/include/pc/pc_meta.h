/* PhantomCore M3-2a: 双态虚拟分区、Sidecar 元数据 DB、WAL 格式、_a/_b 槽位描述符与 Sparse/EROFS 离线工具接口。
 * 设计要点（见 docs/PHASE3_ARCH.md §6.1）：
 *  - pc_meta_entry_t 严格固定 160 字节 ABI，与文件系统/平台无关；
 *  - WAL 与快照 DB 二进制格式在 freestanding 引擎与 POSIX workbench 间逐字节一致；
 *  - Android Sparse（0xED26FF3A）与 EROFS（0xE0F5E1E2）均为净室 C17 实现，零挂载、零 GPLv2 依赖。 */
#ifndef PC_META_H
#define PC_META_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------- Sidecar 元数据条目 ABI ---------------- */
#define PC_META_FLAG_HAS_SELINUX (1u << 0) /* selinux_ctx 字段有效 */
#define PC_META_FLAG_WHITEOUT    (1u << 1) /* 虚拟删除掩盖标记 */
#define PC_META_FLAG_DELETED     (1u << 2) /* WAL 墓碑（条目已删除） */
#define PC_META_FLAG_HAS_UID_GID (1u << 3) /* uid/gid 字段有效 */
#define PC_META_FLAG_HAS_MODE    (1u << 4) /* mode 字段有效（含 04755/02755 及类型位） */
#define PC_META_FLAG_HAS_RDEV    (1u << 5) /* rdev 字段有效（字符/块设备节点） */

#define PC_META_ABI_VER          1u
#define PC_META_WAL_MAGIC        0x50434D57u /* "PCMW" */
#define PC_META_DB_MAGIC         0x50434D44u /* "PCMD" */
#define PC_META_KEY_MAX          512u
#define PC_META_WAL_COMPACT_BYTES 65536u     /* WAL 达 64 KiB 触发压缩 */

typedef struct pc_meta_entry {
    uint64_t path_hash;        /* 规范化 Guest 路径的 64 位 FNV-1a 哈希（配合键校验表） */
    uint64_t rdev;
    uint32_t uid;
    uint32_t gid;
    uint32_t mode;             /* 含 04755 / 02755 等特殊位与 S_IFCHR/S_IFBLK 类型位 */
    uint32_t flags;            /* bit0: has_selinux, bit1: whiteout, bit2: deleted */
    char     selinux_ctx[128];
} pc_meta_entry_t;

_Static_assert(sizeof(pc_meta_entry_t) == 160, "pc_meta_entry_t abi");

/* WAL 单条记录头（16 B），紧随其后为 pc_meta_entry_t（160 B）与 key[key_len] */
typedef struct pc_meta_wal_rec_hdr {
    uint32_t magic;
    uint32_t version;
    uint32_t key_len;
    uint32_t crc32;
} pc_meta_wal_rec_hdr_t;

_Static_assert(sizeof(pc_meta_wal_rec_hdr_t) == 16, "pc_meta_wal_rec_hdr_t abi");

/* 快照 DB 文件头（16 B），紧随其后为 count 条 [uint32_t key_len][pc_meta_entry_t][key[key_len]] */
typedef struct pc_meta_db_hdr {
    uint32_t magic;
    uint32_t version;
    uint32_t count;
    uint32_t crc32;
} pc_meta_db_hdr_t;

_Static_assert(sizeof(pc_meta_db_hdr_t) == 16, "pc_meta_db_hdr_t abi");

/* ---------------- 跨环境内联辅助函数（无 libc 依赖） ---------------- */

/* 计算规范化 Guest 路径的 64 位 FNV-1a 哈希 */
static inline uint64_t pc_meta_hash_path(const char *path, size_t len) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)(unsigned char)path[i];
        h *= 1099511628211ULL;
    }
    return h;
}

/* IEEE 802.3 CRC-32（反射多项式 0xEDB88320），初值传 0xFFFFFFFFu，结束时按位取反 */
static inline uint32_t pc_meta_crc32_update(uint32_t crc, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)p[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return crc;
}

static inline uint32_t pc_meta_crc32(const void *data, size_t len) {
    return pc_meta_crc32_update(0xFFFFFFFFu, data, len) ^ 0xFFFFFFFFu;
}

/* 计算单条 WAL 记录载荷校验值 */
static inline uint32_t pc_meta_wal_crc32(uint32_t ver, uint32_t key_len,
                                         const pc_meta_entry_t *e, const char *key) {
    uint32_t crc = 0xFFFFFFFFu;
    crc = pc_meta_crc32_update(crc, &ver, sizeof(ver));
    crc = pc_meta_crc32_update(crc, &key_len, sizeof(key_len));
    crc = pc_meta_crc32_update(crc, e, sizeof(*e));
    if (key && key_len > 0u) {
        crc = pc_meta_crc32_update(crc, key, key_len);
    }
    return crc ^ 0xFFFFFFFFu;
}

/* Linux 设备号编码/解码（与 glibc makedev/major/minor 兼容） */
static inline uint64_t pc_meta_makedev(uint32_t maj, uint32_t min) {
    uint64_t dev = 0u;
    dev |= ((uint64_t)(maj & 0x00000FFFu) << 8);
    dev |= ((uint64_t)(maj & 0xFFFFF000u) << 32);
    dev |= ((uint64_t)(min & 0x000000FFu));
    dev |= ((uint64_t)(min & 0xFFFFFF00u) << 12);
    return dev;
}

static inline uint32_t pc_meta_major(uint64_t rdev) {
    return (uint32_t)(((rdev >> 8) & 0x00000FFFu) | ((rdev >> 32) & 0xFFFFF000u));
}

static inline uint32_t pc_meta_minor(uint64_t rdev) {
    return (uint32_t)((rdev & 0x000000FFu) | ((rdev >> 12) & 0xFFFFFF00u));
}

/* 校验 SELinux 上下文字符串：仅允许可见 ASCII（0x21..0x7E），长度 1..127 */
static inline int pc_meta_selinux_ctx_ok(const char *s, size_t len) {
    if (!s || len == 0u || len >= sizeof(((pc_meta_entry_t *)0)->selinux_ctx)) return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x21u || c > 0x7Eu) return 0;
    }
    return 1;
}

/* 校验规范化 Guest 路径键：必须以 '/' 开头，禁止 NUL 与 '..' 路径穿越段 */
static inline int pc_meta_key_ok(const char *key, size_t len) {
    if (!key || len == 0u || len >= PC_META_KEY_MAX) return 0;
    if (key[0] != '/') return 0;
    for (size_t i = 0; i < len; i++) {
        if (key[i] == '\0') return 0;
        if (key[i] == '/' && i + 2u < len && key[i + 1u] == '.' && key[i + 2u] == '.') {
            if (i + 3u == len || key[i + 3u] == '/') return 0;
        }
    }
    return 1;
}

/* ---------------- AOSP Sparse CRC-32 ---------------- */
/* 与 AOSP libsparse 一致：初值 0，反射多项式 0xEDB88320，无末尾取反 */
static inline uint32_t pc_sparse_crc32_update(uint32_t crc, const void *buf, size_t len) {
    return pc_meta_crc32_update(crc, buf, len);
}

/* ---------------- _a / _b 双槽位描述符 ---------------- */
typedef enum pc_slot_id {
    PC_SLOT_A = 0,
    PC_SLOT_B = 1
} pc_slot_id_t;

typedef struct pc_slot_info {
    char     image_rel[256];   /* 相对实例目录的只读镜像路径（禁止绝对路径与 '..'） */
    char     image_sha256[65]; /* 64 位小写十六进制 SHA-256 + '\0' */
    uint32_t version;          /* 分区元数据版本号 */
    uint32_t boot_ok;          /* 1 表示该槽位已成功冷启动验证 */
    uint32_t unbootable;       /* 1 表示该槽位启动失败或已回退淘汰 */
} pc_slot_info_t;

typedef struct pc_slot_state {
    uint32_t       format_ver;
    uint32_t       active;     /* pc_slot_id_t */
    uint32_t       previous;   /* pc_slot_id_t */
    uint64_t       generation; /* 每次切换/回退单调递增 */
    pc_slot_info_t slots[2];
} pc_slot_state_t;

int pc_slot_init(pc_slot_state_t *st, const char *image_rel_a, const char *sha256_a, uint32_t ver_a);
int pc_slot_load(const char *path, pc_slot_state_t *st);
int pc_slot_save_atomic(const char *path, const pc_slot_state_t *st);
int pc_slot_stage_inactive(pc_slot_state_t *st, const char *image_rel, const char *sha256, uint32_t ver);
int pc_slot_switch(pc_slot_state_t *st);
int pc_slot_mark_boot_ok(pc_slot_state_t *st);
int pc_slot_rollback(pc_slot_state_t *st);

/* ---------------- 净室 SHA-256 工具 ---------------- */
void pc_sha256_buf(const void *data, size_t len, uint8_t digest[32]);
int  pc_sha256_file(const char *path, uint8_t digest[32]);
void pc_sha256_to_hex(const uint8_t digest[32], char hex_out[65]);

/* ---------------- POSIX Sidecar DB 接口 ---------------- */
typedef struct pc_meta_db_item {
    uint32_t        key_len;
    char            key[PC_META_KEY_MAX];
    pc_meta_entry_t entry;
} pc_meta_db_item_t;

typedef struct pc_meta_db {
    char               dir[512];
    char               db_path[544];
    char               wal_path[544];
    char               lock_path[544];
    pc_meta_db_item_t *items;
    size_t             count;
    size_t             cap;
    size_t             wal_bytes;
} pc_meta_db_t;

int    pc_meta_db_open(pc_meta_db_t *db, const char *meta_dir);
void   pc_meta_db_close(pc_meta_db_t *db);
int    pc_meta_db_put(pc_meta_db_t *db, const char *key, const pc_meta_entry_t *entry);
int    pc_meta_db_get(const pc_meta_db_t *db, const char *key, pc_meta_entry_t *out);
int    pc_meta_db_delete(pc_meta_db_t *db, const char *key);
int    pc_meta_db_compact(pc_meta_db_t *db);
size_t pc_meta_db_count(const pc_meta_db_t *db);

/* ---------------- Android Sparse（0xED26FF3A）流式展开 ---------------- */
#define PC_SPARSE_MAGIC           0xED26FF3Au
#define PC_SPARSE_CHUNK_RAW       0xCAC1u
#define PC_SPARSE_CHUNK_FILL      0xCAC2u
#define PC_SPARSE_CHUNK_DONT_CARE 0xCAC3u
#define PC_SPARSE_CHUNK_CRC32     0xCAC4u

typedef struct pc_sparse_hdr {
    uint32_t magic;          /* 0xED26FF3A */
    uint16_t major_version;  /* 1 */
    uint16_t minor_version;  /* 0 */
    uint16_t file_hdr_sz;    /* >= 28 */
    uint16_t chunk_hdr_sz;   /* >= 12 */
    uint32_t blk_sz;         /* 通常为 4 KiB，必须为 4 的倍数 */
    uint32_t total_blks;
    uint32_t total_chunks;
    uint32_t image_checksum;
} pc_sparse_hdr_t;

_Static_assert(sizeof(pc_sparse_hdr_t) == 28, "pc_sparse_hdr_t abi");

typedef struct pc_sparse_chunk_hdr {
    uint16_t chunk_type;
    uint16_t reserved1;
    uint32_t chunk_sz;       /* 输出块数量 */
    uint32_t total_sz;       /* 含块头的总输入字节数 */
} pc_sparse_chunk_hdr_t;

_Static_assert(sizeof(pc_sparse_chunk_hdr_t) == 12, "pc_sparse_chunk_hdr_t abi");

typedef struct pc_sparse_info {
    uint32_t blk_sz;
    uint32_t total_blks;
    uint32_t total_chunks;
    uint32_t crc_chunks;
    uint32_t computed_crc32;
    uint64_t output_bytes;
} pc_sparse_info_t;

int pc_sparse_expand_file(const char *in_path, const char *out_path,
                          uint64_t max_out_bytes, pc_sparse_info_t *info_out);

/* ---------------- EROFS（0xE0F5E1E2）只读解析与提取 ---------------- */
#define PC_EROFS_MAGIC              0xE0F5E1E2u
#define PC_EROFS_SUPER_OFF          1024u
#define PC_EROFS_LAYOUT_FLAT_PLAIN  0u
#define PC_EROFS_LAYOUT_FLAT_INLINE 2u

typedef struct pc_erofs_sb_info {
    uint32_t magic;
    uint32_t blk_sz;
    uint32_t blkszbits;
    uint32_t blocks;
    uint32_t meta_blkaddr;
    uint64_t root_nid;
} pc_erofs_sb_info_t;

typedef struct pc_erofs_dirent_info {
    char     path[PC_META_KEY_MAX];
    uint64_t nid;
    uint64_t size;
    uint32_t mode;
    uint8_t  file_type;
    uint8_t  layout;
} pc_erofs_dirent_info_t;

typedef struct pc_erofs_img {
    int                fd;
    uint64_t           file_size;
    pc_erofs_sb_info_t sb;
} pc_erofs_img_t;

typedef int (*pc_erofs_walk_cb)(const pc_erofs_dirent_info_t *ent, void *user);

int  pc_erofs_open(pc_erofs_img_t *img, const char *path);
void pc_erofs_close(pc_erofs_img_t *img);
int  pc_erofs_walk(const pc_erofs_img_t *img, pc_erofs_walk_cb cb, void *user);
int  pc_erofs_extract_to_buf(const pc_erofs_img_t *img, uint64_t nid,
                             uint8_t **buf_out, size_t *len_out);
int  pc_erofs_extract_file(const pc_erofs_img_t *img, uint64_t nid, const char *out_path);

#ifdef __cplusplus
}
#endif

#endif /* PC_META_H */
