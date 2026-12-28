/* PhantomCore M3-2a: EROFS（0xE0F5E1E2）净室 C17 只读解析与提取器（零挂载、零 GPLv2）。
 * 支持紧凑 inode（32 B）、扩展 inode（64 B）、FLAT_PLAIN（0）与 FLAT_INLINE（2）布局。 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "pc/pc_meta.h"

#define PC_EROFS_MAX_DEPTH   32u
#define PC_EROFS_MAX_VISITED 1024u
#define PC_EROFS_MAX_FILE_MB 256u
#define PC_EROFS_FT_DIR      2u

typedef struct pc_erofs_inode_meta {
    uint64_t nid;
    uint64_t size;
    uint64_t meta_off;
    uint32_t inode_sz;
    uint32_t xattr_bytes;
    uint32_t mode;
    uint32_t raw_blkaddr;
    uint8_t  layout;
} pc_erofs_inode_meta_t;

static uint16_t le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t le64(const uint8_t *p) {
    return (uint64_t)le32(p) | ((uint64_t)le32(p + 4) << 32);
}

static int pread_exact(int fd, void *buf, size_t len, uint64_t off, uint64_t fsize) {
    if (off > fsize || len > fsize - off) return -EBADMSG;
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0u;
    while (got < len) {
        ssize_t n = pread(fd, p + got, len - got, (off_t)(off + got));
        if (n == 0) return -EBADMSG;
        if (n < 0) {
            if (errno == EINTR) continue;
            return -errno;
        }
        got += (size_t)n;
    }
    return 0;
}

static int read_inode(const pc_erofs_img_t *img, uint64_t nid, pc_erofs_inode_meta_t *out) {
    if (!img || img->fd < 0 || !out) return -EINVAL;
    uint64_t meta_base = (uint64_t)img->sb.meta_blkaddr * (uint64_t)img->sb.blk_sz;
    if (nid > (UINT64_MAX - meta_base) / 32u) return -EBADMSG;
    uint64_t off = meta_base + nid * 32u;

    uint8_t cbuf[64];
    int r = pread_exact(img->fd, cbuf, 32u, off, img->file_size);
    if (r != 0) return r;

    uint16_t format = le16(cbuf + 0);
    uint8_t ver = (uint8_t)(format & 1u);
    uint8_t layout = (uint8_t)((format >> 1) & 7u);
    if (layout != PC_EROFS_LAYOUT_FLAT_PLAIN && layout != PC_EROFS_LAYOUT_FLAT_INLINE) {
        return -EOPNOTSUPP;
    }

    uint16_t i_xattr_icount = le16(cbuf + 2);
    uint32_t xattr_bytes = 0u;
    if (i_xattr_icount > 0u) {
        xattr_bytes = 12u + (uint32_t)(i_xattr_icount - 1u) * 4u;
    }

    memset(out, 0, sizeof(*out));
    out->nid = nid;
    out->meta_off = off;
    out->layout = layout;
    out->xattr_bytes = xattr_bytes;

    if (ver == 0u) {
        /* 紧凑 inode（32 字节） */
        out->inode_sz = 32u;
        out->mode = (uint32_t)le16(cbuf + 4);
        out->size = (uint64_t)le32(cbuf + 8);
        out->raw_blkaddr = le32(cbuf + 16);
    } else {
        /* 扩展 inode（64 字节） */
        r = pread_exact(img->fd, cbuf + 32u, 32u, off + 32u, img->file_size);
        if (r != 0) return r;
        out->inode_sz = 64u;
        out->mode = (uint32_t)le16(cbuf + 4);
        out->size = le64(cbuf + 8);
        out->raw_blkaddr = le32(cbuf + 16);
    }

    if (out->size > (uint64_t)PC_EROFS_MAX_FILE_MB * 1024u * 1024u) {
        return -EFBIG;
    }
    return 0;
}

