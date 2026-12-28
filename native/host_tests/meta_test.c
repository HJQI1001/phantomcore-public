/* PhantomCore M3-2a: Sidecar 元数据 DB、WAL 强杀恢复、_a/_b 槽位、Sparse 与 EROFS 离线工具宿主机单测。 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "pc/pc_meta.h"

static int g_pass = 0;
static int g_fail = 0;

static void check_cond(int ok, const char *name) {
    if (ok) {
        g_pass++;
        printf("meta_test: PASS %s\n", name);
    } else {
        g_fail++;
        printf("meta_test: FAIL %s\n", name);
    }
}

static void put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void put_le64(uint8_t *p, uint64_t v) {
    put_le32(p, (uint32_t)(v & 0xFFFFFFFFu));
    put_le32(p + 4, (uint32_t)(v >> 32));
}

static void write_buf_file(const char *path, const uint8_t *buf, size_t len) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return;
    size_t done = 0u;
    while (done < len) {
        ssize_t w = write(fd, buf + done, len - done);
        if (w <= 0) break;
        done += (size_t)w;
    }
    close(fd);
}

static void test_abi_and_helpers(void) {
    check_cond(sizeof(pc_meta_entry_t) == 160u, "abi_pc_meta_entry_160");
    check_cond(sizeof(pc_meta_wal_rec_hdr_t) == 16u, "abi_wal_hdr_16");
    check_cond(sizeof(pc_meta_db_hdr_t) == 16u, "abi_db_hdr_16");
    check_cond(sizeof(pc_sparse_hdr_t) == 28u, "abi_sparse_hdr_28");
    check_cond(sizeof(pc_sparse_chunk_hdr_t) == 12u, "abi_sparse_chunk_hdr_12");

    uint64_t rd = pc_meta_makedev(10u, 99u);
    check_cond(pc_meta_major(rd) == 10u && pc_meta_minor(rd) == 99u, "rdev_roundtrip_10_99");
    uint64_t rd2 = pc_meta_makedev(136u, 512u);
    check_cond(pc_meta_major(rd2) == 136u && pc_meta_minor(rd2) == 512u, "rdev_roundtrip_large");

    check_cond(pc_meta_key_ok("/system/bin/app", 15u), "key_ok_valid");
    check_cond(!pc_meta_key_ok("relative/path", 13u), "key_reject_relative");
    check_cond(!pc_meta_key_ok("/a/../b", 7u), "key_reject_traversal");
    check_cond(pc_meta_selinux_ctx_ok("u:object_r:system_file:s0", 25u), "selinux_ok");
    check_cond(!pc_meta_selinux_ctx_ok("bad\nctx", 7u), "selinux_reject_ctrl");
}

static void test_sidecar_wal_and_crash(const char *root) {
    char dir[256];
    snprintf(dir, sizeof(dir), "%s/meta", root);

    pc_meta_db_t db;
    check_cond(pc_meta_db_open(&db, dir) == 0, "meta_db_open_new");

    pc_meta_entry_t e_suid;
    memset(&e_suid, 0, sizeof(e_suid));
    e_suid.uid = 1023u;
    e_suid.gid = 1024u;
    e_suid.mode = S_IFREG | 04755u;
    e_suid.flags = PC_META_FLAG_HAS_UID_GID | PC_META_FLAG_HAS_MODE | PC_META_FLAG_HAS_SELINUX;
    snprintf(e_suid.selinux_ctx, sizeof(e_suid.selinux_ctx), "u:object_r:system_file:s0");
    check_cond(pc_meta_db_put(&db, "/system/bin/tool", &e_suid) == 0, "meta_put_suid");

    pc_meta_entry_t e_chr;
    memset(&e_chr, 0, sizeof(e_chr));
    e_chr.uid = 0u;
    e_chr.gid = 1007u;
    e_chr.mode = S_IFCHR | 0660u;
    e_chr.rdev = pc_meta_makedev(10u, 99u);
    e_chr.flags = PC_META_FLAG_HAS_UID_GID | PC_META_FLAG_HAS_MODE | PC_META_FLAG_HAS_RDEV;
    check_cond(pc_meta_db_put(&db, "/dev/pc_node", &e_chr) == 0, "meta_put_chr");

    pc_meta_entry_t e_link;
    memset(&e_link, 0, sizeof(e_link));
    e_link.uid = 1000u;
    e_link.gid = 1000u;
    e_link.mode = S_IFLNK | 0777u;
    e_link.flags = PC_META_FLAG_HAS_UID_GID | PC_META_FLAG_HAS_MODE | PC_META_FLAG_HAS_SELINUX;
    snprintf(e_link.selinux_ctx, sizeof(e_link.selinux_ctx), "u:object_r:vendor_file:s0");
    check_cond(pc_meta_db_put(&db, "/vendor/link_a", &e_link) == 0, "meta_put_link");

    pc_meta_entry_t e_del;
    memset(&e_del, 0, sizeof(e_del));
    e_del.uid = 2000u;
    e_del.flags = PC_META_FLAG_HAS_UID_GID;
    check_cond(pc_meta_db_put(&db, "/tmp/gone", &e_del) == 0, "meta_put_temp");
    check_cond(pc_meta_db_delete(&db, "/tmp/gone") == 0, "meta_delete_temp");
    check_cond(pc_meta_db_count(&db) == 3u, "meta_count_3");
    pc_meta_db_close(&db);

    /* 子进程写入后被 SIGKILL 强杀，验证父进程重放零丢失 */
    int pfd[2];
    check_cond(pipe(pfd) == 0, "meta_sigkill_pipe");
    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        pc_meta_db_t cdb;
        if (pc_meta_db_open(&cdb, dir) != 0) _exit(10);
        pc_meta_entry_t ec;
        memset(&ec, 0, sizeof(ec));
        ec.uid = 1055u;
        ec.gid = 1056u;
        ec.mode = S_IFREG | 02755u;
        ec.flags = PC_META_FLAG_HAS_UID_GID | PC_META_FLAG_HAS_MODE | PC_META_FLAG_HAS_SELINUX;
        snprintf(ec.selinux_ctx, sizeof(ec.selinux_ctx), "u:object_r:app_data_file:s0");
        if (pc_meta_db_put(&cdb, "/data/crash_survive", &ec) != 0) _exit(11);
        char b = 'K';
        (void)write(pfd[1], &b, 1);
        for (;;) pause();
    }
    close(pfd[1]);
    char sig = 0;
    check_cond(read(pfd[0], &sig, 1) == 1 && sig == 'K', "meta_child_committed");
    close(pfd[0]);
    kill(pid, SIGKILL);
    int st = 0;
    (void)waitpid(pid, &st, 0);
    check_cond(WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL, "meta_child_sigkilled");

    /* 在 WAL 末尾追加半写损坏字节，模拟掉电截断 */
    char wal[300];
    snprintf(wal, sizeof(wal), "%s/meta.wal", dir);
    int wfd = open(wal, O_WRONLY | O_APPEND);
    check_cond(wfd >= 0, "meta_corrupt_tail_open");
    const uint8_t junk[9] = { 0x57, 0x4D, 0x43, 0x50, 0x01, 0x00, 0x00, 0x00, 0xAA };
    check_cond(write(wfd, junk, sizeof(junk)) == (ssize_t)sizeof(junk), "meta_corrupt_tail_write");
    close(wfd);

    pc_meta_db_t rdb;
    check_cond(pc_meta_db_open(&rdb, dir) == 0, "meta_reopen_after_sigkill");
    pc_meta_entry_t got;
    check_cond(pc_meta_db_get(&rdb, "/system/bin/tool", &got) == 0 &&
               got.uid == 1023u && got.gid == 1024u &&
               got.mode == (S_IFREG | 04755u) &&
               strcmp(got.selinux_ctx, "u:object_r:system_file:s0") == 0,
               "meta_verify_suid_selinux");
    check_cond(pc_meta_db_get(&rdb, "/dev/pc_node", &got) == 0 &&
               got.mode == (S_IFCHR | 0660u) &&
               pc_meta_major(got.rdev) == 10u && pc_meta_minor(got.rdev) == 99u,
               "meta_verify_chr_rdev");
    check_cond(pc_meta_db_get(&rdb, "/vendor/link_a", &got) == 0 &&
               got.uid == 1000u && got.mode == (S_IFLNK | 0777u),
               "meta_verify_symlink");
    check_cond(pc_meta_db_get(&rdb, "/data/crash_survive", &got) == 0 &&
               got.uid == 1055u && got.gid == 1056u &&
               got.mode == (S_IFREG | 02755u) &&
               strcmp(got.selinux_ctx, "u:object_r:app_data_file:s0") == 0,
               "meta_verify_sigkill_zero_loss");
    check_cond(pc_meta_db_get(&rdb, "/tmp/gone", &got) == -ENOENT, "meta_verify_deleted");

    /* 压缩后再重开验证快照一致 */
    check_cond(pc_meta_db_compact(&rdb) == 0, "meta_compact_ok");
    pc_meta_db_close(&rdb);
    pc_meta_db_t cdb2;
    check_cond(pc_meta_db_open(&cdb2, dir) == 0 && pc_meta_db_count(&cdb2) == 4u,
               "meta_reopen_after_compact");
    check_cond(pc_meta_db_get(&cdb2, "/data/crash_survive", &got) == 0 &&
               got.mode == (S_IFREG | 02755u),
               "meta_verify_after_compact");
    pc_meta_db_close(&cdb2);
}

