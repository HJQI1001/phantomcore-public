/* PhantomCore M2-3a: pc_codectest —— Guest Codec2 代理枚举、Annex-B 解码与逐帧 SHA-256 校验（AC-208） */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/memfd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <unistd.h>
#include "guest_common.h"
#include "ndk_binder.h"
#include "pc/pc_hw.h"

#define PC_HW_SOCK "/dev/socket/" PC_POLY_SOCK_HW
#define IN_SLOTS   4u
#define OUT_SLOTS  4u

/* ==================== 紧凑 FIPS-180-4 SHA-256 实现 ==================== */
typedef struct {
    uint32_t h[8];
    uint64_t len_bits;
    uint8_t buf[64];
    size_t used;
} sha256_ctx_t;

static const uint32_t K256[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
};

static inline uint32_t rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32u - n)); }

static void sha256_block(sha256_ctx_t *c, const uint8_t b[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)b[i * 4] << 24) | ((uint32_t)b[i * 4 + 1] << 16) |
               ((uint32_t)b[i * 4 + 2] << 8) | (uint32_t)b[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = c->h[0], b0 = c->h[1], cc = c->h[2], d = c->h[3];
    uint32_t e = c->h[4], f = c->h[5], g = c->h[6], h = c->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + K256[i] + w[i];
        uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        uint32_t maj = (a & b0) ^ (a & cc) ^ (b0 & cc);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = cc; cc = b0; b0 = a; a = t1 + t2;
    }
    c->h[0] += a; c->h[1] += b0; c->h[2] += cc; c->h[3] += d;
    c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += h;
}

static void sha256_hex(const uint8_t *data, size_t len, char out[65]) {
    sha256_ctx_t c;
    c.h[0] = 0x6a09e667u; c.h[1] = 0xbb67ae85u; c.h[2] = 0x3c6ef372u; c.h[3] = 0xa54ff53au;
    c.h[4] = 0x510e527fu; c.h[5] = 0x9b05688cu; c.h[6] = 0x1f83d9abu; c.h[7] = 0x5be0cd19u;
    c.len_bits = (uint64_t)len * 8ull;
    c.used = 0;

    size_t off = 0;
    while (off + 64 <= len) {
        sha256_block(&c, data + off);
        off += 64;
    }
    c.used = len - off;
    if (c.used > 0) memcpy(c.buf, data + off, c.used);
    c.buf[c.used++] = 0x80u;
    if (c.used > 56) {
        while (c.used < 64) c.buf[c.used++] = 0;
        sha256_block(&c, c.buf);
        c.used = 0;
    }
    while (c.used < 56) c.buf[c.used++] = 0;
    for (int i = 0; i < 8; i++) {
        c.buf[56 + i] = (uint8_t)(c.len_bits >> (56 - i * 8));
    }
    sha256_block(&c, c.buf);

    static const char HEX[] = "0123456789abcdef";
    for (int i = 0; i < 8; i++) {
        for (int j = 0; j < 4; j++) {
            uint8_t byte = (uint8_t)(c.h[i] >> (24 - j * 8));
            out[i * 8 + j * 2] = HEX[(byte >> 4) & 0xf];
            out[i * 8 + j * 2 + 1] = HEX[byte & 0xf];
        }
    }
    out[64] = '\0';
}

/* ==================== 通信与辅助工具 ==================== */
static const char *arg_str(int argc, char **argv, const char *key, const char *def) {
    size_t kl = strlen(key);
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], key, kl) == 0) {
            if (argv[i][kl] == '=') return argv[i] + kl + 1;
            if (argv[i][kl] == 0 && i + 1 < argc) return argv[i + 1];
        }
    }
    return def;
}

static uint64_t count_self_fds(void) {
    DIR *d = opendir("/proc/self/fd");
    if (!d) return 0;
    uint64_t n = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        n++;
    }
    closedir(d);
    return n > 0 ? n - 1 : 0;
}

