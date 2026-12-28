/* PhantomCore M2-2: 三槽 AHardwareBuffer 池管理（EGLImage FBO 导入、行跨距 CRC32 与句柄发送） */
#include <android/log.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "pc/pc_gfx.h"
#include "slot_priv.h"

#define TAG "PC_GPU_AHB"

static uint64_t slot_mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static uint32_t crc32_update(const uint32_t table[256], uint32_t c, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        c = table[(c ^ p[i]) & 0xffu] ^ (c >> 8);
    }
    return c;
}

/* 仅分配 3 个 720x1280 RGBA8 AHB 槽位（Vulkan/gfxstream 后端不依赖 EGL/FBO） */
int slot_ahb_init_pool_raw(pc_slot_gles_t *g, uint32_t w, uint32_t h) {
    if (!g) return -1;
    g->dpy = EGL_NO_DISPLAY;
    pc_crc32_init(g->crc_table);
    g->width = w;
    g->height = h;

    for (uint32_t i = 0; i < PC_GPU_SLOTS; i++) {
        pc_ahb_slot_t *s = &g->slots[i];
        s->img = EGL_NO_IMAGE_KHR;
        s->tex = 0;
        s->fbo = 0;
        s->release_fence = -1;
        s->width = w;
        s->height = h;

        AHardwareBuffer_Desc desc;
        memset(&desc, 0, sizeof desc);
        desc.width = w;
        desc.height = h;
        desc.layers = 1;
        desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
        uint64_t base_usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                              AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT;
        desc.usage = base_usage | AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN;
        s->cpu_read_usage = AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN;

        int rc = AHardwareBuffer_allocate(&desc, &s->ahb);
        if (rc != 0 || !s->ahb) {
            desc.usage = base_usage | AHARDWAREBUFFER_USAGE_CPU_READ_RARELY;
            s->cpu_read_usage = AHARDWAREBUFFER_USAGE_CPU_READ_RARELY;
            rc = AHardwareBuffer_allocate(&desc, &s->ahb);
        }
        if (rc != 0 || !s->ahb) {
            __android_log_print(ANDROID_LOG_ERROR, TAG, "raw slot %u AHB allocate failed: %d", i, rc);
            slot_ahb_destroy_pool(g);
            return -1;
        }
        AHardwareBuffer_Desc actual;
        memset(&actual, 0, sizeof actual);
        AHardwareBuffer_describe(s->ahb, &actual);
        s->stride_px = actual.stride > 0 ? actual.stride : w;
    }
    return 0;
}

