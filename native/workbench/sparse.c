/* PhantomCore M3-2a: Android Sparse（0xED26FF3A）流式展开器（净室 C17，零挂载、防爆破）。
 * 支持 RAW (0xCAC1)、FILL (0xCAC2)、DONT_CARE (0xCAC3)、CRC32 (0xCAC4)。 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include "pc/pc_meta.h"

#define PC_SPARSE_IO_BUF 65536u /* 64 KiB 流式缓冲 */

static uint16_t le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static int read_exact(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0u;
    while (got < len) {
        ssize_t n = read(fd, p + got, len - got);
        if (n == 0) return -EBADMSG;
        if (n < 0) {
            if (errno == EINTR) continue;
            return -errno;
        }
        got += (size_t)n;
    }
    return 0;
}

static int write_exact(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t done = 0u;
    while (done < len) {
        ssize_t n = write(fd, p + done, len - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -errno;
        }
        done += (size_t)n;
    }
    return 0;
}

static int skip_bytes(int fd, size_t n) {
    uint8_t scratch[256];
    while (n > 0u) {
        size_t take = n > sizeof(scratch) ? sizeof(scratch) : n;
        int r = read_exact(fd, scratch, take);
        if (r != 0) return r;
        n -= take;
    }
    return 0;
}

int pc_sparse_expand_file(const char *in_path, const char *out_path,
                          uint64_t max_out_bytes, pc_sparse_info_t *info_out) {
    if (!in_path || !out_path || max_out_bytes == 0u) return -EINVAL;

    int ifd = open(in_path, O_RDONLY | O_CLOEXEC);
    if (ifd < 0) return -errno;

    uint8_t hbuf[sizeof(pc_sparse_hdr_t)];
    int r = read_exact(ifd, hbuf, sizeof(hbuf));
    if (r != 0) {
        close(ifd);
        return r;
    }

    pc_sparse_hdr_t hdr;
    hdr.magic          = le32(hbuf + 0);
    hdr.major_version  = le16(hbuf + 4);
    hdr.minor_version  = le16(hbuf + 6);
    hdr.file_hdr_sz    = le16(hbuf + 8);
    hdr.chunk_hdr_sz   = le16(hbuf + 10);
    hdr.blk_sz         = le32(hbuf + 12);
    hdr.total_blks     = le32(hbuf + 16);
    hdr.total_chunks   = le32(hbuf + 20);
    hdr.image_checksum = le32(hbuf + 24);

    if (hdr.magic != PC_SPARSE_MAGIC || hdr.major_version != 1u ||
        hdr.file_hdr_sz < sizeof(pc_sparse_hdr_t) ||
        hdr.chunk_hdr_sz < sizeof(pc_sparse_chunk_hdr_t) ||
        hdr.blk_sz == 0u || (hdr.blk_sz % 4u) != 0u) {
        close(ifd);
        return -EBADMSG;
    }
    if (hdr.total_blks > max_out_bytes / (uint64_t)hdr.blk_sz) {
        close(ifd);
        return -EFBIG;
    }
    uint64_t expected_out = (uint64_t)hdr.total_blks * (uint64_t)hdr.blk_sz;
    if (hdr.file_hdr_sz > sizeof(pc_sparse_hdr_t)) {
        r = skip_bytes(ifd, hdr.file_hdr_sz - sizeof(pc_sparse_hdr_t));
        if (r != 0) {
            close(ifd);
            return r;
        }
    }

    int ofd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (ofd < 0) {
        int e = -errno;
        close(ifd);
        return e;
    }

    uint8_t io_buf[PC_SPARSE_IO_BUF];
    uint32_t crc = 0u;
    uint32_t crc_chunks = 0u;
    uint64_t out_blks = 0u;
    uint64_t out_bytes = 0u;

    for (uint32_t i = 0; i < hdr.total_chunks; i++) {
        uint8_t cbuf[sizeof(pc_sparse_chunk_hdr_t)];
        r = read_exact(ifd, cbuf, sizeof(cbuf));
        if (r != 0) goto fail;
        if (hdr.chunk_hdr_sz > sizeof(pc_sparse_chunk_hdr_t)) {
            r = skip_bytes(ifd, hdr.chunk_hdr_sz - sizeof(pc_sparse_chunk_hdr_t));
            if (r != 0) goto fail;
        }

        uint16_t ctype    = le16(cbuf + 0);
        uint32_t chunk_sz = le32(cbuf + 4);
        uint32_t total_sz = le32(cbuf + 8);
        if (total_sz < hdr.chunk_hdr_sz) {
            r = -EBADMSG;
            goto fail;
        }
        uint32_t data_sz = total_sz - hdr.chunk_hdr_sz;

        if (chunk_sz > hdr.total_blks - out_blks && ctype != PC_SPARSE_CHUNK_CRC32) {
            r = -EFBIG;
            goto fail;
        }
        uint64_t chunk_bytes = (uint64_t)chunk_sz * (uint64_t)hdr.blk_sz;

        switch (ctype) {
        case PC_SPARSE_CHUNK_RAW:
            if ((uint64_t)data_sz != chunk_bytes) {
                r = -EBADMSG;
                goto fail;
            }
            while (chunk_bytes > 0u) {
                size_t take = chunk_bytes > sizeof(io_buf) ? sizeof(io_buf) : (size_t)chunk_bytes;
                r = read_exact(ifd, io_buf, take);
                if (r != 0) goto fail;
                r = write_exact(ofd, io_buf, take);
                if (r != 0) goto fail;
                crc = pc_sparse_crc32_update(crc, io_buf, take);
                chunk_bytes -= take;
                out_bytes += take;
            }
            out_blks += chunk_sz;
            break;

        case PC_SPARSE_CHUNK_FILL: {
            if (data_sz != 4u) {
                r = -EBADMSG;
                goto fail;
            }
            uint8_t fill_word[4];
            r = read_exact(ifd, fill_word, 4u);
            if (r != 0) goto fail;
            for (size_t k = 0; k < sizeof(io_buf); k += 4u) {
                memcpy(io_buf + k, fill_word, 4u);
            }
            while (chunk_bytes > 0u) {
                size_t take = chunk_bytes > sizeof(io_buf) ? sizeof(io_buf) : (size_t)chunk_bytes;
                r = write_exact(ofd, io_buf, take);
                if (r != 0) goto fail;
                crc = pc_sparse_crc32_update(crc, io_buf, take);
                chunk_bytes -= take;
                out_bytes += take;
            }
            out_blks += chunk_sz;
            break;
        }

        case PC_SPARSE_CHUNK_DONT_CARE:
            if (data_sz != 0u) {
                r = -EBADMSG;
                goto fail;
            }
            memset(io_buf, 0, sizeof(io_buf));
            while (chunk_bytes > 0u) {
                size_t take = chunk_bytes > sizeof(io_buf) ? sizeof(io_buf) : (size_t)chunk_bytes;
                r = write_exact(ofd, io_buf, take);
                if (r != 0) goto fail;
                crc = pc_sparse_crc32_update(crc, io_buf, take);
                chunk_bytes -= take;
                out_bytes += take;
            }
            out_blks += chunk_sz;
            break;

        case PC_SPARSE_CHUNK_CRC32: {
            if (chunk_sz != 0u || data_sz != 4u) {
                r = -EBADMSG;
                goto fail;
            }
            uint8_t cbytes[4];
            r = read_exact(ifd, cbytes, 4u);
            if (r != 0) goto fail;
            uint32_t expected_crc = le32(cbytes);
            if (expected_crc != crc) {
                r = -EBADMSG;
                goto fail;
            }
            crc_chunks++;
            break;
        }

        default:
            r = -EOPNOTSUPP;
            goto fail;
        }
    }

    if (out_blks != hdr.total_blks || out_bytes != expected_out) {
        r = -EBADMSG;
        goto fail;
    }
    if (hdr.image_checksum != 0u && hdr.image_checksum != crc) {
        r = -EBADMSG;
        goto fail;
    }
    if (close(ofd) != 0) {
        r = -errno;
        close(ifd);
        unlink(out_path);
        return r;
    }
    close(ifd);

    if (info_out) {
        info_out->blk_sz = hdr.blk_sz;
        info_out->total_blks = hdr.total_blks;
        info_out->total_chunks = hdr.total_chunks;
        info_out->crc_chunks = crc_chunks;
        info_out->computed_crc32 = crc;
        info_out->output_bytes = out_bytes;
    }
    return 0;

fail:
    close(ofd);
    close(ifd);
    unlink(out_path);
    return r;
}