static int hw_connect(void) {
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, PC_HW_SOCK, sizeof sa.sun_path - 1);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int hw_send(int fd, uint16_t ch, uint16_t type, uint32_t seq,
                   const void *payload, uint32_t len, int attach_fd) {
    pc_hw_hdr_t h;
    memset(&h, 0, sizeof h);
    h.magic = PC_HW_MAGIC;
    h.version = PC_HW_VERSION;
    h.type = type;
    h.channel = ch;
    h.n_fds = attach_fd >= 0 ? 1u : 0u;
    h.seq = seq;
    h.len = len;

    struct iovec iov[2] = { { &h, sizeof h }, { (void *)payload, len } };
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = iov;
    msg.msg_iovlen = (payload && len > 0) ? 2 : 1;
    char cbuf[CMSG_SPACE(sizeof(int))];
    if (attach_fd >= 0) {
        memset(cbuf, 0, sizeof cbuf);
        msg.msg_control = cbuf;
        msg.msg_controllen = sizeof cbuf;
        struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_RIGHTS;
        cm->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(cm), &attach_fd, sizeof(int));
    }
    return sendmsg(fd, &msg, MSG_NOSIGNAL) >= (ssize_t)sizeof h ? 0 : -1;
}

static int hw_recv(int fd, pc_hw_hdr_t *h, void *buf, uint32_t cap) {
    struct iovec iov[2] = { { h, sizeof *h }, { buf, cap } };
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = iov;
    msg.msg_iovlen = 2;
    ssize_t n = recvmsg(fd, &msg, 0);
    if (n < (ssize_t)sizeof *h || pc_hw_validate_hdr(h) != PC_HW_OK) return -1;
    return 0;
}

static int create_sealed_shm(size_t total) {
    int fd = (int)syscall(__NR_memfd_create, "pc_codec", 1u /* MFD_CLOEXEC */ | 2u /* MFD_ALLOW_SEALING */);
    if (fd >= 0) {
        if (ftruncate(fd, (off_t)total) != 0) {
            close(fd);
            return -1;
        }
        (void)fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK);
        return fd;
    }
    /* 老内核无 memfd_create 时回落到 O_TMPFILE 或 unlink 私有文件（§4.5） */
    fd = open("/data/local/tmp", O_RDWR | O_CLOEXEC | O_TMPFILE, 0600);
    if (fd < 0) {
        char path[64];
        snprintf(path, sizeof path, "/data/local/tmp/.shm-c-%d", (int)getpid());
        fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd >= 0) (void)unlink(path);
    }
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)total) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int query_host_fds(int fd, uint64_t *out_fds) {
    uint8_t buf[PC_HW_MAX_MSG];
    pc_hw_hdr_t h;
    if (hw_send(fd, PC_CH_CODEC, PC_HW_STATS, 99, NULL, 0, -1) != 0) return -1;
    if (hw_recv(fd, &h, buf, sizeof buf) != 0 || h.type != PC_HW_STATS || h.len < sizeof(pc_hw_stats_t)) {
        return -1;
    }
    pc_hw_stats_t st;
    memcpy(&st, buf, sizeof st);
    *out_fds = st.open_fds;
    return 0;
}

/* ==================== Annex-B 码流解析 ==================== */
typedef struct nal_span {
    size_t off;
    size_t len;
    int is_csd;
    int is_vcl;
    int is_key;
} nal_span_t;

static size_t find_start_code(const uint8_t *buf, size_t len, size_t from, size_t *sc_len) {
    for (size_t i = from; i + 3 <= len; i++) {
        if (buf[i] == 0 && buf[i + 1] == 0) {
            if (buf[i + 2] == 1) { *sc_len = 3; return i; }
            if (i + 4 <= len && buf[i + 2] == 0 && buf[i + 3] == 1) { *sc_len = 4; return i; }
        }
    }
    *sc_len = 0;
    return len;
}

typedef struct au_slice {
    size_t off;
    size_t len;
    int is_key;
} au_slice_t;

