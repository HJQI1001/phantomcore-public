/* PhantomCore M2-3a: 宿主 Codec2 解码代理（AMediaCodec ByteBuffer 模式 -> 紧排 NV12，§6.2）
 * 说明：高通 Venus 在 AImageReader Surface 模式下使用私有格式导致色度平面为空；
 * 改为标准 ByteBuffer 输出（NULL Surface + COLOR_FormatYUV420Flexible），兼容硬解与软解并消除多余图形 FD。 */
#include <android/log.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/memfd.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "pc/pc_base.h"
#include "hw_priv.h"

#define TAG "PC_HW_CODEC"
#define MAX_SLOTS 8u
#define TIMEOUT_NS 2000000000ull /* 单帧无进展超时 2 秒 */

#define COLOR_FMT_YUV420_PLANAR       19          /* I420 */
#define COLOR_FMT_YUV420_SEMIPLANAR   21          /* NV12 */
#define COLOR_FMT_YUV420_PACKED_SP    39          /* NV21 */
#define COLOR_FMT_YUV420_FLEXIBLE     0x7f420888  /* COLOR_FormatYUV420Flexible */

typedef struct codec_session {
    pc_hw_server_t *srv;
    int fd;
    int active;
    uint32_t mime;
    uint32_t width;
    uint32_t height;
    uint32_t in_slots;
    uint32_t in_slot_size;
    uint32_t out_slots;
    uint32_t out_slot_size;
    uint8_t *shm;
    size_t shm_len;
    int out_busy[MAX_SLOTS];
    int out_eos_seen;
    int in_eos_sent;
    uint32_t frame_index;
    uint32_t hardware;
    char guest_name[64];
    char host_name[64];
    char fallback_reason[64];
    uint64_t last_progress_ns;

    int32_t out_color_fmt;
    int32_t out_stride;
    int32_t out_slice_height;
    int32_t crop_left;
    int32_t crop_top;
    int32_t crop_w;
    int32_t crop_h;

    AMediaCodec *codec;
} codec_session_t;