static int read_inode_data(const pc_erofs_img_t *img, const pc_erofs_inode_meta_t *in,
                           uint8_t *buf) {
    if (in->size == 0u) return 0;
    uint32_t blk_sz = img->sb.blk_sz;
    uint64_t full_blocks = in->size / blk_sz;
    uint64_t tail = in->size % blk_sz;

    if (in->layout == PC_EROFS_LAYOUT_FLAT_PLAIN) {
        uint64_t data_off = (uint64_t)in->raw_blkaddr * (uint64_t)blk_sz;
        return pread_exact(img->fd, buf, (size_t)in->size, data_off, img->file_size);
    }

    /* FLAT_INLINE：完整块在 raw_blkaddr，尾块紧跟在 inode + xattr 之后 */
    if (full_blocks > 0u) {
        uint64_t head_bytes = full_blocks * (uint64_t)blk_sz;
        uint64_t data_off = (uint64_t)in->raw_blkaddr * (uint64_t)blk_sz;
        int r = pread_exact(img->fd, buf, (size_t)head_bytes, data_off, img->file_size);
        if (r != 0) return r;
    }
    if (tail > 0u) {
        uint64_t tail_off = in->meta_off + (uint64_t)in->inode_sz + (uint64_t)in->xattr_bytes;
        return pread_exact(img->fd, buf + full_blocks * blk_sz, (size_t)tail, tail_off, img->file_size);
    }
    return 0;
}

int pc_erofs_open(pc_erofs_img_t *img, const char *path) {
    if (!img || !path || !path[0]) return -EINVAL;
    memset(img, 0, sizeof(*img));
    img->fd = -1;

    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < (off_t)(PC_EROFS_SUPER_OFF + 128u)) {
        close(fd);
        return -EBADMSG;
    }
    uint64_t fsize = (uint64_t)st.st_size;
    uint8_t sb[128];
    int r = pread_exact(fd, sb, sizeof(sb), PC_EROFS_SUPER_OFF, fsize);
    if (r != 0) {
        close(fd);
        return r;
    }

    uint32_t magic = le32(sb + 0);
    uint8_t blkszbits = sb[12];
    if (magic != PC_EROFS_MAGIC || blkszbits < 9u || blkszbits > 16u) {
        close(fd);
        return -EBADMSG;
    }
    uint32_t blk_sz = 1u << blkszbits;
    uint32_t blocks = le32(sb + 36);
    if (blocks == 0u || (uint64_t)blocks * (uint64_t)blk_sz > fsize) {
        close(fd);
        return -EBADMSG;
    }

    img->fd = fd;
    img->file_size = fsize;
    img->sb.magic = magic;
    img->sb.blkszbits = blkszbits;
    img->sb.blk_sz = blk_sz;
    img->sb.blocks = blocks;
    img->sb.meta_blkaddr = le32(sb + 40);
    img->sb.root_nid = (uint64_t)le16(sb + 14);
    return 0;
}

void pc_erofs_close(pc_erofs_img_t *img) {
    if (!img) return;
    if (img->fd >= 0) close(img->fd);
    memset(img, 0, sizeof(*img));
    img->fd = -1;
}

int pc_erofs_extract_to_buf(const pc_erofs_img_t *img, uint64_t nid,
                            uint8_t **buf_out, size_t *len_out) {
    if (!img || img->fd < 0 || !buf_out || !len_out) return -EINVAL;
    *buf_out = NULL;
    *len_out = 0u;

    pc_erofs_inode_meta_t in;
    int r = read_inode(img, nid, &in);
    if (r != 0) return r;
    if (in.size == 0u) return 0;

    uint8_t *buf = (uint8_t *)malloc((size_t)in.size);
    if (!buf) return -ENOMEM;
    r = read_inode_data(img, &in, buf);
    if (r != 0) {
        free(buf);
        return r;
    }
    *buf_out = buf;
    *len_out = (size_t)in.size;
    return 0;
}

int pc_erofs_extract_file(const pc_erofs_img_t *img, uint64_t nid, const char *out_path) {
    if (!img || !out_path) return -EINVAL;
    uint8_t *buf = NULL;
    size_t len = 0u;
    int r = pc_erofs_extract_to_buf(img, nid, &buf, &len);
    if (r != 0) return r;

    int fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        int e = -errno;
        free(buf);
        return e;
    }
    size_t done = 0u;
    while (done < len) {
        ssize_t n = write(fd, buf + done, len - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            r = -errno;
            break;
        }
        done += (size_t)n;
    }
    free(buf);
    if (close(fd) != 0 && r == 0) r = -errno;
    if (r != 0) unlink(out_path);
    return r;
}

static int valid_dirent_name(const char *name, size_t len) {
    if (len == 0u || len > 255u) return 0;
    for (size_t i = 0; i < len; i++) {
        if (name[i] == '/' || name[i] == '\0') return 0;
    }
    return 1;
}

typedef struct pc_erofs_walk_ctx {
    const pc_erofs_img_t *img;
    pc_erofs_walk_cb      cb;
    void                 *user;
    uint64_t              visited[PC_EROFS_MAX_VISITED];
    size_t                visited_n;
} pc_erofs_walk_ctx_t;