static void test_slots_ab(const char *root) {
    char spath[256];
    snprintf(spath, sizeof(spath), "%s/slots.json", root);
    const char *sha_a = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    const char *sha_b = "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210";

    pc_slot_state_t st;
    check_cond(pc_slot_init(&st, "images/system_a.img", sha_a, 1u) == 0, "slot_init_a");
    check_cond(pc_slot_stage_inactive(&st, "../escape.img", sha_b, 2u) == -EINVAL, "slot_reject_traversal");
    check_cond(pc_slot_stage_inactive(&st, "images/system_b.img", "badsha", 2u) == -EINVAL, "slot_reject_bad_sha");
    check_cond(pc_slot_stage_inactive(&st, "images/system_b.img", sha_b, 2u) == 0, "slot_stage_b");
    check_cond(pc_slot_switch(&st) == 0, "slot_switch_to_b");
    check_cond(st.active == PC_SLOT_B && st.previous == PC_SLOT_A && st.generation == 1u, "slot_state_b");
    check_cond(pc_slot_save_atomic(spath, &st) == 0, "slot_save_atomic_b");

    pc_slot_state_t loaded;
    check_cond(pc_slot_load(spath, &loaded) == 0, "slot_load_b");
    check_cond(loaded.active == PC_SLOT_B && loaded.previous == PC_SLOT_A &&
               strcmp(loaded.slots[PC_SLOT_B].image_sha256, sha_b) == 0,
               "slot_loaded_matches_b");

    check_cond(pc_slot_rollback(&loaded) == 0, "slot_rollback_to_a");
    check_cond(loaded.active == PC_SLOT_A && loaded.previous == PC_SLOT_B &&
               loaded.generation == 2u && loaded.slots[PC_SLOT_B].unbootable == 1u &&
               strcmp(loaded.slots[PC_SLOT_A].image_sha256, sha_a) == 0,
               "slot_rollback_state_ok");
    check_cond(pc_slot_switch(&loaded) == -EINVAL, "slot_block_unbootable_reswitch");
    check_cond(pc_slot_save_atomic(spath, &loaded) == 0, "slot_save_rollback");
}