static void write_codec_diag(const codec_session_t *c, const char *state) {
    char path[320], tmp[340];
    snprintf(path, sizeof path, "%s/codec.json", c->srv->diag_dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *fp = fopen(tmp, "we");
    if (!fp) return;
    fprintf(fp,
            "{\n"
            "  \"state\": \"%s\",\n"
            "  \"guest_name\": \"%s\",\n"
            "  \"host_name\": \"%s\",\n"
            "  \"mime\": \"%s\",\n"
            "  \"hardware\": %u,\n"
            "  \"mode\": \"bytebuffer\",\n"
            "  \"color_format\": %d,\n"
            "  \"stride\": %d,\n"
            "  \"slice_height\": %d,\n"
            "  \"width\": %u,\n"
            "  \"height\": %u,\n"
            "  \"frames_out\": %u,\n"
            "  \"fallback_reason\": \"%s\"\n"
            "}\n",
            state, c->guest_name, c->host_name,
            c->mime == PC_MIME_HEVC ? "video/hevc" : "video/avc",
            c->hardware, c->out_color_fmt, c->out_stride, c->out_slice_height,
            c->width, c->height, c->frame_index, c->fallback_reason);
    fclose(fp);
    rename(tmp, path);
}

static void update_output_format(codec_session_t *c) {
    if (!c->codec) return;
    AMediaFormat *of = AMediaCodec_getOutputFormat(c->codec);
    if (!of) return;

    int32_t fw = 0, fh = 0, fmt = 0, stride = 0, slice_h = 0;
    int32_t cl = 0, ct = 0, cr = 0, cb = 0;
    (void)AMediaFormat_getInt32(of, AMEDIAFORMAT_KEY_COLOR_FORMAT, &fmt);
    (void)AMediaFormat_getInt32(of, AMEDIAFORMAT_KEY_WIDTH, &fw);
    (void)AMediaFormat_getInt32(of, AMEDIAFORMAT_KEY_HEIGHT, &fh);
    (void)AMediaFormat_getInt32(of, AMEDIAFORMAT_KEY_STRIDE, &stride);
    (void)AMediaFormat_getInt32(of, AMEDIAFORMAT_KEY_SLICE_HEIGHT, &slice_h);

    if (fmt != 0) c->out_color_fmt = fmt;
    c->out_stride = stride > 0 ? stride : (fw > 0 ? fw : (int32_t)c->width);
    c->out_slice_height = slice_h > 0 ? slice_h : (fh > 0 ? fh : (int32_t)c->height);

    int has_crop = AMediaFormat_getInt32(of, "crop-left", &cl) &&
                   AMediaFormat_getInt32(of, "crop-top", &ct) &&
                   AMediaFormat_getInt32(of, "crop-right", &cr) &&
                   AMediaFormat_getInt32(of, "crop-bottom", &cb);
    if (has_crop && cr >= cl && cb >= ct) {
        c->crop_left = cl >= 0 ? cl : 0;
        c->crop_top = ct >= 0 ? ct : 0;
        c->crop_w = cr - cl + 1;
        c->crop_h = cb - ct + 1;
    } else {
        c->crop_left = 0;
        c->crop_top = 0;
        c->crop_w = fw > 0 ? fw : (int32_t)c->width;
        c->crop_h = fh > 0 ? fh : (int32_t)c->height;
    }
    if (c->crop_w > (int32_t)c->width) c->crop_w = (int32_t)c->width;
    if (c->crop_h > (int32_t)c->height) c->crop_h = (int32_t)c->height;

    __android_log_print(ANDROID_LOG_INFO, TAG,
                        "output_format host=%s fmt=0x%x(%d) stride=%d slice_h=%d fw=%d fh=%d crop=(%d,%d,%dx%d) str=%s",
                        c->host_name, (unsigned)c->out_color_fmt, c->out_color_fmt,
                        c->out_stride, c->out_slice_height, fw, fh,
                        c->crop_left, c->crop_top, c->crop_w, c->crop_h,
                        AMediaFormat_toString(of));
    AMediaFormat_delete(of);
}

static void close_codec_session(codec_session_t *c, const char *state) {
    if (!c->active && !c->shm && !c->codec) return;
    if (c->codec) {
        (void)AMediaCodec_stop(c->codec);
        (void)AMediaCodec_delete(c->codec);
        c->codec = NULL;
    }
    if (c->shm) {
        munmap(c->shm, c->shm_len);
        c->shm = NULL;
        c->shm_len = 0;
    }
    if (c->active) {
        write_codec_diag(c, state ? state : "closed");
        c->active = 0;
    }
    memset(c->out_busy, 0, sizeof c->out_busy);
    c->out_eos_seen = 0;
    c->in_eos_sent = 0;
}

static int find_free_out_slot(const codec_session_t *c) {
    for (uint32_t i = 0; i < c->out_slots; i++) {
        if (!c->out_busy[i]) return (int)i;
    }
    return -1;
}

/* 将解码器输出的线性 ByteBuffer（I420 / NV12 / NV21 / QTI SemiPlanar32m）按 stride/slice/crop 打包为紧排 NV12 */
static int pack_bytebuf_to_nv12(const codec_session_t *c, const uint8_t *src, size_t avail, uint8_t *dst) {
    if (!src || !dst || c->crop_w <= 0 || c->crop_h <= 0 ||
        c->out_stride <= 0 || c->out_slice_height <= 0) {
        return PC_HW_E_DEVICE;
    }
    uint32_t cw = (uint32_t)c->crop_w;
    uint32_t ch = (uint32_t)c->crop_h;
    uint32_t cl = (uint32_t)c->crop_left;
    uint32_t ct = (uint32_t)c->crop_top;
    size_t stride = (size_t)c->out_stride;
    size_t slice_h = (size_t)c->out_slice_height;

    if ((size_t)(ct + ch - 1u) * stride + cl + cw > avail) {
        __android_log_print(ANDROID_LOG_ERROR, TAG,
                            "Y bounds overflow avail=%zu stride=%zu slice_h=%zu crop=(%u,%u,%ux%u)",
                            avail, stride, slice_h, cl, ct, cw, ch);
        return PC_HW_E_SIZE;
    }

    /* Y 平面 */
    for (uint32_t y = 0; y < ch; y++) {
        memcpy(dst + (size_t)y * c->width,
               src + (size_t)(ct + y) * stride + cl,
               cw);
    }

    /* UV 交错平面（NV12: U, V, U, V...） */
    uint8_t *uv_dst = dst + (size_t)c->width * c->height;
    uint32_t cx = cl / 2u;
    uint32_t cy = ct / 2u;
    uint32_t uvw = cw / 2u;
    uint32_t uvh = ch / 2u;

    if (c->out_color_fmt == COLOR_FMT_YUV420_PLANAR) {
        size_t uv_stride = stride / 2u;
        size_t uv_slice = slice_h / 2u;
        size_t u_off = stride * slice_h;
        size_t v_off = u_off + uv_stride * uv_slice;
        if (uvh > 0 && v_off + (size_t)(cy + uvh - 1u) * uv_stride + cx + uvw > avail) {
            __android_log_print(ANDROID_LOG_ERROR, TAG,
                                "I420 UV bounds overflow avail=%zu v_off=%zu uv_stride=%zu",
                                avail, v_off, uv_stride);
            return PC_HW_E_SIZE;
        }
        for (uint32_t y = 0; y < uvh; y++) {
            const uint8_t *us = src + u_off + (size_t)(cy + y) * uv_stride + cx;
            const uint8_t *vs = src + v_off + (size_t)(cy + y) * uv_stride + cx;
            uint8_t *dr = uv_dst + (size_t)y * c->width;
            for (uint32_t x = 0; x < uvw; x++) {
                dr[x * 2u] = us[x];
                dr[x * 2u + 1u] = vs[x];
            }
        }
    } else {
        size_t uv_off = stride * slice_h;
        uint32_t cl_even = cl & ~1u;
        if (uvh > 0 && uv_off + (size_t)(cy + uvh - 1u) * stride + cl_even + cw > avail) {
            __android_log_print(ANDROID_LOG_ERROR, TAG,
                                "NV12 UV bounds overflow avail=%zu uv_off=%zu stride=%zu fmt=0x%x",
                                avail, uv_off, stride, (unsigned)c->out_color_fmt);
            return PC_HW_E_SIZE;
        }
        int swap_uv = (c->out_color_fmt == COLOR_FMT_YUV420_PACKED_SP);
        for (uint32_t y = 0; y < uvh; y++) {
            const uint8_t *sr = src + uv_off + (size_t)(cy + y) * stride + cl_even;
            uint8_t *dr = uv_dst + (size_t)y * c->width;
            if (!swap_uv) {
                memcpy(dr, sr, cw);
            } else {
                for (uint32_t x = 0; x < cw; x += 2u) {
                    dr[x] = sr[x + 1u];
                    dr[x + 1u] = sr[x];
                }
            }
        }
    }
    return PC_HW_OK;
}

static int drain_one_output(codec_session_t *c, int64_t wait_us, int *did_work) {
    *did_work = 0;
    if (!c->active || !c->codec || c->out_eos_seen) return PC_HW_OK;
    int slot = find_free_out_slot(c);
    if (slot < 0) return PC_HW_OK;

    AMediaCodecBufferInfo info;
    memset(&info, 0, sizeof info);
    ssize_t idx = AMediaCodec_dequeueOutputBuffer(c->codec, &info, wait_us);
    if (idx == AMEDIACODEC_INFO_TRY_AGAIN_LATER) return PC_HW_OK;
    if (idx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
        update_output_format(c);
        *did_work = 1;
        c->last_progress_ns = hw_mono_ns();
        return PC_HW_OK;
    }
    if (idx == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
        *did_work = 1;
        c->last_progress_ns = hw_mono_ns();
        return PC_HW_OK;
    }
    if (idx < 0) {
        __android_log_print(ANDROID_LOG_ERROR, TAG, "dequeueOutputBuffer err=%zd", idx);
        return PC_HW_E_DEVICE;
    }

    int is_eos = (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0;
    if (info.size <= 0) {
        (void)AMediaCodec_releaseOutputBuffer(c->codec, (size_t)idx, false);
        *did_work = 1;
        c->last_progress_ns = hw_mono_ns();
        if (is_eos) c->out_eos_seen = 1;
        return PC_HW_OK;
    }

    size_t bsize = 0;
    uint8_t *obuf = AMediaCodec_getOutputBuffer(c->codec, (size_t)idx, &bsize);
    if (!obuf || info.offset < 0 || (size_t)info.offset > bsize ||
        (size_t)info.size > bsize - (size_t)info.offset) {
        (void)AMediaCodec_releaseOutputBuffer(c->codec, (size_t)idx, false);
        return PC_HW_E_SIZE;
    }

    size_t out_base = (size_t)c->in_slots * c->in_slot_size;
    uint8_t *dst = c->shm + out_base + (size_t)slot * c->out_slot_size;
    int pr = pack_bytebuf_to_nv12(c, obuf + (size_t)info.offset, (size_t)info.size, dst);
    (void)AMediaCodec_releaseOutputBuffer(c->codec, (size_t)idx, false);
    if (pr != PC_HW_OK) return pr;

    uint32_t nv12_bytes = c->width * c->height * 3u / 2u;
    pc_codec_buf_t ob;
    memset(&ob, 0, sizeof ob);
    ob.slot = (uint32_t)slot;
    ob.size = nv12_bytes;
    ob.pts_us = info.presentationTimeUs;
    ob.flags = is_eos ? PC_CODEC_BUF_EOS : 0u;
    ob.width = c->width;
    ob.height = c->height;
    ob.stride = c->width;
    ob.frame_index = c->frame_index++;

    c->out_busy[slot] = 1;
    c->last_progress_ns = hw_mono_ns();
    *did_work = 1;
    if (is_eos) c->out_eos_seen = 1;

    return hw_send_msg(c->fd, PC_CH_CODEC, PC_CODEC_OUTPUT, ob.frame_index, PC_HW_OK,
                       &ob, sizeof ob, NULL, 0);
}

static int try_create_codec(codec_session_t *c, const char *name, uint32_t is_hw) {
    const char *mime_str = c->mime == PC_MIME_HEVC ? "video/hevc" : "video/avc";
    AMediaCodec *codec = AMediaCodec_createCodecByName(name);
    if (!codec) return -1;

    AMediaFormat *fmt = AMediaFormat_new();
    AMediaFormat_setString(fmt, AMEDIAFORMAT_KEY_MIME, mime_str);
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_WIDTH, (int32_t)c->width);
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT, (int32_t)c->height);
    /* 请求 NV12（SemiPlanar=21）避免 Flexible 模式下软解返回 I420 但不报准确平面格式；失败时再退回 Flexible */
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_COLOR_FORMAT, COLOR_FMT_YUV420_SEMIPLANAR);

    media_status_t st = AMediaCodec_configure(codec, fmt, NULL, NULL, 0);
    if (st != AMEDIA_OK) {
        AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_COLOR_FORMAT, COLOR_FMT_YUV420_FLEXIBLE);
        st = AMediaCodec_configure(codec, fmt, NULL, NULL, 0);
    }
    AMediaFormat_delete(fmt);
    if (st != AMEDIA_OK) {
        __android_log_print(ANDROID_LOG_WARN, TAG, "configure %s failed: %d", name, (int)st);
        AMediaCodec_delete(codec);
        return -1;
    }
    st = AMediaCodec_start(codec);
    if (st != AMEDIA_OK) {
        __android_log_print(ANDROID_LOG_WARN, TAG, "start %s failed: %d", name, (int)st);
        AMediaCodec_delete(codec);
        return -1;
    }
    c->codec = codec;
    c->hardware = is_hw;
    c->out_color_fmt = COLOR_FMT_YUV420_SEMIPLANAR;
    c->out_stride = (int32_t)c->width;
    c->out_slice_height = (int32_t)c->height;
    c->crop_left = 0;
    c->crop_top = 0;
    c->crop_w = (int32_t)c->width;
    c->crop_h = (int32_t)c->height;
    snprintf(c->host_name, sizeof c->host_name, "%s", name);
    update_output_format(c);
    return 0;
}

