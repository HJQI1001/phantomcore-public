/* PhantomCore M2-2: :gpu_slot 无头 GLES 3.0 指令流执行器（§5.4） */
#include <android/log.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "slot_priv.h"

#define TAG "PC_GPU_GLES"

static int has_ext_token(const char *exts, const char *name) {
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

int slot_gles_init(pc_slot_gles_t *g, uint32_t w, uint32_t h) {
    memset(g, 0, sizeof *g);
    g->dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (g->dpy == EGL_NO_DISPLAY) return -1;
    EGLint maj = 0, min = 0;
    if (!eglInitialize(g->dpy, &maj, &min)) return -1;

    const EGLint cfg_attr[] = {
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_NONE
    };
    EGLint ncfg = 0;
    if (!eglChooseConfig(g->dpy, cfg_attr, &g->cfg, 1, &ncfg) || ncfg == 0) return -1;

    const EGLint pb_attr[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
    g->pbuf = eglCreatePbufferSurface(g->dpy, g->cfg, pb_attr);
    const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    g->ctx = eglCreateContext(g->dpy, g->cfg, EGL_NO_CONTEXT, ctx_attr);
    if (g->pbuf == EGL_NO_SURFACE || g->ctx == EGL_NO_CONTEXT ||
        !eglMakeCurrent(g->dpy, g->pbuf, g->pbuf, g->ctx)) {
        slot_gles_destroy(g);
        return -1;
    }

    const char *ren = (const char *)glGetString(GL_RENDERER);
    if (ren) {
        snprintf(g->renderer, sizeof g->renderer, "%s", ren);
        if (strstr(ren, "SwiftShader") || strstr(ren, "Software") || strstr(ren, "llvmpipe")) {
            g->software_renderer = 1;
            __android_log_print(ANDROID_LOG_WARN, TAG, "software renderer detected: %s", ren);
        }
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
    g->has_native_fence = has_ext_token(egl_exts, "EGL_ANDROID_native_fence_sync") &&
                          g->fn_create_sync && g->fn_destroy_sync && g->fn_dup_fence;

    if (slot_ahb_init_pool(g, w, h) != 0) {
        slot_gles_destroy(g);
        return -1;
    }
    __android_log_print(ANDROID_LOG_INFO, TAG, "initialized %ux%u renderer='%s' fence=%d",
                        w, h, g->renderer, g->has_native_fence);
    return 0;
}

void slot_gles_destroy(pc_slot_gles_t *g) {
    if (!g) return;
    if (g->dpy != EGL_NO_DISPLAY && g->ctx != EGL_NO_CONTEXT && g->pbuf != EGL_NO_SURFACE) {
        eglMakeCurrent(g->dpy, g->pbuf, g->pbuf, g->ctx);
    }
    slot_ahb_destroy_pool(g);
    if (g->dpy != EGL_NO_DISPLAY) {
        eglMakeCurrent(g->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (g->pbuf != EGL_NO_SURFACE) eglDestroySurface(g->dpy, g->pbuf);
        if (g->ctx != EGL_NO_CONTEXT) eglDestroyContext(g->dpy, g->ctx);
        eglTerminate(g->dpy);
    }
    memset(g, 0, sizeof *g);
}

/* 执行经过白名单校验的 GLES 指令批 */
int slot_gles_exec_cmds(pc_slot_gles_t *g, uint32_t slot_idx, const pc_gpu_cmd_t *cmds, uint32_t count) {
    if (!g || slot_idx >= PC_GPU_SLOTS || !cmds) return -1;
    /* 仅在当前线程未绑定目标上下文时切换，避免每帧重复 eglMakeCurrent */
    if (eglGetCurrentContext() != g->ctx && !eglMakeCurrent(g->dpy, g->pbuf, g->pbuf, g->ctx)) return -1;
    glBindFramebuffer(GL_FRAMEBUFFER, g->slots[slot_idx].fbo);
    for (uint32_t i = 0; i < count; i++) {
        const pc_gpu_cmd_t *c = &cmds[i];
        int vr = pc_gpu_validate_cmd(c);
        if (vr != 0) {
            __android_log_print(ANDROID_LOG_WARN, TAG, "rejected cmd op=%u argc=%u rc=%d", c->op, c->argc, vr);
            return -2;
        }
        switch (c->op) {
        case PC_GL_VIEWPORT:
            glViewport((GLint)c->arg[0], (GLint)c->arg[1], (GLsizei)c->arg[2], (GLsizei)c->arg[3]);
            break;
        case PC_GL_ENABLE:
            glEnable(GL_SCISSOR_TEST);
            break;
        case PC_GL_DISABLE:
            glDisable(GL_SCISSOR_TEST);
            break;
        case PC_GL_SCISSOR:
            glScissor((GLint)c->arg[0], (GLint)c->arg[1], (GLsizei)c->arg[2], (GLsizei)c->arg[3]);
            break;
        case PC_GL_CLEAR_COLOR:
            glClearColor(pc_gpu_u2f(c->arg[0]), pc_gpu_u2f(c->arg[1]),
                         pc_gpu_u2f(c->arg[2]), pc_gpu_u2f(c->arg[3]));
            break;
        case PC_GL_CLEAR:
            glClear(GL_COLOR_BUFFER_BIT);
            break;
        default:
            return -2;
        }
    }
    return 0;
}

/* 呈现当前槽位：优先导出 EGL_ANDROID_native_fence_sync，抽样帧额外计算行跨距 CRC32 */
int slot_gles_present(pc_slot_gles_t *g, uint32_t slot_idx, int sample_crc,
                      int *out_fence_fd, uint32_t *out_crc) {
    if (!g || slot_idx >= PC_GPU_SLOTS || !out_fence_fd || !out_crc) return -1;
    *out_fence_fd = -1;
    *out_crc = 0;

    if (eglGetCurrentContext() != g->ctx && !eglMakeCurrent(g->dpy, g->pbuf, g->pbuf, g->ctx)) return -1;
    glBindFramebuffer(GL_FRAMEBUFFER, g->slots[slot_idx].fbo);
    glDisable(GL_SCISSOR_TEST);

    if (sample_crc) {
        glFinish();
        uint32_t crc = 0;
        if (slot_ahb_crc32(g, slot_idx, &crc) == 0) *out_crc = crc;
    } else if (g->has_native_fence) {
        EGLSyncKHR sync = g->fn_create_sync(g->dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, NULL);
        if (sync != EGL_NO_SYNC_KHR) {
            glFlush();
            int ffd = g->fn_dup_fence(g->dpy, sync);
            g->fn_destroy_sync(g->dpy, sync);
            if (ffd >= 0) {
                *out_fence_fd = ffd;
            } else {
                glFinish();
            }
        } else {
            glFinish();
        }
    } else {
        glFinish();
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return 0;
}