static void test_sparse_expand(const char *root) {
    const uint32_t blk_sz = 1u << 12; /* PC_ALLOW:Sparse 测试块大小 4 KiB */
    const uint32_t total_blks = 4u;
    size_t raw_len = (size_t)blk_sz * total_blks;
    uint8_t *expected = (uint8_t *)calloc(1u, raw_len);
    check_cond(expected != NULL, "sparse_alloc_expected");
    if (!expected) return;

    /* 块 0: RAW，块 1: FILL(0xA55A1234)，块 2: DONT_CARE(全 0)，块 3: RAW */
    for (uint32_t i = 0; i < blk_sz; i++) expected[i] = (uint8_t)(i & 0xFFu);
    uint8_t fill_word[4] = { 0x34u, 0x12u, 0x5Au, 0xA5u };
    for (uint32_t i = 0; i < blk_sz; i += 4u) memcpy(expected + blk_sz + i, fill_word, 4u);
    for (uint32_t i = 0; i < blk_sz; i++) expected[3u * blk_sz + i] = (uint8_t)((i * 3u + 7u) & 0xFFu);

    uint32_t full_crc = pc_sparse_crc32_update(0u, expected, raw_len);

    size_t sparse_cap = 28u + 5u * 12u + 2u * blk_sz + 8u;
    uint8_t *sbuf = (uint8_t *)calloc(1u, sparse_cap);
    size_t pos = 0u;
    put_le32(sbuf + 0, PC_SPARSE_MAGIC);
    put_le16(sbuf + 4, 1u);
    put_le16(sbuf + 6, 0u);
    put_le16(sbuf + 8, 28u);
    put_le16(sbuf + 10, 12u);
    put_le32(sbuf + 12, blk_sz);
    put_le32(sbuf + 16, total_blks);
    put_le32(sbuf + 20, 5u);
    put_le32(sbuf + 24, full_crc);
    pos = 28u;

    /* Chunk 0: RAW */
    put_le16(sbuf + pos, PC_SPARSE_CHUNK_RAW);
    put_le32(sbuf + pos + 4, 1u);
    put_le32(sbuf + pos + 8, 12u + blk_sz);
    pos += 12u;
    memcpy(sbuf + pos, expected, blk_sz);
    pos += blk_sz;

    /* Chunk 1: FILL */
    put_le16(sbuf + pos, PC_SPARSE_CHUNK_FILL);
    put_le32(sbuf + pos + 4, 1u);
    put_le32(sbuf + pos + 8, 12u + 4u);
    pos += 12u;
    memcpy(sbuf + pos, fill_word, 4u);
    pos += 4u;

    /* Chunk 2: DONT_CARE */
    put_le16(sbuf + pos, PC_SPARSE_CHUNK_DONT_CARE);
    put_le32(sbuf + pos + 4, 1u);
    put_le32(sbuf + pos + 8, 12u);
    pos += 12u;

    /* Chunk 3: RAW */
    put_le16(sbuf + pos, PC_SPARSE_CHUNK_RAW);
    put_le32(sbuf + pos + 4, 1u);
    put_le32(sbuf + pos + 8, 12u + blk_sz);
    pos += 12u;
    memcpy(sbuf + pos, expected + 3u * blk_sz, blk_sz);
    pos += blk_sz;

    /* Chunk 4: CRC32 */
    put_le16(sbuf + pos, PC_SPARSE_CHUNK_CRC32);
    put_le32(sbuf + pos + 4, 0u);
    put_le32(sbuf + pos + 8, 12u + 4u);
    pos += 12u;
    put_le32(sbuf + pos, full_crc);
    pos += 4u;

    char sp_in[256], sp_out[256], sp_bad[256];
    snprintf(sp_in, sizeof(sp_in), "%s/test.simg", root);
    snprintf(sp_out, sizeof(sp_out), "%s/test.raw", root);
    snprintf(sp_bad, sizeof(sp_bad), "%s/bad.simg", root);
    write_buf_file(sp_in, sbuf, pos);

    pc_sparse_info_t info;
    check_cond(pc_sparse_expand_file(sp_in, sp_out, raw_len, &info) == 0, "sparse_expand_ok");
    check_cond(info.output_bytes == raw_len && info.crc_chunks == 1u &&
               info.computed_crc32 == full_crc, "sparse_info_matches");

    uint8_t d_exp[32], d_out[32];
    pc_sha256_buf(expected, raw_len, d_exp);
    check_cond(pc_sha256_file(sp_out, d_out) == 0 && memcmp(d_exp, d_out, 32u) == 0,
               "sparse_sha256_matches");

    /* 负例：超限输出被拒 */
    check_cond(pc_sparse_expand_file(sp_in, sp_out, raw_len - 1u, NULL) == -EFBIG,
               "sparse_reject_over_cap");

    /* 负例：CRC 篡改被拒且不残留半成品 */
    sbuf[pos - 1u] ^= 0xFFu;
    write_buf_file(sp_bad, sbuf, pos);
    char bad_out[256];
    snprintf(bad_out, sizeof(bad_out), "%s/bad.raw", root);
    check_cond(pc_sparse_expand_file(sp_bad, bad_out, raw_len, NULL) == -EBADMSG,
               "sparse_reject_bad_crc");
    check_cond(access(bad_out, F_OK) != 0, "sparse_bad_crc_no_leftover");

    free(sbuf);
    free(expected);
}