static int parse_annexb(const uint8_t *data, size_t len, uint32_t mime,
                        uint8_t **out_csd, size_t *out_csd_len,
                        au_slice_t **out_aus, size_t *out_au_cnt) {
    size_t pos = 0, sc_len = 0;
    size_t cap = 64, n_nals = 0;
    nal_span_t *nals = malloc(cap * sizeof *nals);
    if (!nals) return -1;

    while (pos < len) {
        size_t s = find_start_code(data, len, pos, &sc_len);
        if (sc_len == 0) break;
        size_t body = s + sc_len;
        size_t next_sc = 0;
        size_t e = find_start_code(data, len, body, &next_sc);
        if (e > body) {
            if (n_nals == cap) {
                cap *= 2;
                nal_span_t *tmp = realloc(nals, cap * sizeof *nals);
                if (!tmp) { free(nals); return -1; }
                nals = tmp;
            }
            uint8_t hdr = data[body];
            int is_csd = 0, is_vcl = 0, is_key = 0;
            if (mime == PC_MIME_AVC) {
                uint8_t nt = hdr & 0x1fu;
                if (nt == 7 || nt == 8) is_csd = 1;
                if (nt >= 1 && nt <= 5) is_vcl = 1;
                if (nt == 5) is_key = 1;
            } else {
                uint8_t nt = (hdr >> 1) & 0x3fu;
                if (nt == 32 || nt == 33 || nt == 34) is_csd = 1;
                if (nt <= 31) is_vcl = 1;
                if (nt == 19 || nt == 20 || nt == 21) is_key = 1;
            }
            nals[n_nals++] = (nal_span_t){ s, e - s, is_csd, is_vcl, is_key };
        }
        pos = e;
    }

    /* 收集首个 VPS/SPS/PPS 作为 CSD 缓冲 */
    uint8_t *csd = malloc(4096u); /* PC_ALLOW: CSD 缓冲上限 4 KiB，与页大小无关 */
    size_t csd_len = 0;
    int saw_vcl = 0;
    for (size_t i = 0; i < n_nals; i++) {
        if (nals[i].is_vcl) saw_vcl = 1;
        if (!saw_vcl && nals[i].is_csd && csd_len + nals[i].len <= 4096u) { /* PC_ALLOW: 同上 CSD 上限 */
            memcpy(csd + csd_len, data + nals[i].off, nals[i].len);
            csd_len += nals[i].len;
        }
    }

    /* 每个 VCL NAL 及其前导非 VCL（重复头/SEI/AUD）构成一个访问单元 */
    size_t au_cap = 128, au_cnt = 0;
    au_slice_t *aus = malloc(au_cap * sizeof *aus);
    if (!aus) { free(nals); free(csd); return -1; }
    int have_start = 0;
    size_t grp_start = 0;
    for (size_t i = 0; i < n_nals; i++) {
        if (!have_start) {
            grp_start = nals[i].off;
            have_start = 1;
        }
        if (nals[i].is_vcl) {
            if (au_cnt == au_cap) {
                au_cap *= 2;
                au_slice_t *tmp = realloc(aus, au_cap * sizeof *aus);
                if (!tmp) { free(nals); free(csd); free(aus); return -1; }
                aus = tmp;
            }
            size_t grp_end = nals[i].off + nals[i].len;
            aus[au_cnt++] = (au_slice_t){ grp_start, grp_end - grp_start, nals[i].is_key };
            have_start = 0;
        }
    }

    free(nals);
    *out_csd = csd;
    *out_csd_len = csd_len;
    *out_aus = aus;
    *out_au_cnt = au_cnt;
    return 0;
}

static char **load_ref_hashes(const char *path, size_t *out_cnt) {
    *out_cnt = 0;
    if (!path || !path[0]) return NULL;
    FILE *fp = fopen(path, "re");
    if (!fp) return NULL;
    size_t cap = 128, n = 0;
    char **arr = malloc(cap * sizeof *arr);
    if (!arr) { fclose(fp); return NULL; }
    char line[256];
    while (fgets(line, sizeof line, fp)) {
        size_t l = strlen(line);
        while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = '\0';
        if (l < 64) continue;
        /* 支持 "idx <hash>" 或纯 "<hash>" 格式 */
        const char *h = strrchr(line, ' ');
        h = h ? h + 1 : line;
        if (strlen(h) != 64) continue;
        if (n == cap) {
            cap *= 2;
            char **tmp = realloc(arr, cap * sizeof *arr);
            if (!tmp) break;
            arr = tmp;
        }
        arr[n] = strdup(h);
        if (arr[n]) n++;
    }
    fclose(fp);
    *out_cnt = n;
    return arr;
}

typedef struct run_ctx {
    int fd;
    uint8_t *shm;
    uint32_t in_slot_size;
    uint32_t out_slot_size;
    uint32_t out_base_off;
    char **refs;
    size_t ref_cnt;
    FILE *out_sha;
    uint64_t frames_out;
    uint64_t ref_ok;
    uint64_t ref_bad;
    char kf_hashes[128][65];
    size_t kf_cnt;
    size_t kf_unique;
    int first_diff_printed;
} run_ctx_t;