static int walk_dir(pc_erofs_walk_ctx_t *ctx, uint64_t dir_nid, const char *prefix, uint32_t depth) {
    if (depth > PC_EROFS_MAX_DEPTH) return -ELOOP;
    for (size_t i = 0; i < ctx->visited_n; i++) {
        if (ctx->visited[i] == dir_nid) return -ELOOP;
    }
    if (ctx->visited_n >= PC_EROFS_MAX_VISITED) return -EFBIG;
    ctx->visited[ctx->visited_n++] = dir_nid;

    pc_erofs_inode_meta_t dir_in;
    int r = read_inode(ctx->img, dir_nid, &dir_in);
    if (r != 0) return r;
    if (!S_ISDIR(dir_in.mode)) return -ENOTDIR;
    if (dir_in.size == 0u) return 0;

    uint8_t *data = (uint8_t *)malloc((size_t)dir_in.size);
    if (!data) return -ENOMEM;
    r = read_inode_data(ctx->img, &dir_in, data);
    if (r != 0) {
        free(data);
        return r;
    }

    uint32_t blk_sz = ctx->img->sb.blk_sz;
    uint64_t off = 0u;
    while (off < dir_in.size) {
        uint64_t rem = dir_in.size - off;
        uint64_t bsz = rem > blk_sz ? blk_sz : rem;
        if (bsz < 12u) {
            r = -EBADMSG;
            break;
        }
        const uint8_t *blk = data + off;
        uint16_t nameoff0 = le16(blk + 8);
        if (nameoff0 < 12u || (nameoff0 % 12u) != 0u || nameoff0 > bsz) {
            r = -EBADMSG;
            break;
        }
        uint32_t nent = nameoff0 / 12u;
        for (uint32_t i = 0; i < nent; i++) {
            const uint8_t *de = blk + i * 12u;
            uint64_t child_nid = le64(de + 0);
            uint16_t nameoff = le16(de + 8);
            uint8_t ftype = de[10];
            uint16_t next_off = (i + 1u < nent) ? le16(blk + (i + 1u) * 12u + 8) : (uint16_t)bsz;
            if (nameoff < nameoff0 || next_off < nameoff || next_off > bsz) {
                r = -EBADMSG;
                break;
            }
            size_t nlen = (size_t)(next_off - nameoff);
            const char *name_ptr = (const char *)(blk + nameoff);
            while (nlen > 0u && name_ptr[nlen - 1u] == '\0') nlen--;
            if (!valid_dirent_name(name_ptr, nlen)) {
                r = -EBADMSG;
                break;
            }
            if ((nlen == 1u && name_ptr[0] == '.') ||
                (nlen == 2u && name_ptr[0] == '.' && name_ptr[1] == '.')) {
                continue;
            }

            pc_erofs_dirent_info_t info;
            memset(&info, 0, sizeof(info));
            int pn;
            if (strcmp(prefix, "/") == 0) {
                pn = snprintf(info.path, sizeof(info.path), "/%.*s", (int)nlen, name_ptr);
            } else {
                pn = snprintf(info.path, sizeof(info.path), "%s/%.*s", prefix, (int)nlen, name_ptr);
            }
            if (pn <= 0 || pn >= (int)sizeof(info.path)) {
                r = -ENAMETOOLONG;
                break;
            }

            pc_erofs_inode_meta_t child_in;
            r = read_inode(ctx->img, child_nid, &child_in);
            if (r != 0) break;

            info.nid = child_nid;
            info.size = child_in.size;
            info.mode = child_in.mode;
            info.file_type = ftype;
            info.layout = child_in.layout;
            if (ctx->cb) {
                r = ctx->cb(&info, ctx->user);
                if (r != 0) break;
            }
            if (ftype == PC_EROFS_FT_DIR || S_ISDIR(child_in.mode)) {
                r = walk_dir(ctx, child_nid, info.path, depth + 1u);
                if (r != 0) break;
            }
        }
        if (r != 0) break;
        off += bsz;
    }

    free(data);
    return r;
}

int pc_erofs_walk(const pc_erofs_img_t *img, pc_erofs_walk_cb cb, void *user) {
    if (!img || img->fd < 0) return -EINVAL;
    pc_erofs_walk_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.img = img;
    ctx.cb = cb;
    ctx.user = user;
    return walk_dir(&ctx, img->sb.root_nid, "/", 0u);
}