typedef struct erofs_collect {
    int      count;
    uint64_t alpha_nid;
    uint64_t beta_nid;
    int      saw_etc;
    int      saw_chr;
} erofs_collect_t;

static int erofs_cb(const pc_erofs_dirent_info_t *ent, void *user) {
    erofs_collect_t *c = (erofs_collect_t *)user;
    c->count++;
    if (strcmp(ent->path, "/etc") == 0) c->saw_etc = 1;
    if (strcmp(ent->path, "/etc/alpha.txt") == 0) c->alpha_nid = ent->nid;
    if (strcmp(ent->path, "/etc/beta.txt") == 0) c->beta_nid = ent->nid;
    if (strcmp(ent->path, "/dev_chr") == 0 && S_ISCHR(ent->mode)) c->saw_chr = 1;
    return 0;
}

static void write_erofs_dir_entries(uint8_t *blk, const uint64_t *nids,
                                    const uint8_t *ftypes, const char **names,
                                    size_t nent, uint32_t *out_size) {
    uint16_t name_pos = (uint16_t)(nent * 12u);
    for (size_t i = 0; i < nent; i++) {
        put_le64(blk + i * 12u + 0, nids[i]);
        put_le16(blk + i * 12u + 8, name_pos);
        blk[i * 12u + 10] = ftypes[i];
        blk[i * 12u + 11] = 0u;
        size_t nl = strlen(names[i]);
        memcpy(blk + name_pos, names[i], nl);
        name_pos = (uint16_t)(name_pos + nl);
    }
    *out_size = name_pos;
}

