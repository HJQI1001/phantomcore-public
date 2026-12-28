/* PhantomCore M6/M2-2: 宿主渲染。
 * 保留 Phase 1 共享内存三缓冲回落路径，并新增 M2-2 AHardwareBuffer 零拷贝消费路径（§5.1 / §5.6）。
 * 每帧记录 seq,guest_mono_ns,host_mono_ns,crc_ok 到 files/diag/frames.csv，后端状态写入 gpu_backend.json。 */
#include <jni.h>
#include <android/hardware_buffer.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include "pc/pc_gfx.h"
#include "pc/pc_gpu.h"
#include "pc_common.h"

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *reserved) {
    (void)vm;
    (void)reserved;
    pc_common_page_init();
    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur < 1024u) {
        rlim_t target = rl.rlim_max < 1024u ? rl.rlim_max : 1024u;
        if (target > rl.rlim_cur) {
            rl.rlim_cur = target;
            (void)setrlimit(RLIMIT_NOFILE, &rl);
        }
    }
    return JNI_VERSION_1_6;
}

typedef struct gfx {
    EGLDisplay dpy;
    EGLSurface surf;
    EGLContext ctx;
    ANativeWindow *win;
    GLuint prog, tex;
    int fb_fd;
    pc_fb_header_t *map;
    size_t map_len;
    FILE *csv;
    uint64_t frames;          /* 本渲染器写入 frames.csv 的帧数 */
    uint64_t last_seq;        /* 本 Surface 已上屏的帧序号 */
    uint64_t fb_ino;          /* fb memfd 身份：区分不同的 Guest 会话 */
    uint64_t cpu_copy_bytes;  /* 累计 CPU 像素拷贝字节数 */
    uint32_t tex_w, tex_h;
    uint32_t crc_table[256];
    char backend_json[256];
    uint64_t last_json_ns;
} gfx_t;

typedef struct ahb_slot_rx {
    AHardwareBuffer *ahb;
    EGLImageKHR img;
    uint32_t width;
    uint32_t height;
    uint32_t stride_px;
} ahb_slot_rx_t;

typedef struct ahb_gfx {
    EGLDisplay dpy;
    EGLSurface surf;
    EGLContext ctx;
    ANativeWindow *win;
    GLuint prog, tex;
    int sock_fd;
    FILE *csv;
    uint64_t session_id;
    uint64_t rec_key;         /* 区分 AHB 会话与 shm inode */
    uint64_t frames;
    uint64_t last_seq;
    uint64_t flushed_seq;
    uint32_t csv_unflushed;
    uint64_t ahb_received;
    uint64_t crc_sampled;
    uint64_t crc_bad;
    uint64_t last_json_ns;
    uint32_t pace_target_hz;
    uint32_t pace_clamped_hz;
    uint64_t pace_interval_ns;
    uint32_t sink_mode;
    uint32_t sink_max_bg_hz;
    uint64_t sink_switches;
    char backend_name[16];
    char backend_json[256];
    uint32_t crc_table[256];
    ahb_slot_rx_t slots[PC_GPU_SLOTS];
    PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC fn_gncb;
    PFNEGLCREATEIMAGEKHRPROC fn_create_img;
    PFNEGLDESTROYIMAGEKHRPROC fn_destroy_img;
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC fn_tex_img;
    PFNEGLCREATESYNCKHRPROC fn_create_sync;
    PFNEGLDESTROYSYNCKHRPROC fn_destroy_sync;
    PFNEGLWAITSYNCKHRPROC fn_wait_sync;
    PFNEGLDUPNATIVEFENCEFDANDROIDPROC fn_dup_fence;
    int has_native_fence;
} ahb_gfx_t;

/* 已记录到 frames.csv 的位置。跨 Surface 重建保留（同一时刻只有一个渲染线程），避免重复行。 */
static uint64_t g_rec_ino, g_rec_seq;

static const char *VS =
    "attribute vec2 p; varying vec2 t;"
    "void main(){ t = vec2((p.x+1.0)*0.5, 1.0-(p.y+1.0)*0.5); gl_Position = vec4(p,0.0,1.0); }";
static const char *FS =
    "precision mediump float; varying vec2 t; uniform sampler2D s;"
    "void main(){ vec4 c = texture2D(s, t); gl_FragColor = vec4(c.b, c.g, c.r, 1.0); }";

static const char *VS_AHB =
    "attribute vec2 p; varying vec2 t;"
    "void main(){ t = vec2((p.x+1.0)*0.5, (p.y+1.0)*0.5); gl_Position = vec4(p,0.0,1.0); }";
static const char *FS_AHB =
    "#extension GL_OES_EGL_image_external : require\n"
    "precision mediump float; varying vec2 t; uniform samplerExternalOES s;"
    "void main(){ gl_FragColor = vec4(texture2D(s, t).rgb, 1.0); }";

static GLuint compile(GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, 0);
    glCompileShader(s);
    return s;
}