static void record_keyframe_hash(run_ctx_t *rc, const char hash[65]) {
    for (size_t i = 0; i < rc->kf_cnt; i++) {
        if (strcmp(rc->kf_hashes[i], hash) == 0) {
            return;
        }
    }
    if (rc->kf_cnt < 128) {
        memcpy(rc->kf_hashes[rc->kf_cnt++], hash, 65);
        rc->kf_unique++;
    }
}

static int process_output_pkt(run_ctx_t *rc, const pc_codec_buf_t *ob) {
    const uint8_t *nv12 = rc->shm + rc->out_base_off + (size_t)ob->slot * rc->out_slot_size;
    char hex[65];
    sha256_hex(nv12, ob->size, hex);
    if (rc->out_sha) {
        fprintf(rc->out_sha, "%u %s\n", ob->frame_index, hex);
    }
    if ((ob->frame_index % 30u) == 0u) {
        record_keyframe_hash(rc, hex);
    }
    if (rc->ref_cnt > 0) {
        if (ob->frame_index < rc->ref_cnt && strcmp(hex, rc->refs[ob->frame_index]) == 0) {
            rc->ref_ok++;
        } else {
            rc->ref_bad++;
            if (!rc->first_diff_printed) {
                rc->first_diff_printed = 1;
                printf("pc_codectest: MISMATCH frame=%u got=%s want=%s\n",
                       ob->frame_index, hex,
                       ob->frame_index < rc->ref_cnt ? rc->refs[ob->frame_index] : "OOB");
            }
        }
    }
    rc->frames_out++;
    pc_codec_buf_t done = *ob;
    return hw_send(rc->fd, PC_CH_CODEC, PC_CODEC_OUTPUT_DONE, ob->frame_index, &done, sizeof done, -1);
}

static int wait_for_type(run_ctx_t *rc, uint16_t want_type, pc_hw_hdr_t *rh, uint8_t *buf, uint32_t cap) {
    for (;;) {
        if (hw_recv(rc->fd, rh, buf, cap) != 0) return -1;
        if (rh->type == PC_HW_ERROR) {
            printf("pc_codectest: host error status=%d\n", rh->status);
            return -1;
        }
        if (rh->type == PC_CODEC_OUTPUT && rh->len == sizeof(pc_codec_buf_t)) {
            pc_codec_buf_t ob;
            memcpy(&ob, buf, sizeof ob);
            if (process_output_pkt(rc, &ob) != 0) return -1;
            continue;
        }
        if (rh->type == want_type) return 0;
    }
}

static int do_list(void) {
    if (ndk_load() == 0) {
        AIBinder *svc = g_ndk.checkService("pc.media.c2proxy");
        printf("pc_codectest: binder pc.media.c2proxy=%s\n", svc ? "OK" : "MISSING");
        if (svc) g_ndk.decStrong(svc);
    }
    int fd = hw_connect();
    if (fd < 0) {
        printf("pc_codectest: connect %s failed: %s\n", PC_HW_SOCK, strerror(errno));
        return 1;
    }
    uint8_t buf[PC_HW_MAX_MSG];
    pc_hw_hdr_t h;
    if (hw_send(fd, PC_CH_CODEC, PC_CODEC_LIST, 1, NULL, 0, -1) != 0 ||
        hw_recv(fd, &h, buf, sizeof buf) != 0 ||
        h.type != PC_CODEC_LIST_REPLY) {
        close(fd);
        printf("pc_codectest: PC_CODEC_LIST failed\n");
        return 1;
    }
    uint32_t n = h.len / (uint32_t)sizeof(pc_codec_info_t);
    printf("pc_codectest: components=%u\n", n);
    for (uint32_t i = 0; i < n; i++) {
        pc_codec_info_t ci;
        memcpy(&ci, buf + (size_t)i * sizeof ci, sizeof ci);
        printf("  %s host_name=%s mime=%s hardware=%u max=%ux%u\n",
               ci.name, ci.host_name,
               ci.mime == PC_MIME_HEVC ? "video/hevc" : "video/avc",
               ci.hardware, ci.max_width, ci.max_height);
    }
    close(fd);
    return n > 0 ? 0 : 1;
}