static int open_codec_session(codec_session_t *c, const pc_codec_open_t *req, int shm_fd, uint32_t seq) {
    close_codec_session(c, "reopen");

    if (req->mime != PC_MIME_AVC && req->mime != PC_MIME_HEVC) {
        close(shm_fd);
        return PC_HW_E_UNSUPPORTED;
    }
    if (req->width < 16 || req->height < 16 || req->width > 8192 || req->height > 8192 ||
        (req->width & 1u) != 0 || (req->height & 1u) != 0) {
        close(shm_fd);
        return PC_HW_E_SIZE;
    }
    if (req->in_slots == 0 || req->in_slots > MAX_SLOTS ||
        req->out_slots == 0 || req->out_slots > MAX_SLOTS) {
        close(shm_fd);
        return PC_HW_E_SIZE;
    }
    size_t ps = g_pc_host_page_size > 0 ? g_pc_host_page_size : 1u;
    uint64_t min_in = 1u << 20;
    uint64_t min_out = (uint64_t)req->width * (uint64_t)req->height * 3u / 2u;
    if ((uint64_t)req->in_slot_size < min_in || (uint64_t)req->out_slot_size < min_out ||
        (req->in_slot_size % ps) != 0 || (req->out_slot_size % ps) != 0) {
        close(shm_fd);
        return PC_HW_E_SIZE;
    }
    uint64_t total = (uint64_t)req->in_slots * req->in_slot_size +
                     (uint64_t)req->out_slots * req->out_slot_size;
    struct stat st;
    if (fstat(shm_fd, &st) != 0 || st.st_size < 0 || (uint64_t)st.st_size < total) {
        close(shm_fd);
        return PC_HW_E_SIZE;
    }
    int seals = fcntl(shm_fd, F_GET_SEALS);
    if (seals >= 0 && (seals & F_SEAL_SHRINK) == 0) {
        close(shm_fd);
        return PC_HW_E_FD;
    }
    void *m = mmap(NULL, (size_t)total, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
    close(shm_fd);
    if (m == MAP_FAILED) return PC_HW_E_NOMEM;

    c->shm = m;
    c->shm_len = (size_t)total;
    c->mime = req->mime;
    c->width = req->width;
    c->height = req->height;
    c->in_slots = req->in_slots;
    c->in_slot_size = req->in_slot_size;
    c->out_slots = req->out_slots;
    c->out_slot_size = req->out_slot_size;
    c->frame_index = 0;
    c->fallback_reason[0] = '\0';
    snprintf(c->guest_name, sizeof c->guest_name, "%s",
             req->mime == PC_MIME_HEVC ? "pc.hevc.decoder" : "pc.avc.decoder");

    const pc_hw_codec_entry_t *ent = req->mime == PC_MIME_HEVC ? &c->srv->catalog.hevc : &c->srv->catalog.avc;
    int force_sw = (req->flags & PC_CODEC_FLAG_FORCE_SW) != 0;
    int ok = 0;
    if (force_sw) {
        snprintf(c->fallback_reason, sizeof c->fallback_reason, "forced_sw_flag");
        if (ent->sw_name[0] && try_create_codec(c, ent->sw_name, 0) == 0) ok = 1;
    } else {
        if (ent->hw_name[0] && try_create_codec(c, ent->hw_name, 1) == 0) {
            ok = 1;
        } else if (ent->sw_name[0] && try_create_codec(c, ent->sw_name, 0) == 0) {
            snprintf(c->fallback_reason, sizeof c->fallback_reason, "hw_init_failed");
            ok = 1;
        }
    }
    if (!ok) {
        close_codec_session(c, "codec_init_failed");
        return PC_HW_E_DEVICE;
    }

    c->active = 1;
    c->last_progress_ns = hw_mono_ns();
    write_codec_diag(c, "open");

    pc_codec_info_t info;
    memset(&info, 0, sizeof info);
    snprintf(info.name, sizeof info.name, "%s", c->guest_name);
    snprintf(info.host_name, sizeof info.host_name, "%s", c->host_name);
    info.mime = c->mime;
    info.hardware = c->hardware;
    info.max_width = ent->max_w;
    info.max_height = ent->max_h;
    return hw_send_msg(c->fd, PC_CH_CODEC, PC_HW_OPENED, seq, PC_HW_OK, &info, sizeof info, NULL, 0);
}

static int handle_single_msg(codec_session_t *c, const pc_hw_hdr_t *h, const uint8_t *buf,
                             int *rx_fds, uint32_t rx_nfds, int *should_exit);

static int handle_pending_msg(codec_session_t *c, int timeout_ms, int *should_exit) {
    struct pollfd pfd = { .fd = c->fd, .events = POLLIN, .revents = 0 };
    int pr = poll(&pfd, 1, timeout_ms);
    if (pr <= 0) return PC_HW_OK;
    if (pfd.revents & (POLLHUP | POLLERR)) {
        *should_exit = 1;
        return PC_HW_E_PEER_GONE;
    }
    pc_hw_hdr_t h;
    uint8_t buf[PC_HW_MAX_MSG];
    int rx_fds[PC_HW_MAX_FDS];
    uint32_t rx_nfds = 0;
    ssize_t n = hw_recv_msg(c->fd, &h, buf, sizeof buf, rx_fds, PC_HW_MAX_FDS, &rx_nfds);
    if (n <= 0) {
        *should_exit = 1;
        return (int)n;
    }
    return handle_single_msg(c, &h, buf, rx_fds, rx_nfds, should_exit);
}

static int feed_input_buf(codec_session_t *c, const pc_codec_buf_t *ib, uint32_t seq, int *should_exit) {
    if (!c->active || !c->codec) return PC_HW_E_DEVICE;
    if (ib->slot >= c->in_slots || ib->size > c->in_slot_size) return PC_HW_E_SIZE;

    int is_eos = (ib->flags & PC_CODEC_BUF_EOS) != 0;
    uint32_t cflags = 0;
    if (ib->flags & PC_CODEC_BUF_CSD) cflags |= AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG;
    if (is_eos) cflags |= AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM;

    c->last_progress_ns = hw_mono_ns();
    for (;;) {
        if (atomic_load(&c->srv->stop)) return PC_HW_E_PEER_GONE;
        ssize_t idx = AMediaCodec_dequeueInputBuffer(c->codec, 5000);
        if (idx >= 0) {
            size_t bsize = 0;
            uint8_t *dst = AMediaCodec_getInputBuffer(c->codec, (size_t)idx, &bsize);
            if (!dst || ib->size > bsize) return PC_HW_E_SIZE;
            if (ib->size > 0) {
                memcpy(dst, c->shm + (size_t)ib->slot * c->in_slot_size, ib->size);
            }
            media_status_t st = AMediaCodec_queueInputBuffer(
                c->codec, (size_t)idx, 0, ib->size, (uint64_t)(ib->pts_us < 0 ? 0 : ib->pts_us), cflags);
            if (st != AMEDIA_OK) return PC_HW_E_DEVICE;
            if (is_eos) c->in_eos_sent = 1;
            c->last_progress_ns = hw_mono_ns();
            pc_codec_buf_t ack = *ib;
            int sr = hw_send_msg(c->fd, PC_CH_CODEC, PC_CODEC_INPUT_DONE, seq, PC_HW_OK, &ack, sizeof ack, NULL, 0);
            if (sr != 0) return sr;
            int did = 0;
            return drain_one_output(c, 0, &did);
        }
        if (idx != AMEDIACODEC_INFO_TRY_AGAIN_LATER) return PC_HW_E_DEVICE;

        int did = 0;
        int dr = drain_one_output(c, 5000, &did);
        if (dr != PC_HW_OK) return dr;
        if (!did) {
            int mr = handle_pending_msg(c, 5, should_exit);
            if (mr != PC_HW_OK || *should_exit) return mr;
        }
        if (hw_mono_ns() - c->last_progress_ns > TIMEOUT_NS) return PC_HW_E_TIMEOUT;
    }
}

static int drain_to_eos(codec_session_t *c, uint32_t seq, int *should_exit) {
    if (!c->active || !c->codec) return PC_HW_E_DEVICE;
    if (!c->in_eos_sent) {
        pc_codec_buf_t eos_ib;
        memset(&eos_ib, 0, sizeof eos_ib);
        eos_ib.flags = PC_CODEC_BUF_EOS;
        int fr = feed_input_buf(c, &eos_ib, seq, should_exit);
        if (fr != PC_HW_OK) return fr;
    }
    c->last_progress_ns = hw_mono_ns();
    while (!c->out_eos_seen && !*should_exit) {
        if (atomic_load(&c->srv->stop)) return PC_HW_E_PEER_GONE;
        int did = 0;
        int dr = drain_one_output(c, 10000, &did);
        if (dr != PC_HW_OK) return dr;
        if (!did) {
            int mr = handle_pending_msg(c, 10, should_exit);
            if (mr != PC_HW_OK) return mr;
        }
        if (hw_mono_ns() - c->last_progress_ns > TIMEOUT_NS) return PC_HW_E_TIMEOUT;
    }
    return hw_send_msg(c->fd, PC_CH_CODEC, PC_CODEC_EOS, seq, PC_HW_OK, NULL, 0, NULL, 0);
}

static void close_extra_fds(int *fds, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        if (fds[i] >= 0) close(fds[i]);
    }
}