static uint64_t mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int ext_has_token(const char *exts, const char *name) {
    if (!exts || !name) return 0;
    size_t nl = strlen(name);
    const char *p = exts;
    while ((p = strstr(p, name)) != NULL) {
        int l = (p == exts || p[-1] == ' ');
        int r = (p[nl] == '\0' || p[nl] == ' ');
        if (l && r) return 1;
        p += nl;
    }
    return 0;
}

static void write_backend_json_shm(gfx_t *g, int force) {
    if (!g->backend_json[0]) return;
    uint64_t now = mono_ns();
    if (!force && now - g->last_json_ns < 500000000ull) return;
    g->last_json_ns = now;
    char tmp[280];
    snprintf(tmp, sizeof tmp, "%s.tmp", g->backend_json);
    FILE *fp = fopen(tmp, "we");
    if (!fp) return;
    fprintf(fp,
            "{\n"
            "  \"backend\": \"shm\",\n"
            "  \"zero_copy\": false,\n"
            "  \"degraded\": true,\n"
            "  \"cpu_copy_bytes\": %llu,\n"
            "  \"software_renderer\": false,\n"
            "  \"ahb_handles_received\": 0,\n"
            "  \"frames_presented\": %llu\n"
            "}\n",
            (unsigned long long)g->cpu_copy_bytes,
            (unsigned long long)g->frames);
    fclose(fp);
    rename(tmp, g->backend_json);
}

static void write_backend_json_ahb(ahb_gfx_t *g, int force) {
    if (!g->backend_json[0]) return;
    uint64_t now = mono_ns();
    if (!force && now - g->last_json_ns < 500000000ull) return;
    g->last_json_ns = now;
    char tmp[280];
    snprintf(tmp, sizeof tmp, "%s.tmp", g->backend_json);
    FILE *fp = fopen(tmp, "we");
    if (!fp) return;
    fprintf(fp,
            "{\n"
            "  \"backend\": \"%s\",\n"
            "  \"session_id\": %llu,\n"
            "  \"zero_copy\": true,\n"
            "  \"degraded\": false,\n"
            "  \"cpu_copy_bytes\": 0,\n"
            "  \"software_renderer\": false,\n"
            "  \"ahb_handles_received\": %llu,\n"
            "  \"frames_presented\": %llu,\n"
            "  \"crc_sampled\": %llu,\n"
            "  \"crc_bad\": %llu,\n"
            "  \"pace_target_hz\": %u,\n"
            "  \"pace_clamped_hz\": %u,\n"
            "  \"pace_interval_ns\": %llu,\n"
            "  \"sink_mode\": \"%s\",\n"
            "  \"sink_max_bg_hz\": %u,\n"
            "  \"sink_switches\": %llu,\n"
            "  \"last_seq\": %llu\n"
            "}\n",
            g->backend_name,
            (unsigned long long)g->session_id,
            (unsigned long long)g->ahb_received,
            (unsigned long long)g->frames,
            (unsigned long long)g->crc_sampled,
            (unsigned long long)g->crc_bad,
            g->pace_target_hz,
            g->pace_clamped_hz,
            (unsigned long long)g->pace_interval_ns,
            g->sink_mode == PC_SINK_OFFSCREEN ? "offscreen" : "display",
            g->sink_max_bg_hz,
            (unsigned long long)g->sink_switches,
            (unsigned long long)g->last_seq);
    fclose(fp);
    rename(tmp, g->backend_json);
    g->flushed_seq = g->last_seq;
}

static void derive_backend_json(const char *csv_path, char *out, size_t cap) {
    if (!csv_path || !cap) return;
    const char *slash = strrchr(csv_path, '/');
    if (!slash) {
        out[0] = '\0';
        return;
    }
    size_t dlen = (size_t)(slash - csv_path);
    if (dlen + 20 >= cap) {
        out[0] = '\0';
        return;
    }
    memcpy(out, csv_path, dlen);
    snprintf(out + dlen, cap - dlen, "/gpu_backend.json");
}

static uint32_t ahb_crc32_rows(const uint32_t table[256], AHardwareBuffer *ahb,
                               uint32_t width, uint32_t height, uint32_t stride_px) {
    void *vaddr = NULL;
    /* 优先请求 CPU_READ_OFTEN（缓存映射），失败时退回 RARELY；按行 memcpy 进局部缓冲再计算 CRC32 */
    int rc = AHardwareBuffer_lock(ahb, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, -1, NULL, &vaddr);
    if (rc != 0 || !vaddr) {
        rc = AHardwareBuffer_lock(ahb, AHARDWAREBUFFER_USAGE_CPU_READ_RARELY, -1, NULL, &vaddr);
    }
    if (rc != 0 || !vaddr) {
        return 0;
    }
    const uint8_t *base = (const uint8_t *)vaddr;
    size_t row_bytes = (size_t)stride_px * 4u;
    size_t valid_bytes = (size_t)width * 4u;
    uint8_t stack_row[8192];
    uint8_t *row_buf = valid_bytes <= sizeof stack_row ? stack_row : malloc(valid_bytes);
    if (!row_buf) {
        AHardwareBuffer_unlock(ahb, NULL);
        return 0;
    }
    uint32_t c = 0xffffffffu;
    for (uint32_t y = 0; y < height; y++) {
        memcpy(row_buf, base + (size_t)y * row_bytes, valid_bytes);
        for (size_t i = 0; i < valid_bytes; i++) {
            c = table[(c ^ row_buf[i]) & 0xffu] ^ (c >> 8);
        }
    }
    if (row_buf != stack_row) free(row_buf);
    AHardwareBuffer_unlock(ahb, NULL);
    return ~c;
}