static int run_one_session(int fd, uint32_t mime, uint32_t w, uint32_t h, uint32_t flags,
                           const uint8_t *raw, const uint8_t *csd, size_t csd_len,
                           const au_slice_t *aus, size_t au_cnt,
                           char **refs, size_t ref_cnt, const char *out_sha_path,
                           int warmup_only, uint64_t *out_frames, uint64_t *out_ok,
                           uint64_t *out_bad, size_t *out_kf_uniq, pc_codec_info_t *out_info) {
    long psl = sysconf(_SC_PAGESIZE);
    size_t ps = psl > 0 ? (size_t)psl : 1u;
    size_t max_au = csd_len;
    for (size_t i = 0; i < au_cnt; i++) {
        if (aus[i].len > max_au) max_au = aus[i].len;
    }
    size_t min_in = 1u << 20;
    if (max_au > min_in) min_in = max_au;
    uint32_t in_slot_sz = (uint32_t)((min_in + ps - 1u) & ~(ps - 1u));
    size_t nv12_sz = (size_t)w * (size_t)h * 3u / 2u;
    uint32_t out_slot_sz = (uint32_t)((nv12_sz + ps - 1u) & ~(ps - 1u));
    size_t total = (size_t)IN_SLOTS * in_slot_sz + (size_t)OUT_SLOTS * out_slot_sz;

    int shm_fd = create_sealed_shm(total);
    if (shm_fd < 0) return -1;
    uint8_t *shm = mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
    if (shm == MAP_FAILED) {
        close(shm_fd);
        return -1;
    }

    pc_codec_open_t req;
    memset(&req, 0, sizeof req);
    req.mime = mime;
    req.width = w;
    req.height = h;
    req.flags = flags;
    req.in_slots = IN_SLOTS;
    req.in_slot_size = in_slot_sz;
    req.out_slots = OUT_SLOTS;
    req.out_slot_size = out_slot_sz;

    int sr = hw_send(fd, PC_CH_CODEC, PC_HW_OPEN, 1, &req, sizeof req, shm_fd);
    close(shm_fd);
    if (sr != 0) {
        munmap(shm, total);
        return -1;
    }

    run_ctx_t rc;
    memset(&rc, 0, sizeof rc);
    rc.fd = fd;
    rc.shm = shm;
    rc.in_slot_size = in_slot_sz;
    rc.out_slot_size = out_slot_sz;
    rc.out_base_off = IN_SLOTS * in_slot_sz;
    rc.refs = warmup_only ? NULL : refs;
    rc.ref_cnt = warmup_only ? 0 : ref_cnt;
    if (!warmup_only && out_sha_path && out_sha_path[0]) {
        rc.out_sha = fopen(out_sha_path, "we");
    }

    uint8_t buf[PC_HW_MAX_MSG];
    pc_hw_hdr_t rh;
    if (wait_for_type(&rc, PC_HW_OPENED, &rh, buf, sizeof buf) != 0 || rh.len < sizeof(pc_codec_info_t)) {
        if (rc.out_sha) fclose(rc.out_sha);
        munmap(shm, total);
        return -1;
    }
    if (out_info) memcpy(out_info, buf, sizeof *out_info);

    uint32_t seq = 2;
    /* ARCH §6.6：预热须完整开关解码一轮，使系统媒体库/CCodec 缓冲池 FD 缓存进入稳态 */
    size_t send_count = au_cnt;
    if (csd_len > 0) {
        memcpy(shm, csd, csd_len);
        pc_codec_buf_t ib;
        memset(&ib, 0, sizeof ib);
        ib.slot = 0;
        ib.size = (uint32_t)csd_len;
        ib.flags = PC_CODEC_BUF_CSD;
        if (hw_send(fd, PC_CH_CODEC, PC_CODEC_INPUT, seq++, &ib, sizeof ib, -1) != 0 ||
            wait_for_type(&rc, PC_CODEC_INPUT_DONE, &rh, buf, sizeof buf) != 0) {
            if (rc.out_sha) fclose(rc.out_sha);
            munmap(shm, total);
            return -1;
        }
    }
    for (size_t i = 0; i < send_count; i++) {
        uint32_t slot = (uint32_t)(i % IN_SLOTS);
        memcpy(shm + (size_t)slot * in_slot_sz, raw + aus[i].off, aus[i].len);
        pc_codec_buf_t ib;
        memset(&ib, 0, sizeof ib);
        ib.slot = slot;
        ib.size = (uint32_t)aus[i].len;
        ib.pts_us = (int64_t)i * 33333LL;
        if (hw_send(fd, PC_CH_CODEC, PC_CODEC_INPUT, seq++, &ib, sizeof ib, -1) != 0 ||
            wait_for_type(&rc, PC_CODEC_INPUT_DONE, &rh, buf, sizeof buf) != 0) {
            if (rc.out_sha) fclose(rc.out_sha);
            munmap(shm, total);
            return -1;
        }
    }
    if (hw_send(fd, PC_CH_CODEC, PC_CODEC_EOS, seq++, NULL, 0, -1) != 0 ||
        wait_for_type(&rc, PC_CODEC_EOS, &rh, buf, sizeof buf) != 0) {
        if (rc.out_sha) fclose(rc.out_sha);
        munmap(shm, total);
        return -1;
    }

    (void)hw_send(fd, PC_CH_CODEC, PC_HW_CLOSE, seq++, NULL, 0, -1);
    (void)wait_for_type(&rc, PC_HW_CLOSE, &rh, buf, sizeof buf);
    if (rc.out_sha) fclose(rc.out_sha);
    munmap(shm, total);

    if (out_frames) *out_frames = rc.frames_out;
    if (out_ok) *out_ok = rc.ref_ok;
    if (out_bad) *out_bad = rc.ref_bad;
    if (out_kf_uniq) *out_kf_uniq = rc.kf_unique;
    return 0;
}