static int handle_list(codec_session_t *c, uint32_t seq) {
    pc_codec_info_t list[2];
    uint32_t count = 0;
    if (c->srv->catalog.avc.hw_name[0] || c->srv->catalog.avc.sw_name[0]) {
        pc_codec_info_t *ci = &list[count++];
        memset(ci, 0, sizeof *ci);
        snprintf(ci->name, sizeof ci->name, "pc.avc.decoder");
        snprintf(ci->host_name, sizeof ci->host_name, "%s",
                 c->srv->catalog.avc.hw_name[0] ? c->srv->catalog.avc.hw_name : c->srv->catalog.avc.sw_name);
        ci->mime = PC_MIME_AVC;
        ci->hardware = c->srv->catalog.avc.hw_name[0] ? 1u : 0u;
        ci->max_width = c->srv->catalog.avc.max_w;
        ci->max_height = c->srv->catalog.avc.max_h;
    }
    if (c->srv->catalog.hevc.hw_name[0] || c->srv->catalog.hevc.sw_name[0]) {
        pc_codec_info_t *ci = &list[count++];
        memset(ci, 0, sizeof *ci);
        snprintf(ci->name, sizeof ci->name, "pc.hevc.decoder");
        snprintf(ci->host_name, sizeof ci->host_name, "%s",
                 c->srv->catalog.hevc.hw_name[0] ? c->srv->catalog.hevc.hw_name : c->srv->catalog.hevc.sw_name);
        ci->mime = PC_MIME_HEVC;
        ci->hardware = c->srv->catalog.hevc.hw_name[0] ? 1u : 0u;
        ci->max_width = c->srv->catalog.hevc.max_w;
        ci->max_height = c->srv->catalog.hevc.max_h;
    }
    return hw_send_msg(c->fd, PC_CH_CODEC, PC_CODEC_LIST_REPLY, seq, PC_HW_OK,
                       list, count * (uint32_t)sizeof(pc_codec_info_t), NULL, 0);
}