JNIEXPORT jlong JNICALL
Java_io_github_shtouq_phantomcore_GuestSurfaceView_nativeCreate(JNIEnv *env, jclass cls, jobject surface,
                                                                 jint fb_fd, jstring jcsv) {
    (void)cls;
    gfx_t *g = calloc(1, sizeof *g);
    if (!g) return 0;
    g->win = ANativeWindow_fromSurface(env, surface);
    g->fb_fd = fb_fd;
    pc_crc32_init(g->crc_table);
    struct stat st;
    if (fb_fd >= 0 && fstat(fb_fd, &st) == 0) g->fb_ino = (uint64_t)st.st_ino;
    g->dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(g->dpy, 0, 0);
    const EGLint cfg_attr[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
                                EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE };
    EGLConfig cfg; EGLint n = 0;
    eglChooseConfig(g->dpy, cfg_attr, &cfg, 1, &n);
    EGLint fmt;
    eglGetConfigAttrib(g->dpy, cfg, EGL_NATIVE_VISUAL_ID, &fmt);
    ANativeWindow_setBuffersGeometry(g->win, 0, 0, fmt);
    g->surf = eglCreateWindowSurface(g->dpy, cfg, g->win, 0);
    const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    g->ctx = eglCreateContext(g->dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
    eglMakeCurrent(g->dpy, g->surf, g->surf, g->ctx);

    g->prog = glCreateProgram();
    glAttachShader(g->prog, compile(GL_VERTEX_SHADER, VS));
    glAttachShader(g->prog, compile(GL_FRAGMENT_SHADER, FS));
    glBindAttribLocation(g->prog, 0, "p");
    glLinkProgram(g->prog);
    glGenTextures(1, &g->tex);
    glBindTexture(GL_TEXTURE_2D, g->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    if (fb_fd >= 0) {
        off_t len = lseek(fb_fd, 0, SEEK_END);
        if (len > 0 && (uint64_t)len < sizeof(pc_fb_header_t)) {
            eglMakeCurrent(g->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            glDeleteTextures(1, &g->tex);
            eglDestroySurface(g->dpy, g->surf);
            eglDestroyContext(g->dpy, g->ctx);
            eglTerminate(g->dpy);
            if (g->win) ANativeWindow_release(g->win);
            free(g);
            return 0;
        }
        if (len > 0) {
            g->map_len = (size_t)len;
            void *m = mmap(0, g->map_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb_fd, 0);
            if (m != MAP_FAILED) g->map = m;
        }
    }
    if (jcsv) {
        const char *p = (*env)->GetStringUTFChars(env, jcsv, 0);
        derive_backend_json(p, g->backend_json, sizeof g->backend_json);
        g->csv = fopen(p, "ae");
        if (g->csv && fseek(g->csv, 0, SEEK_END) == 0 && ftell(g->csv) == 0) {
            fprintf(g->csv, "seq,guest_mono_ns,host_mono_ns,crc_ok\n");
            fflush(g->csv);
        }
        (*env)->ReleaseStringUTFChars(env, jcsv, p);
    }
    write_backend_json_shm(g, 1);
    eglMakeCurrent(g->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    return (jlong)(intptr_t)g;
}

static void record_frame(gfx_t *g, pc_fb_header_t *fh, uint32_t slot, const uint8_t *px, uint64_t seq) {
    if (g->fb_ino == g_rec_ino && seq <= g_rec_seq) return;
    g_rec_ino = g->fb_ino;
    g_rec_seq = seq;
    int crc_ok = -1;
    if (g->frames % 30 == 0)
        crc_ok = pc_crc32(g->crc_table, px, (size_t)fh->stride_bytes * fh->height) == fh->slot[slot].crc32 ? 1 : 0;
    if (g->csv) {
        fprintf(g->csv, "%llu,%llu,%llu,%d\n", (unsigned long long)seq,
                (unsigned long long)fh->slot[slot].mono_ns, (unsigned long long)mono_ns(), crc_ok);
        fflush(g->csv);
    }
    atomic_fetch_add(&fh->consumed, 1);
    g->frames++;
}

static void draw_texture_target(EGLDisplay dpy, EGLSurface surf, GLuint prog, GLenum target, GLuint tex) {
    static const GLfloat quad[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    EGLint w = 0, h = 0;
    eglQuerySurface(dpy, surf, EGL_WIDTH, &w);
    eglQuerySurface(dpy, surf, EGL_HEIGHT, &h);
    glViewport(0, 0, w, h);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(prog);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(target, tex);
    glUniform1i(glGetUniformLocation(prog, "s"), 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
    glEnableVertexAttribArray(0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    eglSwapBuffers(dpy, surf);
}

static int fb_layout_ok(const gfx_t *g, const pc_fb_header_t *fh, uint32_t slot) {
    if (g->map_len < sizeof(pc_fb_header_t)) return 0;
    if (slot >= PC_FB_SLOTS) return 0;
    if (fh->width == 0 || fh->height == 0) return 0;
    if ((uint64_t)fh->stride_bytes < (uint64_t)fh->width * 4u) return 0;
    if ((uint64_t)fh->slot_bytes < (uint64_t)fh->stride_bytes * (uint64_t)fh->height) return 0;
    if ((uint64_t)fh->data_off < sizeof(pc_fb_header_t)) return 0;
    if ((uint64_t)fh->data_off > (uint64_t)g->map_len) return 0;
    uint64_t avail = (uint64_t)g->map_len - (uint64_t)fh->data_off;
    uint64_t off = (uint64_t)slot * (uint64_t)fh->slot_bytes;
    if (off > avail || (uint64_t)fh->slot_bytes > avail - off) return 0;
    return 1;
}

JNIEXPORT jlong JNICALL
Java_io_github_shtouq_phantomcore_GuestSurfaceView_nativeRenderFrame(JNIEnv *env, jclass cls, jlong h) {
    (void)env; (void)cls;
    gfx_t *g = (gfx_t *)(intptr_t)h;
    if (!g) return -1;
    pc_fb_header_t *fh = g->map;
    if (!fh || g->map_len < sizeof(pc_fb_header_t) || fh->magic != PC_FB_MAGIC) return -1;
    uint32_t slot = pc_fb_acquire_read(fh);
    if (slot >= PC_FB_SLOTS) return -1;
    if (!fb_layout_ok(g, fh, slot)) {
        pc_fb_release_read(fh);
        return -1;
    }
    uint64_t seq = fh->slot[slot].frame_seq;
    if (seq == g->last_seq) {
        pc_fb_release_read(fh);
        return -1;
    }
    eglMakeCurrent(g->dpy, g->surf, g->surf, g->ctx);
    const uint8_t *px = (const uint8_t *)fh + fh->data_off + (size_t)slot * fh->slot_bytes;
    glBindTexture(GL_TEXTURE_2D, g->tex);
    if (g->tex_w != fh->width || g->tex_h != fh->height) {
        g->tex_w = fh->width;
        g->tex_h = fh->height;
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)fh->width, (GLsizei)fh->height, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, px);
    } else {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, (GLsizei)fh->width, (GLsizei)fh->height, GL_RGBA,
                        GL_UNSIGNED_BYTE, px);
    }
    g->cpu_copy_bytes += (uint64_t)fh->stride_bytes * (uint64_t)fh->height;
    record_frame(g, fh, slot, px, seq);
    g->last_seq = seq;
    pc_fb_release_read(fh);
    draw_texture_target(g->dpy, g->surf, g->prog, GL_TEXTURE_2D, g->tex);
    write_backend_json_shm(g, 0);
    return (jlong)seq;
}

JNIEXPORT void JNICALL
Java_io_github_shtouq_phantomcore_GuestSurfaceView_nativeDestroy(JNIEnv *env, jclass cls, jlong h) {
    (void)env; (void)cls;
    gfx_t *g = (gfx_t *)(intptr_t)h;
    if (!g) return;
    write_backend_json_shm(g, 1);
    eglMakeCurrent(g->dpy, g->surf, g->surf, g->ctx);
    glDeleteTextures(1, &g->tex);
    eglMakeCurrent(g->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(g->dpy, g->surf);
    eglDestroyContext(g->dpy, g->ctx);
    eglTerminate(g->dpy);
    if (g->win) ANativeWindow_release(g->win);
    if (g->map) munmap(g->map, g->map_len);
    if (g->fb_fd >= 0) close(g->fb_fd);
    if (g->csv) fclose(g->csv);
    free(g);
}

/* ==================== M2-2: AHardwareBuffer 零拷贝消费路径 ==================== */

static int send_out_release(int sock_fd, uint32_t slot, uint64_t seq, int fence_fd) {
    pc_gpu_hdr_t h;
    memset(&h, 0, sizeof h);
    h.magic = PC_GPU_MAGIC;
    h.version = PC_GPU_VERSION;
    h.type = PC_OUT_RELEASE;
    h.seq = (uint32_t)(seq & 0xffffffffu);
    h.len = sizeof(pc_gpu_out_release_t);
    h.n_fds = fence_fd >= 0 ? 1u : 0u;

    pc_gpu_out_release_t rel;
    rel.slot = slot;
    rel.has_fence = fence_fd >= 0 ? 1u : 0u;
    rel.frame_seq = seq;

    struct iovec iov[2];
    iov[0].iov_base = &h;
    iov[0].iov_len = sizeof h;
    iov[1].iov_base = &rel;
    iov[1].iov_len = sizeof rel;

    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = iov;
    msg.msg_iovlen = 2;
    char cbuf[CMSG_SPACE(sizeof(int))];
    if (fence_fd >= 0) {
        memset(cbuf, 0, sizeof cbuf);
        msg.msg_control = cbuf;
        msg.msg_controllen = sizeof cbuf;
        struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_RIGHTS;
        cm->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(cm), &fence_fd, sizeof(int));
    }
    return sendmsg(sock_fd, &msg, MSG_NOSIGNAL) >= (ssize_t)sizeof h ? 0 : -1;
}

/* 向 :gpu_slot 发送离屏/前台渲染槽切换指令（M4-0a） */
static int send_out_sink(int sock_fd, uint32_t mode, uint32_t max_bg_hz, uint32_t session_id) {
    if (sock_fd < 0) return -1;
    pc_gpu_sink_t sk = pc_gpu_normalize_sink(mode, max_bg_hz, session_id);
    pc_gpu_hdr_t h;
    memset(&h, 0, sizeof h);
    h.magic = PC_GPU_MAGIC;
    h.version = PC_GPU_VERSION;
    h.type = PC_OUT_SINK;
    h.seq = 0;
    h.len = sizeof sk;
    struct iovec iov[2];
    iov[0].iov_base = &h;
    iov[0].iov_len = sizeof h;
    iov[1].iov_base = &sk;
    iov[1].iov_len = sizeof sk;
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = iov;
    msg.msg_iovlen = 2;
    return sendmsg(sock_fd, &msg, MSG_NOSIGNAL) >= (ssize_t)sizeof h ? 0 : -1;
}

static void ahb_release_slot(ahb_gfx_t *g, uint32_t idx) {
    if (idx >= PC_GPU_SLOTS) return;
    ahb_slot_rx_t *s = &g->slots[idx];
    if (s->img != EGL_NO_IMAGE_KHR && g->fn_destroy_img) {
        g->fn_destroy_img(g->dpy, s->img);
        s->img = EGL_NO_IMAGE_KHR;
    }
    if (s->ahb) {
        AHardwareBuffer_release(s->ahb);
        s->ahb = NULL;
    }
    s->width = 0;
    s->height = 0;
    s->stride_px = 0;
}

JNIEXPORT jlong JNICALL
Java_io_github_shtouq_phantomcore_GuestSurfaceView_nativeCreateAhb(
    JNIEnv *env, jclass cls, jobject surface, jstring joutSock, jstring jcsv,
    jstring jbackend, jlong sessionId) {
    (void)cls;
    const char *sock_path = joutSock ? (*env)->GetStringUTFChars(env, joutSock, NULL) : "";
    int sfd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (sfd < 0) {
        if (joutSock) (*env)->ReleaseStringUTFChars(env, joutSock, sock_path);
        return 0;
    }
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    if (strlen(sock_path) >= sizeof sa.sun_path) {
        close(sfd);
        if (joutSock) (*env)->ReleaseStringUTFChars(env, joutSock, sock_path);
        return 0;
    }
    strncpy(sa.sun_path, sock_path, sizeof sa.sun_path - 1);
    int connected = connect(sfd, (struct sockaddr *)&sa, sizeof sa);
    if (joutSock) (*env)->ReleaseStringUTFChars(env, joutSock, sock_path);
    if (connected != 0) {
        close(sfd);
        return 0;
    }

    ahb_gfx_t *g = calloc(1, sizeof *g);
    if (!g) {
        close(sfd);
        return 0;
    }
    g->sock_fd = sfd;
    g->session_id = (uint64_t)sessionId;
    g->rec_key = ((uint64_t)sessionId) | (1ull << 63);
    pc_crc32_init(g->crc_table);
    if (jbackend) {
        const char *bn = (*env)->GetStringUTFChars(env, jbackend, NULL);
        snprintf(g->backend_name, sizeof g->backend_name, "%s", bn);
        (*env)->ReleaseStringUTFChars(env, jbackend, bn);
    } else {
        snprintf(g->backend_name, sizeof g->backend_name, "gles");
    }

    g->win = ANativeWindow_fromSurface(env, surface);
    g->dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(g->dpy, 0, 0);
    const EGLint cfg_attr[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
                                EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE };
    EGLConfig cfg; EGLint n = 0;
    eglChooseConfig(g->dpy, cfg_attr, &cfg, 1, &n);
    EGLint fmt;
    eglGetConfigAttrib(g->dpy, cfg, EGL_NATIVE_VISUAL_ID, &fmt);
    ANativeWindow_setBuffersGeometry(g->win, 0, 0, fmt);
    g->surf = eglCreateWindowSurface(g->dpy, cfg, g->win, 0);
    const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    g->ctx = eglCreateContext(g->dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
    if (!eglMakeCurrent(g->dpy, g->surf, g->surf, g->ctx)) {
        close(g->sock_fd);
        if (g->win) ANativeWindow_release(g->win);
        free(g);
        return 0;
    }

    const char *egl_exts = eglQueryString(g->dpy, EGL_EXTENSIONS);
    g->fn_gncb = (PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC)(void *)eglGetProcAddress("eglGetNativeClientBufferANDROID");
    g->fn_create_img = (PFNEGLCREATEIMAGEKHRPROC)(void *)eglGetProcAddress("eglCreateImageKHR");
    g->fn_destroy_img = (PFNEGLDESTROYIMAGEKHRPROC)(void *)eglGetProcAddress("eglDestroyImageKHR");
    g->fn_tex_img = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)(void *)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    g->fn_create_sync = (PFNEGLCREATESYNCKHRPROC)(void *)eglGetProcAddress("eglCreateSyncKHR");
    g->fn_destroy_sync = (PFNEGLDESTROYSYNCKHRPROC)(void *)eglGetProcAddress("eglDestroySyncKHR");
    g->fn_wait_sync = (PFNEGLWAITSYNCKHRPROC)(void *)eglGetProcAddress("eglWaitSyncKHR");
    g->fn_dup_fence = (PFNEGLDUPNATIVEFENCEFDANDROIDPROC)(void *)eglGetProcAddress("eglDupNativeFenceFDANDROID");
    g->has_native_fence = ext_has_token(egl_exts, "EGL_ANDROID_native_fence_sync") &&
                          g->fn_create_sync && g->fn_destroy_sync && g->fn_wait_sync && g->fn_dup_fence;

    if (!g->fn_gncb || !g->fn_create_img || !g->fn_destroy_img || !g->fn_tex_img) {
        eglMakeCurrent(g->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroySurface(g->dpy, g->surf);
        eglDestroyContext(g->dpy, g->ctx);
        eglTerminate(g->dpy);
        if (g->win) ANativeWindow_release(g->win);
        close(g->sock_fd);
        free(g);
        return 0;
    }

    g->prog = glCreateProgram();
    glAttachShader(g->prog, compile(GL_VERTEX_SHADER, VS_AHB));
    glAttachShader(g->prog, compile(GL_FRAGMENT_SHADER, FS_AHB));
    glBindAttribLocation(g->prog, 0, "p");
    glLinkProgram(g->prog);

    glGenTextures(1, &g->tex);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, g->tex);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    if (jcsv) {
        const char *p = (*env)->GetStringUTFChars(env, jcsv, 0);
        derive_backend_json(p, g->backend_json, sizeof g->backend_json);
        g->csv = fopen(p, "ae");
        if (g->csv && fseek(g->csv, 0, SEEK_END) == 0 && ftell(g->csv) == 0) {
            fprintf(g->csv, "seq,guest_mono_ns,host_mono_ns,crc_ok\n");
            fflush(g->csv);
        }
        (*env)->ReleaseStringUTFChars(env, jcsv, p);
    }
    g->sink_mode = PC_SINK_DISPLAY;
    g->sink_max_bg_hz = PC_GPU_SINK_DEFAULT_BG_HZ;
    g->sink_switches = 1;
    (void)send_out_sink(g->sock_fd, PC_SINK_DISPLAY, PC_GPU_SINK_DEFAULT_BG_HZ, 0u);
    write_backend_json_ahb(g, 1);
    eglMakeCurrent(g->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    return (jlong)(intptr_t)g;
}

/* 返回值：>0 为本次上屏 seq，-1 为暂时无帧，-2 为 socket 断开/出错需重连 */
JNIEXPORT jlong JNICALL
Java_io_github_shtouq_phantomcore_GuestSurfaceView_nativeRenderAhbFrame(JNIEnv *env, jclass cls, jlong h) {
    (void)env; (void)cls;
    ahb_gfx_t *g = (ahb_gfx_t *)(intptr_t)h;
    if (!g || g->sock_fd < 0) return -2;

    struct pollfd pfd = { .fd = g->sock_fd, .events = POLLIN, .revents = 0 };
    int pr = poll(&pfd, 1, 20);
    if (pr == 0) {
        if (g->csv && g->csv_unflushed > 0u) {
            fflush(g->csv);
            g->csv_unflushed = 0u;
        }
        if (g->last_seq != g->flushed_seq) {
            write_backend_json_ahb(g, 1);
        }
        return -1;
    }
    if (pr < 0 || (pfd.revents & (POLLHUP | POLLERR))) return -2;

    pc_gpu_hdr_t hdr;
    pc_gpu_out_frame_t of;
    memset(&hdr, 0, sizeof hdr);
    memset(&of, 0, sizeof of);

    struct iovec iov[2];
    iov[0].iov_base = &hdr;
    iov[0].iov_len = sizeof hdr;
    iov[1].iov_base = &of;
    iov[1].iov_len = sizeof of;

    char cbuf[CMSG_SPACE(sizeof(int) * 2)];
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = iov;
    msg.msg_iovlen = 2;
    msg.msg_control = cbuf;
    msg.msg_controllen = sizeof cbuf;

    ssize_t n = recvmsg(g->sock_fd, &msg, MSG_CMSG_CLOEXEC);
    int acq_fence = -1;
    for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm; cm = CMSG_NXTHDR(&msg, cm)) {
        if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS && cm->cmsg_len >= CMSG_LEN(sizeof(int))) {
            int f = -1;
            memcpy(&f, CMSG_DATA(cm), sizeof(int));
            if (acq_fence < 0) acq_fence = f;
            else if (f >= 0) close(f);
        }
    }
    if (n <= 0) {
        if (acq_fence >= 0) close(acq_fence);
        return -2;
    }
    if ((size_t)n < sizeof hdr || pc_gpu_validate_hdr(&hdr) != 0) {
        if (acq_fence >= 0) close(acq_fence);
        return -2;
    }
    if (hdr.type == PC_OUT_PACE) {
        if (acq_fence >= 0) close(acq_fence);
        if (hdr.len != sizeof(pc_gpu_pace_t) || (size_t)n < sizeof hdr + sizeof(pc_gpu_pace_t)) {
            return -2;
        }
        pc_gpu_pace_t pace;
        memcpy(&pace, &of, sizeof pace);
        if (pc_gpu_validate_pace(&pace) == 0) {
            g->pace_target_hz = pace.target_hz;
            g->pace_clamped_hz = pace.clamped_hz;
            g->pace_interval_ns = pace.interval_ns;
            write_backend_json_ahb(g, 1);
            return -3;
        }
        return -1;
    }
    if (hdr.type == PC_OUT_SINK) {
        if (acq_fence >= 0) close(acq_fence);
        if (hdr.len != sizeof(pc_gpu_sink_t) || (size_t)n < sizeof hdr + sizeof(pc_gpu_sink_t)) {
            return -2;
        }
        pc_gpu_sink_t sk;
        memcpy(&sk, &of, sizeof sk);
        if (pc_gpu_validate_sink(&sk) == 0) {
            g->sink_mode = sk.mode;
            g->sink_max_bg_hz = sk.max_bg_hz;
            g->sink_switches++;
            write_backend_json_ahb(g, 1);
        }
        return -1;
    }
    if ((size_t)n < sizeof hdr + sizeof of || hdr.type != PC_OUT_FRAME) {
        if (acq_fence >= 0) close(acq_fence);
        return -2;
    }

    if (of.session_id != 0 && of.session_id != g->session_id) {
        g->session_id = of.session_id;
        g->rec_key = 0x4148420000000000ull ^ g->session_id;
    }
    if (of.reserved == PC_GPU_BE_VK) {
        snprintf(g->backend_name, sizeof g->backend_name, "vk");
    } else if (of.reserved == PC_GPU_BE_GLES) {
        snprintf(g->backend_name, sizeof g->backend_name, "gles");
    }

    uint32_t slot = of.frame.slot;
    if (slot >= PC_GPU_SLOTS) {
        if (acq_fence >= 0) close(acq_fence);
        return -1;
    }
    ahb_slot_rx_t *s = &g->slots[slot];

    if (of.flags & PC_OUT_FLAG_HAS_AHB) {
        AHardwareBuffer *new_ahb = NULL;
        if (AHardwareBuffer_recvHandleFromUnixSocket(g->sock_fd, &new_ahb) != 0 || !new_ahb) {
            if (acq_fence >= 0) close(acq_fence);
            return -2;
        }
        ahb_release_slot(g, slot);
        s->ahb = new_ahb;
        AHardwareBuffer_Desc d;
        memset(&d, 0, sizeof d);
        AHardwareBuffer_describe(s->ahb, &d);
        s->width = d.width;
        s->height = d.height;
        s->stride_px = d.stride > 0 ? d.stride : d.width;
        EGLClientBuffer cb = g->fn_gncb(s->ahb);
        const EGLint attr[] = { EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE };
        s->img = cb ? g->fn_create_img(g->dpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, cb, attr)
                    : EGL_NO_IMAGE_KHR;
        g->ahb_received++;
    }

    if (!s->ahb || s->img == EGL_NO_IMAGE_KHR) {
        if (acq_fence >= 0) close(acq_fence);
        (void)send_out_release(g->sock_fd, slot, of.frame.frame_seq, -1);
        return -1;
    }

    /* 仅在当前线程未绑定目标上下文时切换，降低高刷渲染每帧开销 */
    if (eglGetCurrentContext() != g->ctx) {
        eglMakeCurrent(g->dpy, g->surf, g->surf, g->ctx);
    }

    int crc_ok = -1;
    if (of.frame.crc32 != 0) {
        if (acq_fence >= 0) {
            struct pollfd fpfd = { .fd = acq_fence, .events = POLLIN, .revents = 0 };
            (void)poll(&fpfd, 1, 200);
            close(acq_fence);
            acq_fence = -1;
        }
        uint32_t got = ahb_crc32_rows(g->crc_table, s->ahb, s->width, s->height, s->stride_px);
        crc_ok = (got == of.frame.crc32) ? 1 : 0;
        g->crc_sampled++;
        if (crc_ok == 0) g->crc_bad++;
    } else if (acq_fence >= 0 && g->has_native_fence) {
        EGLint sa_attr[] = { EGL_SYNC_NATIVE_FENCE_FD_ANDROID, acq_fence, EGL_NONE };
        EGLSyncKHR sync = g->fn_create_sync(g->dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, sa_attr);
        if (sync != EGL_NO_SYNC_KHR) {
            /* sync 已接管 acq_fence */
            acq_fence = -1;
            g->fn_wait_sync(g->dpy, sync, 0);
            g->fn_destroy_sync(g->dpy, sync);
        } else {
            struct pollfd fpfd = { .fd = acq_fence, .events = POLLIN, .revents = 0 };
            (void)poll(&fpfd, 1, 100);
            close(acq_fence);
            acq_fence = -1;
        }
    } else if (acq_fence >= 0) {
        struct pollfd fpfd = { .fd = acq_fence, .events = POLLIN, .revents = 0 };
        (void)poll(&fpfd, 1, 100);
        close(acq_fence);
        acq_fence = -1;
    }

    glBindTexture(GL_TEXTURE_EXTERNAL_OES, g->tex);
    g->fn_tex_img(GL_TEXTURE_EXTERNAL_OES, s->img);
    draw_texture_target(g->dpy, g->surf, g->prog, GL_TEXTURE_EXTERNAL_OES, g->tex);

    int rel_fence = -1;
    if (g->has_native_fence) {
        EGLSyncKHR rsync = g->fn_create_sync(g->dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, NULL);
        if (rsync != EGL_NO_SYNC_KHR) {
            glFlush();
            rel_fence = g->fn_dup_fence(g->dpy, rsync);
            g->fn_destroy_sync(g->dpy, rsync);
        }
    }
    (void)send_out_release(g->sock_fd, slot, of.frame.frame_seq, rel_fence);
    if (rel_fence >= 0) close(rel_fence);

    uint64_t seq = of.frame.frame_seq;
    if (!(g->rec_key == g_rec_ino && seq <= g_rec_seq)) {
        g_rec_ino = g->rec_key;
        g_rec_seq = seq;
        if (g->csv) {
            fprintf(g->csv, "%llu,%llu,%llu,%d\n", (unsigned long long)seq,
                    (unsigned long long)of.frame.guest_mono_ns, (unsigned long long)mono_ns(), crc_ok);
            g->csv_unflushed++;
            if (g->csv_unflushed >= 30u || crc_ok >= 0) {
                fflush(g->csv);
                g->csv_unflushed = 0u;
            }
        }
    }
    g->last_seq = seq;
    g->frames++;
    write_backend_json_ahb(g, 0);
    return (jlong)seq;
}

JNIEXPORT jint JNICALL
Java_io_github_shtouq_phantomcore_GuestSurfaceView_nativeGetPaceTargetHz(JNIEnv *env, jclass cls, jlong h) {
    (void)env; (void)cls;
    ahb_gfx_t *g = (ahb_gfx_t *)(intptr_t)h;
    return g ? (jint)g->pace_target_hz : 0;
}

JNIEXPORT jint JNICALL
Java_io_github_shtouq_phantomcore_GuestSurfaceView_nativeGetPaceClampedHz(JNIEnv *env, jclass cls, jlong h) {
    (void)env; (void)cls;
    ahb_gfx_t *g = (ahb_gfx_t *)(intptr_t)h;
    return g ? (jint)g->pace_clamped_hz : 0;
}

JNIEXPORT jboolean JNICALL
Java_io_github_shtouq_phantomcore_GuestSurfaceView_nativeSetAhbSink(
    JNIEnv *env, jclass cls, jlong h, jint mode, jint maxBgHz, jint sessionId) {
    (void)env; (void)cls;
    ahb_gfx_t *g = (ahb_gfx_t *)(intptr_t)h;
    if (!g || g->sock_fd < 0) return JNI_FALSE;
    pc_gpu_sink_t sk = pc_gpu_normalize_sink((uint32_t)mode, (uint32_t)maxBgHz, (uint32_t)sessionId);
    if (send_out_sink(g->sock_fd, sk.mode, sk.max_bg_hz, sk.session_id) != 0) return JNI_FALSE;
    g->sink_mode = sk.mode;
    g->sink_max_bg_hz = sk.max_bg_hz;
    g->sink_switches++;
    write_backend_json_ahb(g, 1);
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_io_github_shtouq_phantomcore_GuestSurfaceView_nativeDestroyAhb(JNIEnv *env, jclass cls, jlong h) {
    (void)env; (void)cls;
    ahb_gfx_t *g = (ahb_gfx_t *)(intptr_t)h;
    if (!g) return;
    /* 销毁 Surface 前主动通知 :gpu_slot 切回离屏槽排空模式（M4-0a） */
    if (g->sock_fd >= 0) {
        (void)send_out_sink(g->sock_fd, PC_SINK_OFFSCREEN, g->sink_max_bg_hz, 0u);
        g->sink_mode = PC_SINK_OFFSCREEN;
        g->sink_switches++;
    }
    write_backend_json_ahb(g, 1);
    eglMakeCurrent(g->dpy, g->surf, g->surf, g->ctx);
    for (uint32_t i = 0; i < PC_GPU_SLOTS; i++) ahb_release_slot(g, i);
    glDeleteTextures(1, &g->tex);
    eglMakeCurrent(g->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(g->dpy, g->surf);
    eglDestroyContext(g->dpy, g->ctx);
    eglTerminate(g->dpy);
    if (g->win) ANativeWindow_release(g->win);
    if (g->sock_fd >= 0) close(g->sock_fd);
    if (g->csv) {
        fflush(g->csv);
        g->csv_unflushed = 0u;
        fclose(g->csv);
    }
    free(g);
}