int main(int argc, char **argv) {
    if (pc_arg_flag(argc, argv, "--list")) return do_list();

    const char *input = arg_str(argc, argv, "--input", "");
    const char *mime_s = arg_str(argc, argv, "--mime", "avc");
    uint32_t w = (uint32_t)pc_arg_long(argc, argv, "--width", 1280);
    uint32_t h = (uint32_t)pc_arg_long(argc, argv, "--height", 720);
    const char *ref_path = arg_str(argc, argv, "--ref", "");
    const char *out_sha = arg_str(argc, argv, "--out-sha", "");
    int force_sw = pc_arg_flag(argc, argv, "--force-sw");
    long loop_sec = pc_arg_long(argc, argv, "--loop-sec", 0);
    int check_fd = pc_arg_flag(argc, argv, "--check-fd");

    if (!input[0]) {
        printf("usage: pc_codectest --list | --input FILE [--mime avc|hevc] [--width W] [--height H] [--ref SHA] [--force-sw] [--loop-sec N] [--check-fd] [--out-sha FILE]\n");
        return 2;
    }
    uint32_t mime = strcmp(mime_s, "hevc") == 0 ? PC_MIME_HEVC : PC_MIME_AVC;

    FILE *fp = fopen(input, "re");
    if (!fp) {
        printf("pc_codectest: open %s failed: %s\n", input, strerror(errno));
        return 1;
    }
    fseek(fp, 0, SEEK_END);
    long fsz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (fsz <= 0) { fclose(fp); return 1; }
    uint8_t *raw = malloc((size_t)fsz);
    if (!raw || fread(raw, 1, (size_t)fsz, fp) != (size_t)fsz) {
        fclose(fp); free(raw); return 1;
    }
    fclose(fp);

    uint8_t *csd = NULL;
    size_t csd_len = 0, au_cnt = 0;
    au_slice_t *aus = NULL;
    if (parse_annexb(raw, (size_t)fsz, mime, &csd, &csd_len, &aus, &au_cnt) != 0 || au_cnt == 0) {
        printf("pc_codectest: parse Annex-B failed\n");
        free(raw); free(csd); free(aus);
        return 1;
    }

    size_t ref_cnt = 0;
    char **refs = load_ref_hashes(ref_path, &ref_cnt);
    printf("pc_codectest: input=%s mime=%s size=%ld csd=%zu aus=%zu refs=%zu force_sw=%d loop_sec=%ld\n",
           input, mime == PC_MIME_HEVC ? "hevc" : "avc", fsz, csd_len, au_cnt, ref_cnt, force_sw, loop_sec);
    fflush(stdout);

    int fd = hw_connect();
    if (fd < 0) {
        printf("pc_codectest: connect %s failed: %s\n", PC_HW_SOCK, strerror(errno));
        free(raw); free(csd); free(aus);
        return 1;
    }

    uint32_t flags = force_sw ? PC_CODEC_FLAG_FORCE_SW : 0u;
    uint64_t host_fd_base = 0, guest_fd_base = 0;
    if (check_fd) {
        /* 连续两轮预热（修复 PR #11 P2）：第 1 轮触发懒加载，第 2 轮填满 CCodec 进程级缓冲池后再取基线 */
        for (int wi = 0; wi < 2; wi++) {
            if (run_one_session(fd, mime, w, h, flags, raw, csd, csd_len, aus, au_cnt,
                                NULL, 0, NULL, 1, NULL, NULL, NULL, NULL, NULL) != 0) {
                printf("pc_codectest: warmup %d failed\n", wi);
                close(fd);
                return 1;
            }
        }
        uint64_t hf0 = 0;
        (void)query_host_fds(fd, &hf0);
        sleep(2);
        (void)query_host_fds(fd, &host_fd_base);
        guest_fd_base = count_self_fds();
        printf("pc_codectest: warmup_fds t0=%llu t2=%llu guest=%llu\n",
               (unsigned long long)hf0, (unsigned long long)host_fd_base,
               (unsigned long long)guest_fd_base);
        fflush(stdout);
    }

    uint64_t t_start = pc_mono_ns();
    uint64_t total_frames = 0, total_ok = 0, total_bad = 0;
    size_t kf_uniq = 0;
    uint32_t loops = 0;
    pc_codec_info_t info;
    memset(&info, 0, sizeof info);
    int failed = 0;

    do {
        uint64_t fo = 0, ok = 0, bad = 0;
        size_t ku = 0;
        if (run_one_session(fd, mime, w, h, flags, raw, csd, csd_len, aus, au_cnt,
                            refs, ref_cnt, loops == 0 ? out_sha : NULL, 0,
                            &fo, &ok, &bad, &ku, &info) != 0) {
            printf("pc_codectest: session failed at loop=%u\n", loops);
            failed = 1;
            break;
        }
        total_frames += fo;
        total_ok += ok;
        total_bad += bad;
        if (loops == 0) kf_uniq = ku;
        loops++;
        if (bad > 0 || fo != au_cnt) {
            printf("pc_codectest: loop=%u mismatch frames=%llu/%zu bad=%llu\n",
                   loops, (unsigned long long)fo, au_cnt, (unsigned long long)bad);
            failed = 1;
            break;
        }
        if (loop_sec > 0) {
            uint64_t lhf = 0;
            if (check_fd) (void)query_host_fds(fd, &lhf);
            printf("pc_codectest: loop=%u ok frames=%llu host_fds=%llu guest_fds=%llu\n",
                   loops, (unsigned long long)fo, (unsigned long long)lhf,
                   (unsigned long long)count_self_fds());
            fflush(stdout);
        }
    } while (loop_sec > 0 && (pc_mono_ns() - t_start) < (uint64_t)loop_sec * 1000000000ull);

    long host_fd_delta = 0, guest_fd_delta = 0;
    if (check_fd && !failed) {
        sleep(2);
        uint64_t host_fd_end = 0;
        (void)query_host_fds(fd, &host_fd_end);
        uint64_t guest_fd_end = count_self_fds();
        host_fd_delta = (long)host_fd_end - (long)host_fd_base;
        guest_fd_delta = (long)guest_fd_end - (long)guest_fd_base;
        printf("pc_codectest: fd_check host=%llu->%llu(delta=%ld) guest=%llu->%llu(delta=%ld)\n",
               (unsigned long long)host_fd_base, (unsigned long long)host_fd_end, host_fd_delta,
               (unsigned long long)guest_fd_base, (unsigned long long)guest_fd_end, guest_fd_delta);
        if (host_fd_delta != 0 || guest_fd_delta != 0) failed = 1;
    }

    uint64_t elapsed_ms = (pc_mono_ns() - t_start) / 1000000ull;
    printf("pc_codectest: summary loops=%u host_name=%s hardware=%u frames_decoded=%llu expected_per_loop=%zu "
           "ref_matched=%llu ref_mismatched=%llu unique_keyframes=%zu elapsed_ms=%llu result=%s\n",
           loops, info.host_name, info.hardware,
           (unsigned long long)total_frames, au_cnt,
           (unsigned long long)total_ok, (unsigned long long)total_bad,
           kf_uniq, (unsigned long long)elapsed_ms, failed ? "FAIL" : "PASS");

    close(fd);
    for (size_t i = 0; i < ref_cnt; i++) free(refs[i]);
    free(refs);
    free(raw);
    free(csd);
    free(aus);
    return failed ? 1 : 0;
}