/* 分配 3 个 720x1280 RGBA8 AHB 并绑定为 GL 纹理 + FBO 颜色附件 */
int slot_ahb_init_pool(pc_slot_gles_t *g, uint32_t w, uint32_t h) {
    if (!g || !g->fn_gncb || !g->fn_create_img || !g->fn_tex_img) return -1;
    pc_crc32_init(g->crc_table);
    g->width = w;
    g->height = h;

    for (uint32_t i = 0; i < PC_GPU_SLOTS; i++) {
        pc_ahb_slot_t *s = &g->slots[i];
        s->release_fence = -1;
        s->width = w;
        s->height = h;

        AHardwareBuffer_Desc desc;
        memset(&desc, 0, sizeof desc);
        desc.width = w;
        desc.height = h;
        desc.layers = 1;
        desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
        /* 优先请求 CPU_READ_OFTEN（缓存映射），避免抽样 CRC32 读无缓存内存引发卡顿；失败时退回 RARELY */
        uint64_t base_usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                              AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT;
        desc.usage = base_usage | AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN;
        s->cpu_read_usage = AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN;

        int rc = AHardwareBuffer_allocate(&desc, &s->ahb);
        if (rc != 0 || !s->ahb) {
            desc.usage = base_usage | AHARDWAREBUFFER_USAGE_CPU_READ_RARELY;
            s->cpu_read_usage = AHARDWAREBUFFER_USAGE_CPU_READ_RARELY;
            rc = AHardwareBuffer_allocate(&desc, &s->ahb);
        }
        if (rc != 0 || !s->ahb) {
            __android_log_print(ANDROID_LOG_ERROR, TAG, "slot %u AHB allocate failed: %d", i, rc);
            slot_ahb_destroy_pool(g);
            return -1;
        }
        AHardwareBuffer_Desc actual;
        memset(&actual, 0, sizeof actual);
        AHardwareBuffer_describe(s->ahb, &actual);
        s->stride_px = actual.stride > 0 ? actual.stride : w;

        EGLClientBuffer cbuf = g->fn_gncb(s->ahb);
        if (!cbuf) {
            __android_log_print(ANDROID_LOG_ERROR, TAG, "slot %u eglGetNativeClientBufferANDROID failed", i);
            slot_ahb_destroy_pool(g);
            return -1;
        }
        const EGLint attr[] = { EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE };
        s->img = g->fn_create_img(g->dpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, cbuf, attr);
        if (s->img == EGL_NO_IMAGE_KHR) {
            __android_log_print(ANDROID_LOG_ERROR, TAG, "slot %u eglCreateImageKHR failed: 0x%x", i, eglGetError());
            slot_ahb_destroy_pool(g);
            return -1;
        }

        glGenTextures(1, &s->tex);
        glBindTexture(GL_TEXTURE_2D, s->tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        g->fn_tex_img(GL_TEXTURE_2D, s->img);

        glGenFramebuffers(1, &s->fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, s->fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s->tex, 0);
        GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        if (st != GL_FRAMEBUFFER_COMPLETE) {
            __android_log_print(ANDROID_LOG_ERROR, TAG, "slot %u FBO incomplete: 0x%x", i, st);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            slot_ahb_destroy_pool(g);
            return -1;
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    return 0;
}

void slot_ahb_destroy_pool(pc_slot_gles_t *g) {
    if (!g) return;
    for (uint32_t i = 0; i < PC_GPU_SLOTS; i++) {
        pc_ahb_slot_t *s = &g->slots[i];
        if (s->release_fence >= 0) {
            close(s->release_fence);
            s->release_fence = -1;
        }
        if (s->fbo) { glDeleteFramebuffers(1, &s->fbo); s->fbo = 0; }
        if (s->tex) { glDeleteTextures(1, &s->tex); s->tex = 0; }
        if (s->img != EGL_NO_IMAGE_KHR && g->fn_destroy_img && g->dpy != EGL_NO_DISPLAY) {
            g->fn_destroy_img(g->dpy, s->img);
            s->img = EGL_NO_IMAGE_KHR;
        }
        if (s->ahb) {
            AHardwareBuffer_release(s->ahb);
            s->ahb = NULL;
        }
        s->in_flight = 0;
        s->sent_to_out = 0;
    }
}

int slot_ahb_inflight_count(const pc_slot_gles_t *g) {
    int n = 0;
    for (uint32_t i = 0; i < PC_GPU_SLOTS; i++) {
        if (g->slots[i].in_flight) n++;
    }
    return n;
}

/* 轮转优先挑选已就绪空闲槽；GLES 路径用 eglWaitSyncKHR 交由 GPU 等待 release fence，失败或 VK 回落有界 poll */
int slot_ahb_acquire_free(pc_slot_gles_t *g, uint32_t *out_slot,
                          int use_gpu_fence_wait, uint64_t *out_fence_wait_us) {
    if (!g || !out_slot) return -1;
    if (out_fence_wait_us) *out_fence_wait_us = 0;
    if (slot_ahb_inflight_count(g) >= (int)PC_GPU_MAX_INFLIGHT) return -1;

    uint32_t start = g->next_slot % PC_GPU_SLOTS;
    uint32_t chosen = PC_GPU_SLOTS;
    for (uint32_t step = 0; step < PC_GPU_SLOTS; step++) {
        uint32_t idx = (start + step) % PC_GPU_SLOTS;
        pc_ahb_slot_t *s = &g->slots[idx];
        if (s->in_flight) continue;
        if (s->release_fence < 0) {
            chosen = idx;
            break;
        }
        struct pollfd pfd = { .fd = s->release_fence, .events = POLLIN, .revents = 0 };
        int pr = poll(&pfd, 1, 0);
        if (pr > 0 || (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) {
            close(s->release_fence);
            s->release_fence = -1;
            chosen = idx;
            break;
        }
    }

    if (chosen >= PC_GPU_SLOTS) {
        for (uint32_t step = 0; step < PC_GPU_SLOTS; step++) {
            uint32_t idx = (start + step) % PC_GPU_SLOTS;
            if (!g->slots[idx].in_flight) {
                chosen = idx;
                break;
            }
        }
    }
    if (chosen >= PC_GPU_SLOTS) return -1;

    pc_ahb_slot_t *s = &g->slots[chosen];
    if (s->release_fence >= 0) {
        uint64_t t0 = slot_mono_ns();
        int waited_gpu = 0;
        if (use_gpu_fence_wait && g->has_native_fence && g->fn_wait_sync &&
            g->dpy != EGL_NO_DISPLAY && g->ctx != EGL_NO_CONTEXT && g->pbuf != EGL_NO_SURFACE) {
            if (eglGetCurrentContext() == g->ctx || eglMakeCurrent(g->dpy, g->pbuf, g->pbuf, g->ctx)) {
                EGLint sa_attr[] = { EGL_SYNC_NATIVE_FENCE_FD_ANDROID, s->release_fence, EGL_NONE };
                EGLSyncKHR sync = g->fn_create_sync(g->dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, sa_attr);
                if (sync != EGL_NO_SYNC_KHR) {
                    /* sync 已接管 fd 所有权，立即置 -1 防止重复 close */
                    s->release_fence = -1;
                    g->fn_wait_sync(g->dpy, sync, 0);
                    g->fn_destroy_sync(g->dpy, sync);
                    waited_gpu = 1;
                }
            }
        }
        if (!waited_gpu && s->release_fence >= 0) {
            struct pollfd pfd = { .fd = s->release_fence, .events = POLLIN, .revents = 0 };
            (void)poll(&pfd, 1, 16);
            close(s->release_fence);
            s->release_fence = -1;
        }
        if (out_fence_wait_us) {
            *out_fence_wait_us = (slot_mono_ns() - t0) / 1000ull;
        }
    }

    g->next_slot = (chosen + 1u) % PC_GPU_SLOTS;
    *out_slot = chosen;
    return 0;
}

void slot_ahb_reset_sent(pc_slot_gles_t *g) {
    for (uint32_t i = 0; i < PC_GPU_SLOTS; i++) g->slots[i].sent_to_out = 0;
}

void slot_ahb_reset_inflight(pc_slot_gles_t *g) {
    for (uint32_t i = 0; i < PC_GPU_SLOTS; i++) {
        g->slots[i].in_flight = 0;
        g->slots[i].sent_to_out = 0;
        if (g->slots[i].release_fence >= 0) {
            close(g->slots[i].release_fence);
            g->slots[i].release_fence = -1;
        }
    }
}

/* 按行跨距锁定 AHB 计算 CRC32：先按行 memcpy 进缓存缓冲再查表计算（仅抽样帧诊断用） */
int slot_ahb_crc32(pc_slot_gles_t *g, uint32_t idx, uint32_t *out_crc) {
    if (!g || idx >= PC_GPU_SLOTS || !out_crc) return -1;
    pc_ahb_slot_t *s = &g->slots[idx];
    if (!s->ahb) return -1;
    void *vaddr = NULL;
    uint64_t usage = s->cpu_read_usage ? s->cpu_read_usage : AHARDWAREBUFFER_USAGE_CPU_READ_RARELY;
    int rc = AHardwareBuffer_lock(s->ahb, usage, -1, NULL, &vaddr);
    if ((rc != 0 || !vaddr) && usage != AHARDWAREBUFFER_USAGE_CPU_READ_RARELY) {
        rc = AHardwareBuffer_lock(s->ahb, AHARDWAREBUFFER_USAGE_CPU_READ_RARELY, -1, NULL, &vaddr);
    }
    if (rc != 0 || !vaddr) return -1;
    const uint8_t *base = (const uint8_t *)vaddr;
    size_t row_bytes = (size_t)s->stride_px * 4u;
    size_t valid_bytes = (size_t)s->width * 4u;
    uint8_t stack_row[8192];
    uint8_t *row_buf = valid_bytes <= sizeof stack_row ? stack_row : malloc(valid_bytes);
    if (!row_buf) {
        AHardwareBuffer_unlock(s->ahb, NULL);
        return -1;
    }
    uint32_t c = 0xffffffffu;
    for (uint32_t y = 0; y < s->height; y++) {
        memcpy(row_buf, base + (size_t)y * row_bytes, valid_bytes);
        c = crc32_update(g->crc_table, c, row_buf, valid_bytes);
    }
    if (row_buf != stack_row) free(row_buf);
    AHardwareBuffer_unlock(s->ahb, NULL);
    *out_crc = ~c;
    return 0;
}

int slot_ahb_send_handle(pc_slot_gles_t *g, uint32_t idx, int sock_fd) {
    if (!g || idx >= PC_GPU_SLOTS || sock_fd < 0) return -1;
    AHardwareBuffer *ahb = g->slots[idx].ahb;
    if (!ahb) return -1;
    return AHardwareBuffer_sendHandleToUnixSocket(ahb, sock_fd);
}