static void test_erofs_readonly(const char *root) {
    const uint32_t blk_sz = 1u << 12; /* PC_ALLOW:EROFS 测试块大小 4 KiB */
    const uint32_t blocks = 6u;
    size_t img_len = (size_t)blk_sz * blocks;
    uint8_t *img = (uint8_t *)calloc(1u, img_len);
    check_cond(img != NULL, "erofs_alloc_img");
    if (!img) return;

    /* Block 0: superblock @ offset 1024 */
    uint8_t *sb = img + PC_EROFS_SUPER_OFF;
    put_le32(sb + 0, PC_EROFS_MAGIC);
    sb[12] = 12u; /* blkszbits=12 */
    put_le16(sb + 14, 0u); /* root_nid = 0 */
    put_le32(sb + 36, blocks);
    put_le32(sb + 40, 1u); /* meta_blkaddr = 1 */

    /* Block 1: inode 元数据区（以 32 B 槽位为单位）
     * nid 0: root dir (compact, 32 B, FLAT_PLAIN -> block 2)
     * nid 1: /etc dir (compact, 32 B, FLAT_PLAIN -> block 3)
     * nid 2: /etc/alpha.txt (compact, 32 B, FLAT_PLAIN -> block 4, >1 block -> 4200 B? 用 5120 B? 放 block 4..5!)
     * nid 3: /etc/beta.txt (extended, 64 B, FLAT_INLINE -> 内联 29 B!)
     * nid 5: /dev_chr (compact, 32 B, S_IFCHR) */
    uint8_t *meta = img + blk_sz;

    /* 准备 alpha 与 beta 真实内容 */
    const size_t alpha_len = 5000u;
    uint8_t *alpha = (uint8_t *)malloc(alpha_len);
    for (size_t i = 0; i < alpha_len; i++) alpha[i] = (uint8_t)((i * 17u + 3u) & 0xFFu);
    const char *beta = "erofs_flat_inline_payload_ok\n";
    const size_t beta_len = strlen(beta);

    /* Root dir block 2 */
    const uint64_t rnids[2] = { 1u, 5u };
    const uint8_t rtypes[2] = { 2u, 3u };
    const char *rnames[2] = { "etc", "dev_chr" };
    uint32_t root_dir_sz = 0u;
    write_erofs_dir_entries(img + 2u * blk_sz, rnids, rtypes, rnames, 2u, &root_dir_sz);

    /* /etc dir block 3 */
    const uint64_t enids[2] = { 2u, 3u };
    const uint8_t etypes[2] = { 1u, 1u };
    const char *enames[2] = { "alpha.txt", "beta.txt" };
    uint32_t etc_dir_sz = 0u;
    write_erofs_dir_entries(img + 3u * blk_sz, enids, etypes, enames, 2u, &etc_dir_sz);

    /* alpha 数据写入 block 4..5 */
    memcpy(img + 4u * blk_sz, alpha, alpha_len);

    /* nid 0: root dir */
    put_le16(meta + 0 * 32u + 0, (uint16_t)(PC_EROFS_LAYOUT_FLAT_PLAIN << 1));
    put_le16(meta + 0 * 32u + 4, (uint16_t)(S_IFDIR | 0755u));
    put_le32(meta + 0 * 32u + 8, root_dir_sz);
    put_le32(meta + 0 * 32u + 16, 2u);

    /* nid 1: /etc */
    put_le16(meta + 1 * 32u + 0, (uint16_t)(PC_EROFS_LAYOUT_FLAT_PLAIN << 1));
    put_le16(meta + 1 * 32u + 4, (uint16_t)(S_IFDIR | 0755u));
    put_le32(meta + 1 * 32u + 8, etc_dir_sz);
    put_le32(meta + 1 * 32u + 16, 3u);

    /* nid 2: /etc/alpha.txt (compact, FLAT_PLAIN) */
    put_le16(meta + 2 * 32u + 0, (uint16_t)(PC_EROFS_LAYOUT_FLAT_PLAIN << 1));
    put_le16(meta + 2 * 32u + 4, (uint16_t)(S_IFREG | 0644u));
    put_le32(meta + 2 * 32u + 8, (uint32_t)alpha_len);
    put_le32(meta + 2 * 32u + 16, 4u);

    /* nid 3: /etc/beta.txt (extended 64 B, FLAT_INLINE) */
    put_le16(meta + 3 * 32u + 0, (uint16_t)(1u | (PC_EROFS_LAYOUT_FLAT_INLINE << 1)));
    put_le16(meta + 3 * 32u + 4, (uint16_t)(S_IFREG | 0644u));
    put_le64(meta + 3 * 32u + 8, (uint64_t)beta_len);
    put_le32(meta + 3 * 32u + 16, 0u);
    memcpy(meta + 3 * 32u + 64u, beta, beta_len);

    /* nid 6: /dev_chr（beta 占 nid 3..4 的 64 B + 29 B 内联尾至偏移 189 < 192=6*32） */
    put_le64(img + 2u * blk_sz + 12u, 6u);
    put_le16(meta + 6 * 32u + 0, (uint16_t)(PC_EROFS_LAYOUT_FLAT_PLAIN << 1));
    put_le16(meta + 6 * 32u + 4, (uint16_t)(S_IFCHR | 0666u));
    put_le32(meta + 6 * 32u + 8, 0u);

    char er_path[256], alpha_out[256], beta_out[256], bad_path[256];
    snprintf(er_path, sizeof(er_path), "%s/test.erofs", root);
    snprintf(alpha_out, sizeof(alpha_out), "%s/alpha.out", root);
    snprintf(beta_out, sizeof(beta_out), "%s/beta.out", root);
    snprintf(bad_path, sizeof(bad_path), "%s/bad.erofs", root);
    write_buf_file(er_path, img, img_len);

    pc_erofs_img_t eimg;
    check_cond(pc_erofs_open(&eimg, er_path) == 0, "erofs_open_ok");
    erofs_collect_t col;
    memset(&col, 0, sizeof(col));
    check_cond(pc_erofs_walk(&eimg, erofs_cb, &col) == 0, "erofs_walk_ok");
    check_cond(col.count == 4 && col.saw_etc && col.saw_chr &&
               col.alpha_nid == 2u && col.beta_nid == 3u,
               "erofs_manifest_ok");

    uint8_t da_exp[32], da_out[32], db_exp[32], db_out[32];
    pc_sha256_buf(alpha, alpha_len, da_exp);
    check_cond(pc_erofs_extract_file(&eimg, col.alpha_nid, alpha_out) == 0 &&
               pc_sha256_file(alpha_out, da_out) == 0 &&
               memcmp(da_exp, da_out, 32u) == 0,
               "erofs_alpha_flat_plain_sha256");

    pc_sha256_buf(beta, beta_len, db_exp);
    check_cond(pc_erofs_extract_file(&eimg, col.beta_nid, beta_out) == 0 &&
               pc_sha256_file(beta_out, db_out) == 0 &&
               memcmp(db_exp, db_out, 32u) == 0,
               "erofs_beta_flat_inline_sha256");
    pc_erofs_close(&eimg);

    /* 负例：损坏 magic 被拒 */
    img[PC_EROFS_SUPER_OFF] ^= 0xFFu;
    write_buf_file(bad_path, img, img_len);
    check_cond(pc_erofs_open(&eimg, bad_path) == -EBADMSG, "erofs_reject_bad_magic");
    img[PC_EROFS_SUPER_OFF] ^= 0xFFu;

    /* 负例：截断镜像、非法 blkszbits、blocks 越界、压缩布局、非法目录项、自环与越界块地址 */
    char fz_path[256];
    snprintf(fz_path, sizeof(fz_path), "%s/fuzz.erofs", root);
    write_buf_file(fz_path, img, 512u);
    check_cond(pc_erofs_open(&eimg, fz_path) == -EBADMSG, "erofs_reject_truncated_sb");

    uint8_t saved_bits = img[PC_EROFS_SUPER_OFF + 12];
    img[PC_EROFS_SUPER_OFF + 12] = 8u;
    write_buf_file(fz_path, img, img_len);
    check_cond(pc_erofs_open(&eimg, fz_path) == -EBADMSG, "erofs_reject_blkszbits_8");
    img[PC_EROFS_SUPER_OFF + 12] = 17u;
    write_buf_file(fz_path, img, img_len);
    check_cond(pc_erofs_open(&eimg, fz_path) == -EBADMSG, "erofs_reject_blkszbits_17");
    img[PC_EROFS_SUPER_OFF + 12] = saved_bits;

    put_le32(sb + 36, 0u);
    write_buf_file(fz_path, img, img_len);
    check_cond(pc_erofs_open(&eimg, fz_path) == -EBADMSG, "erofs_reject_zero_blocks");
    put_le32(sb + 36, blocks + 10u);
    write_buf_file(fz_path, img, img_len);
    check_cond(pc_erofs_open(&eimg, fz_path) == -EBADMSG, "erofs_reject_blocks_overflow");
    put_le32(sb + 36, blocks);

    uint8_t *mut = (uint8_t *)malloc(img_len);
    check_cond(mut != NULL, "erofs_alloc_mut");
    if (mut) {
        /* 压缩布局 layout=1 必须拒收并返回 -EOPNOTSUPP */
        memcpy(mut, img, img_len);
        put_le16(mut + blk_sz + 2 * 32u + 0, (uint16_t)(1u << 1));
        write_buf_file(fz_path, mut, img_len);
        uint8_t *ob = NULL;
        size_t ol = 0u;
        check_cond(pc_erofs_open(&eimg, fz_path) == 0 &&
                   pc_erofs_extract_to_buf(&eimg, 2u, &ob, &ol) == -EOPNOTSUPP && ob == NULL,
                   "erofs_reject_compressed_layout");
        pc_erofs_close(&eimg);

        /* 非法 nameoff0（未按 12 对齐） */
        memcpy(mut, img, img_len);
        put_le16(mut + 2u * blk_sz + 8u, 13u);
        write_buf_file(fz_path, mut, img_len);
        memset(&col, 0, sizeof(col));
        check_cond(pc_erofs_open(&eimg, fz_path) == 0 &&
                   pc_erofs_walk(&eimg, erofs_cb, &col) == -EBADMSG,
                   "erofs_reject_bad_nameoff0");
        pc_erofs_close(&eimg);

        /* 目录项名含 '/' 必须拒收 */
        memcpy(mut, img, img_len);
        mut[2u * blk_sz + 24u] = '/';
        write_buf_file(fz_path, mut, img_len);
        memset(&col, 0, sizeof(col));
        check_cond(pc_erofs_open(&eimg, fz_path) == 0 &&
                   pc_erofs_walk(&eimg, erofs_cb, &col) == -EBADMSG,
                   "erofs_reject_slash_in_name");
        pc_erofs_close(&eimg);

        /* 目录 NID 自环（root -> root）必须返回 -ELOOP */
        memcpy(mut, img, img_len);
        put_le64(mut + 2u * blk_sz + 0u, 0u);
        write_buf_file(fz_path, mut, img_len);
        memset(&col, 0, sizeof(col));
        check_cond(pc_erofs_open(&eimg, fz_path) == 0 &&
                   pc_erofs_walk(&eimg, erofs_cb, &col) == -ELOOP,
                   "erofs_reject_dir_loop");
        pc_erofs_close(&eimg);

        /* 越界 raw_blkaddr 必须拒收 */
        memcpy(mut, img, img_len);
        put_le32(mut + blk_sz + 2 * 32u + 16u, 99u);
        write_buf_file(fz_path, mut, img_len);
        ob = NULL;
        ol = 0u;
        check_cond(pc_erofs_open(&eimg, fz_path) == 0 &&
                   pc_erofs_extract_to_buf(&eimg, 2u, &ob, &ol) == -EBADMSG && ob == NULL,
                   "erofs_reject_oob_blkaddr");
        pc_erofs_close(&eimg);
        free(mut);
    }

    free(alpha);
    free(img);
}