static int handle_single_msg(codec_session_t *c, const pc_hw_hdr_t *h, const uint8_t *buf,
                             int *rx_fds, uint32_t rx_nfds, int *should_exit) {
    atomic_fetch_add(&c->srv->total_msgs, 1);

    if (h->type == PC_HW_HELLO) {
        close_extra_fds(rx_fds, rx_nfds);
        return hw_send_msg(c->fd, h->channel, PC_HW_HELLO, h->seq, PC_HW_OK, NULL, 0, NULL, 0);
    }
    if (h->type == PC_HW_STATS) {
        close_extra_fds(rx_fds, rx_nfds);
        pc_hw_stats_t st;
        st.open_fds = hw_count_open_fds();
        st.active_conns = atomic_load(&c->srv->active_conns);
        st.total_msgs = atomic_load(&c->srv->total_msgs);
        st.total_errors = atomic_load(&c->srv->total_errors);
        return hw_send_msg(c->fd, h->channel, PC_HW_STATS, h->seq, PC_HW_OK, &st, sizeof st, NULL, 0);
    }
    if (h->channel != PC_CH_CODEC) {
        close_extra_fds(rx_fds, rx_nfds);
        atomic_fetch_add(&c->srv->total_errors, 1);
        return hw_send_msg(c->fd, h->channel, PC_HW_ERROR, h->seq, PC_HW_E_UNSUPPORTED, NULL, 0, NULL, 0);
    }

    switch (h->type) {
    case PC_CODEC_LIST:
        close_extra_fds(rx_fds, rx_nfds);
        return handle_list(c, h->seq);
    case PC_HW_OPEN:
        if (h->len != sizeof(pc_codec_open_t) || rx_nfds != 1u) {
            close_extra_fds(rx_fds, rx_nfds);
            return hw_send_msg(c->fd, PC_CH_CODEC, PC_HW_ERROR, h->seq, PC_HW_E_PROTO, NULL, 0, NULL, 0);
        }
        {
            pc_codec_open_t req;
            memcpy(&req, buf, sizeof req);
            int rc = open_codec_session(c, &req, rx_fds[0], h->seq);
            if (rc != PC_HW_OK) {
                atomic_fetch_add(&c->srv->total_errors, 1);
                (void)hw_send_msg(c->fd, PC_CH_CODEC, PC_HW_ERROR, h->seq, rc, NULL, 0, NULL, 0);
            }
            return PC_HW_OK;
        }
    case PC_CODEC_INPUT:
        close_extra_fds(rx_fds, rx_nfds);
        if (h->len != sizeof(pc_codec_buf_t)) {
            return hw_send_msg(c->fd, PC_CH_CODEC, PC_HW_ERROR, h->seq, PC_HW_E_SIZE, NULL, 0, NULL, 0);
        }
        {
            pc_codec_buf_t ib;
            memcpy(&ib, buf, sizeof ib);
            int rc = feed_input_buf(c, &ib, h->seq, should_exit);
            if (rc != PC_HW_OK) {
                atomic_fetch_add(&c->srv->total_errors, 1);
                (void)hw_send_msg(c->fd, PC_CH_CODEC, PC_HW_ERROR, h->seq, rc, NULL, 0, NULL, 0);
            }
            return PC_HW_OK;
        }
    case PC_CODEC_OUTPUT_DONE:
        close_extra_fds(rx_fds, rx_nfds);
        if (h->len != sizeof(pc_codec_buf_t)) return PC_HW_OK;
        {
            pc_codec_buf_t db;
            memcpy(&db, buf, sizeof db);
            if (db.slot < c->out_slots) {
                c->out_busy[db.slot] = 0;
                c->last_progress_ns = hw_mono_ns();
            }
            int did = 0;
            return drain_one_output(c, 0, &did);
        }
    case PC_CODEC_EOS:
        close_extra_fds(rx_fds, rx_nfds);
        {
            int rc = drain_to_eos(c, h->seq, should_exit);
            if (rc != PC_HW_OK) {
                atomic_fetch_add(&c->srv->total_errors, 1);
                (void)hw_send_msg(c->fd, PC_CH_CODEC, PC_HW_ERROR, h->seq, rc, NULL, 0, NULL, 0);
            }
            return PC_HW_OK;
        }
    case PC_HW_CLOSE:
        close_extra_fds(rx_fds, rx_nfds);
        close_codec_session(c, "closed");
        return hw_send_msg(c->fd, PC_CH_CODEC, PC_HW_CLOSE, h->seq, PC_HW_OK, NULL, 0, NULL, 0);
    default:
        close_extra_fds(rx_fds, rx_nfds);
        atomic_fetch_add(&c->srv->total_errors, 1);
        return hw_send_msg(c->fd, PC_CH_CODEC, PC_HW_ERROR, h->seq, PC_HW_E_PROTO, NULL, 0, NULL, 0);
    }
}

void hw_codec_handle_conn(pc_hw_server_t *srv, int conn_fd,
                          const pc_hw_hdr_t *first_h, const uint8_t *first_buf,
                          int *first_fds, uint32_t first_nfds) {
    codec_session_t c;
    memset(&c, 0, sizeof c);
    c.srv = srv;
    c.fd = conn_fd;

    int should_exit = 0;
    if (first_h && handle_single_msg(&c, first_h, first_buf, first_fds, first_nfds, &should_exit) != PC_HW_OK) {
        close_codec_session(&c, "disconnect");
        return;
    }

    uint8_t buf[PC_HW_MAX_MSG];
    while (!atomic_load(&srv->stop) && !should_exit) {
        pc_hw_hdr_t h;
        int rx_fds[PC_HW_MAX_FDS];
        uint32_t rx_nfds = 0;
        ssize_t n = hw_recv_msg(conn_fd, &h, buf, sizeof buf, rx_fds, PC_HW_MAX_FDS, &rx_nfds);
        if (n <= 0) break;
        if (handle_single_msg(&c, &h, buf, rx_fds, rx_nfds, &should_exit) != PC_HW_OK) {
            break;
        }
    }
    close_codec_session(&c, "disconnect");
}