static void test_sparse_fuzz_negatives(const char *root) {
    const uint32_t blk_sz = 1u << 12; /* PC_ALLOW:Sparse 负例测试块大小 4 KiB */
    char in_p[256], out_p[256];
    snprintf(in_p, sizeof(in_p), "%s/fuzz.simg", root);
    snprintf(out_p, sizeof(out_p), "%s/fuzz.raw", root);

    uint8_t short_hdr[12] = { 0 };
    write_buf_file(in_p, short_hdr, sizeof(short_hdr));
    check_cond(pc_sparse_expand_file(in_p, out_p, blk_sz * 4u, NULL) == -EBADMSG &&
               access(out_p, F_OK) != 0, "sparse_neg_truncated_hdr");

    uint8_t h[28];
    memset(h, 0, sizeof(h));
    put_le32(h + 0, 0xDEADBEEFu);
    put_le16(h + 4, 1u);
    put_le16(h + 8, 28u);
    put_le16(h + 10, 12u);
    put_le32(h + 12, blk_sz);
    put_le32(h + 16, 1u);
    write_buf_file(in_p, h, sizeof(h));
    check_cond(pc_sparse_expand_file(in_p, out_p, blk_sz * 4u, NULL) == -EBADMSG,
               "sparse_neg_bad_magic");

    put_le32(h + 0, PC_SPARSE_MAGIC);
    put_le16(h + 4, 2u);
    write_buf_file(in_p, h, sizeof(h));
    check_cond(pc_sparse_expand_file(in_p, out_p, blk_sz * 4u, NULL) == -EBADMSG,
               "sparse_neg_bad_major");

    put_le16(h + 4, 1u);
    put_le32(h + 12, blk_sz + 1u);
    write_buf_file(in_p, h, sizeof(h));
    check_cond(pc_sparse_expand_file(in_p, out_p, blk_sz * 4u, NULL) == -EBADMSG,
               "sparse_neg_unaligned_blksz");

    put_le32(h + 12, blk_sz);
    put_le32(h + 20, 1u);
    /* 未知 chunk 类型 0xCAC9 */
    uint8_t c1[40];
    memcpy(c1, h, 28u);
    put_le16(c1 + 28u, 0xCAC9u);
    put_le32(c1 + 32u, 1u);
    put_le32(c1 + 36u, 12u);
    write_buf_file(in_p, c1, sizeof(c1));
    check_cond(pc_sparse_expand_file(in_p, out_p, blk_sz * 4u, NULL) == -EOPNOTSUPP &&
               access(out_p, F_OK) != 0, "sparse_neg_unknown_chunk");

    /* total_sz 小于 chunk_hdr_sz */
    put_le16(c1 + 28u, PC_SPARSE_CHUNK_DONT_CARE);
    put_le32(c1 + 36u, 4u);
    write_buf_file(in_p, c1, sizeof(c1));
    check_cond(pc_sparse_expand_file(in_p, out_p, blk_sz * 4u, NULL) == -EBADMSG,
               "sparse_neg_total_sz_lt_hdr");

    /* DONT_CARE 携带非零载荷 */
    put_le32(c1 + 36u, 16u);
    write_buf_file(in_p, c1, sizeof(c1));
    check_cond(pc_sparse_expand_file(in_p, out_p, blk_sz * 4u, NULL) == -EBADMSG,
               "sparse_neg_dont_care_payload");

    /* FILL 载荷长度不为 4 */
    put_le16(c1 + 28u, PC_SPARSE_CHUNK_FILL);
    put_le32(c1 + 36u, 12u + 8u);
    write_buf_file(in_p, c1, sizeof(c1));
    check_cond(pc_sparse_expand_file(in_p, out_p, blk_sz * 4u, NULL) == -EBADMSG,
               "sparse_neg_fill_bad_len");

    /* RAW 声明 1 块但文件被截断 */
    put_le16(c1 + 28u, PC_SPARSE_CHUNK_RAW);
    put_le32(c1 + 36u, 12u + blk_sz);
    write_buf_file(in_p, c1, sizeof(c1));
    check_cond(pc_sparse_expand_file(in_p, out_p, blk_sz * 4u, NULL) == -EBADMSG &&
               access(out_p, F_OK) != 0, "sparse_neg_raw_truncated");

    /* 总块数不足（声明 2 块但仅提供 1 块 DONT_CARE） */
    put_le32(c1 + 16u, 2u);
    put_le16(c1 + 28u, PC_SPARSE_CHUNK_DONT_CARE);
    put_le32(c1 + 32u, 1u);
    put_le32(c1 + 36u, 12u);
    write_buf_file(in_p, c1, sizeof(c1));
    check_cond(pc_sparse_expand_file(in_p, out_p, blk_sz * 4u, NULL) == -EBADMSG &&
               access(out_p, F_OK) != 0, "sparse_neg_short_total_blks");

    /* 文件头 image_checksum 不匹配 */
    put_le32(c1 + 16u, 1u);
    put_le32(c1 + 24u, 0x12345678u);
    write_buf_file(in_p, c1, sizeof(c1));
    check_cond(pc_sparse_expand_file(in_p, out_p, blk_sz * 4u, NULL) == -EBADMSG &&
               access(out_p, F_OK) != 0, "sparse_neg_bad_header_checksum");
}

int main(void) {
    char root[128];
    snprintf(root, sizeof(root), "/tmp/pc_meta_test_%ld", (long)getpid());
    if (mkdir(root, 0700) != 0 && errno != EEXIST) {
        printf("meta_test: FAIL mkdir %s errno=%d\n", root, errno);
        return 1;
    }

    test_abi_and_helpers();
    test_sidecar_wal_and_crash(root);
    test_slots_ab(root);
    test_sparse_expand(root);
    test_sparse_fuzz_negatives(root);
    test_erofs_readonly(root);

    printf("meta_test: summary pass=%d fail=%d result=%s\n",
           g_pass, g_fail, g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}
