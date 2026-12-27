/* PhantomCore M2-2 / M3-0a: :gpu_probe 隔离进程统一能力探测库（libphantom_gpuprobe.so）
 * 主进程不直接初始化 Vulkan/EGL 或系统调用探测，由本库在独立进程完成真实校验。 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <jni.h>
#include <android/hardware_buffer.h>
#include <android/log.h>
#include <asm/unistd.h>
#include <dlfcn.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <signal.h>
#include <stddef.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/system_properties.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "pc_common.h"
#include "pc/pc_probe.h"
#include "pc/pc_shm.h"

#ifndef __NR_pidfd_open
#define __NR_pidfd_open 434
#endif

#define PROBE_TAG "PC_GPUPROBE"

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

/* 将驱动字符串转义为安全的 JSON 内容 */
static void json_escape(const char *src, char *dst, size_t cap) {
    if (!cap) return;
    size_t o = 0;
    if (!src) src = "";
    for (size_t i = 0; src[i] != '\0' && o + 2 < cap; i++) {
        unsigned char ch = (unsigned char)src[i];
        if (ch == '"' || ch == '\\') {
            if (o + 3 >= cap) break;
            dst[o++] = '\\';
            dst[o++] = (char)ch;
        } else if (ch >= 0x20 && ch < 0x7f) {
            dst[o++] = (char)ch;
        } else {
            dst[o++] = ' ';
        }
    }
    dst[o] = '\0';
}

/* 调用驱动前先落盘当前阶段，崩溃后主进程可准确定位 */
static void write_stage_file(const char *diag_dir, const char *stage) {
    if (!diag_dir || !stage) return;
    char path[512];
    int n = snprintf(path, sizeof path, "%s/gpu_probe_stage.txt", diag_dir);
    if (n <= 0 || (size_t)n >= sizeof path) return;
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return;
    char buf[64];
    int bl = snprintf(buf, sizeof buf, "stage=%s\n", stage);
    if (bl > 0) {
        (void)write(fd, buf, (size_t)bl);
        (void)fsync(fd);
    }
    close(fd);
}

static int ext_list_has(const VkExtensionProperties *exts, uint32_t count, const char *name) {
    for (uint32_t i = 0; i < count; i++) {
        if (strcmp(exts[i].extensionName, name) == 0) return 1;
    }
    return 0;
}

static int str_has_token(const char *haystack, const char *needle) {
    if (!haystack || !needle) return 0;
    size_t nl = strlen(needle);
    const char *p = haystack;
    while ((p = strstr(p, needle)) != NULL) {
        int left_ok = (p == haystack || p[-1] == ' ');
        int right_ok = (p[nl] == '\0' || p[nl] == ' ');
        if (left_ok && right_ok) return 1;
        p += nl;
    }
    return 0;
}

/* 实际分配 64x64 RGBA8 AHardwareBuffer 并尝试导入为 VkImage */
static int probe_vk_ahb_import(PFN_vkGetDeviceProcAddr gda, PFN_vkGetInstanceProcAddr gipa,
                               VkInstance inst, VkPhysicalDevice pd, VkDevice dev, char *err, size_t err_cap) {
    (void)inst;
    PFN_vkGetAndroidHardwareBufferPropertiesANDROID fnProps =
        (PFN_vkGetAndroidHardwareBufferPropertiesANDROID)(void *)gda(dev, "vkGetAndroidHardwareBufferPropertiesANDROID");
    PFN_vkCreateImage fnCreateImage = (PFN_vkCreateImage)(void *)gda(dev, "vkCreateImage");
    PFN_vkDestroyImage fnDestroyImage = (PFN_vkDestroyImage)(void *)gda(dev, "vkDestroyImage");
    PFN_vkAllocateMemory fnAlloc = (PFN_vkAllocateMemory)(void *)gda(dev, "vkAllocateMemory");
    PFN_vkFreeMemory fnFree = (PFN_vkFreeMemory)(void *)gda(dev, "vkFreeMemory");
    PFN_vkBindImageMemory fnBind = (PFN_vkBindImageMemory)(void *)gda(dev, "vkBindImageMemory");
    PFN_vkGetPhysicalDeviceMemoryProperties fnMemProps =
        (PFN_vkGetPhysicalDeviceMemoryProperties)(void *)gipa(inst, "vkGetPhysicalDeviceMemoryProperties");

    if (!fnProps || !fnCreateImage || !fnDestroyImage || !fnAlloc || !fnFree || !fnBind || !fnMemProps) {
        snprintf(err, err_cap, "missing_vk_ahb_symbols");
        return 0;
    }

    AHardwareBuffer_Desc desc;
    memset(&desc, 0, sizeof desc);
    desc.width = 64;
    desc.height = 64;
    desc.layers = 1;
    desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
    desc.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT;
    AHardwareBuffer *ahb = NULL;
    if (AHardwareBuffer_allocate(&desc, &ahb) != 0 || !ahb) {
        snprintf(err, err_cap, "ahb_alloc_failed");
        return 0;
    }

    int ok = 0;
    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;

    VkAndroidHardwareBufferFormatPropertiesANDROID fmtProps;
    memset(&fmtProps, 0, sizeof fmtProps);
    fmtProps.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID;

    VkAndroidHardwareBufferPropertiesANDROID ahbProps;
    memset(&ahbProps, 0, sizeof ahbProps);
    ahbProps.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID;
    ahbProps.pNext = &fmtProps;

    VkResult vr = fnProps(dev, ahb, &ahbProps);
    if (vr != VK_SUCCESS) {
        snprintf(err, err_cap, "vk_get_ahb_props_err_%d", (int)vr);
        goto out;
    }

    VkExternalMemoryImageCreateInfo extInfo;
    memset(&extInfo, 0, sizeof extInfo);
    extInfo.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
    extInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;

    VkImageCreateInfo imgInfo;
    memset(&imgInfo, 0, sizeof imgInfo);
    imgInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imgInfo.pNext = &extInfo;
    imgInfo.imageType = VK_IMAGE_TYPE_2D;
    imgInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
    imgInfo.extent.width = 64;
    imgInfo.extent.height = 64;
    imgInfo.extent.depth = 1;
    imgInfo.mipLevels = 1;
    imgInfo.arrayLayers = 1;
    imgInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imgInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imgInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    imgInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imgInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    vr = fnCreateImage(dev, &imgInfo, NULL, &img);
    if (vr != VK_SUCCESS || img == VK_NULL_HANDLE) {
        snprintf(err, err_cap, "vk_create_ahb_image_err_%d", (int)vr);
        goto out;
    }

    VkPhysicalDeviceMemoryProperties mp;
    fnMemProps(pd, &mp);
    uint32_t memType = UINT32_MAX;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
        if (ahbProps.memoryTypeBits & (1u << i)) {
            memType = i;
            break;
        }
    }
    if (memType == UINT32_MAX) {
        snprintf(err, err_cap, "no_compatible_memtype");
        goto out;
    }

    VkMemoryDedicatedAllocateInfo ded;
    memset(&ded, 0, sizeof ded);
    ded.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    ded.image = img;

    VkImportAndroidHardwareBufferInfoANDROID imp;
    memset(&imp, 0, sizeof imp);
    imp.sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID;
    imp.pNext = &ded;
    imp.buffer = ahb;

    VkMemoryAllocateInfo mai;
    memset(&mai, 0, sizeof mai);
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.pNext = &imp;
    mai.allocationSize = ahbProps.allocationSize;
    mai.memoryTypeIndex = memType;

    vr = fnAlloc(dev, &mai, NULL, &mem);
    if (vr != VK_SUCCESS || mem == VK_NULL_HANDLE) {
        snprintf(err, err_cap, "vk_import_ahb_alloc_err_%d", (int)vr);
        goto out;
    }

    vr = fnBind(dev, img, mem, 0);
    if (vr != VK_SUCCESS) {
        snprintf(err, err_cap, "vk_bind_ahb_image_err_%d", (int)vr);
        goto out;
    }
    ok = 1;
    err[0] = '\0';

out:
    if (img != VK_NULL_HANDLE) fnDestroyImage(dev, img, NULL);
    if (mem != VK_NULL_HANDLE) fnFree(dev, mem, NULL);
    AHardwareBuffer_release(ahb);
    return ok;
}

static void probe_vulkan_json(char *out, size_t out_cap) {
    int ok = 0, ext_ahb = 0, ext_tl = 0, ext_dyn = 0, ext_semfd = 0, ahb_ok = 0;
    uint32_t api_ver = 0, drv_ver = 0;
    char dev_name_esc[256] = "";
    char err[128] = "";

    void *lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        snprintf(err, sizeof err, "dlopen_libvulkan_failed");
        goto emit;
    }
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)(void *)dlsym(lib, "vkGetInstanceProcAddr");
    if (!gipa) {
        snprintf(err, sizeof err, "missing_vkGetInstanceProcAddr");
        dlclose(lib);
        goto emit;
    }
    PFN_vkCreateInstance fnCreateInst = (PFN_vkCreateInstance)(void *)gipa(NULL, "vkCreateInstance");
    if (!fnCreateInst) {
        snprintf(err, sizeof err, "missing_vkCreateInstance");
        dlclose(lib);
        goto emit;
    }

    VkApplicationInfo app;
    memset(&app, 0, sizeof app);
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "PhantomCoreProbe";
    app.apiVersion = VK_API_VERSION_1_1;

    VkInstanceCreateInfo ici;
    memset(&ici, 0, sizeof ici);
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;

    VkInstance inst = VK_NULL_HANDLE;
    VkResult vr = fnCreateInst(&ici, NULL, &inst);
    if (vr != VK_SUCCESS || inst == VK_NULL_HANDLE) {
        snprintf(err, sizeof err, "vkCreateInstance_err_%d", (int)vr);
        dlclose(lib);
        goto emit;
    }

    PFN_vkDestroyInstance fnDestroyInst = (PFN_vkDestroyInstance)(void *)gipa(inst, "vkDestroyInstance");
    PFN_vkEnumeratePhysicalDevices fnEnumPd = (PFN_vkEnumeratePhysicalDevices)(void *)gipa(inst, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties fnPdProps = (PFN_vkGetPhysicalDeviceProperties)(void *)gipa(inst, "vkGetPhysicalDeviceProperties");
    PFN_vkEnumerateDeviceExtensionProperties fnEnumDevExt = (PFN_vkEnumerateDeviceExtensionProperties)(void *)gipa(inst, "vkEnumerateDeviceExtensionProperties");
    PFN_vkGetPhysicalDeviceQueueFamilyProperties fnQProps = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)(void *)gipa(inst, "vkGetPhysicalDeviceQueueFamilyProperties");
    PFN_vkCreateDevice fnCreateDev = (PFN_vkCreateDevice)(void *)gipa(inst, "vkCreateDevice");
    PFN_vkGetDeviceProcAddr gda = (PFN_vkGetDeviceProcAddr)(void *)gipa(inst, "vkGetDeviceProcAddr");

    if (!fnEnumPd || !fnPdProps || !fnEnumDevExt || !fnQProps || !fnCreateDev || !gda) {
        snprintf(err, sizeof err, "missing_vk_instance_symbols");
        if (fnDestroyInst) fnDestroyInst(inst, NULL);
        dlclose(lib);
        goto emit;
    }

    uint32_t pd_count = 0;
    vr = fnEnumPd(inst, &pd_count, NULL);
    if (vr != VK_SUCCESS || pd_count == 0) {
        snprintf(err, sizeof err, "no_vulkan_device");
        if (fnDestroyInst) fnDestroyInst(inst, NULL);
        dlclose(lib);
        goto emit;
    }
    VkPhysicalDevice pds[8];
    if (pd_count > 8) pd_count = 8;
    vr = fnEnumPd(inst, &pd_count, pds);
    if (vr != VK_SUCCESS || pd_count == 0) {
        snprintf(err, sizeof err, "enum_pd_failed");
        if (fnDestroyInst) fnDestroyInst(inst, NULL);
        dlclose(lib);
        goto emit;
    }

    VkPhysicalDevice pd = pds[0];
    VkPhysicalDeviceProperties props;
    memset(&props, 0, sizeof props);
    fnPdProps(pd, &props);
    api_ver = props.apiVersion;
    drv_ver = props.driverVersion;
    json_escape(props.deviceName, dev_name_esc, sizeof dev_name_esc);
    ok = 1;

    uint32_t ext_count = 0;
    (void)fnEnumDevExt(pd, NULL, &ext_count, NULL);
    if (ext_count > 0 && ext_count < 2048u) {
        VkExtensionProperties *exts = calloc(ext_count, sizeof *exts);
        if (exts) {
            if (fnEnumDevExt(pd, NULL, &ext_count, exts) == VK_SUCCESS) {
                ext_ahb = ext_list_has(exts, ext_count, "VK_ANDROID_external_memory_android_hardware_buffer");
                ext_tl = ext_list_has(exts, ext_count, "VK_KHR_timeline_semaphore");
                ext_dyn = ext_list_has(exts, ext_count, "VK_KHR_dynamic_rendering");
                ext_semfd = ext_list_has(exts, ext_count, "VK_KHR_external_semaphore_fd");
            }
            free(exts);
        }
    }

    if (ext_ahb) {
        uint32_t qcount = 0;
        fnQProps(pd, &qcount, NULL);
        uint32_t qidx = 0;
        if (qcount > 0 && qcount < 32u) {
            VkQueueFamilyProperties qps[32];
            fnQProps(pd, &qcount, qps);
            for (uint32_t i = 0; i < qcount; i++) {
                if (qps[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { qidx = i; break; }
            }
        }
        float prio = 1.0f;
        VkDeviceQueueCreateInfo qci;
        memset(&qci, 0, sizeof qci);
        qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qci.queueFamilyIndex = qidx;
        qci.queueCount = 1;
        qci.pQueuePriorities = &prio;

        const char *dev_exts[4];
        uint32_t n_ext = 0;
        dev_exts[n_ext++] = "VK_ANDROID_external_memory_android_hardware_buffer";
        if (ext_semfd) dev_exts[n_ext++] = "VK_KHR_external_semaphore_fd";

        VkDeviceCreateInfo dci;
        memset(&dci, 0, sizeof dci);
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        dci.enabledExtensionCount = n_ext;
        dci.ppEnabledExtensionNames = dev_exts;

        VkDevice dev = VK_NULL_HANDLE;
        vr = fnCreateDev(pd, &dci, NULL, &dev);
        if (vr == VK_SUCCESS && dev != VK_NULL_HANDLE) {
            PFN_vkDestroyDevice fnDestroyDev = (PFN_vkDestroyDevice)(void *)gda(dev, "vkDestroyDevice");
            ahb_ok = probe_vk_ahb_import(gda, gipa, inst, pd, dev, err, sizeof err);
            if (fnDestroyDev) fnDestroyDev(dev, NULL);
        } else {
            snprintf(err, sizeof err, "vkCreateDevice_err_%d", (int)vr);
        }
    } else {
        snprintf(err, sizeof err, "missing_vk_ahb_ext");
    }

    if (fnDestroyInst) fnDestroyInst(inst, NULL);
    dlclose(lib);

emit:
    snprintf(out, out_cap,
             "{\"vk_ok\":%s,\"vk_api_version\":\"%u.%u.%u\",\"vk_driver_version\":%u,"
             "\"vk_device\":\"%s\",\"vk_ext_ahb\":%s,\"vk_ext_timeline_semaphore\":%s,"
             "\"vk_ext_dynamic_rendering\":%s,\"vk_ext_external_semaphore_fd\":%s,"
             "\"vk_ahb_import_ok\":%s,\"vk_error\":\"%s\"}",
             ok ? "true" : "false",
             VK_API_VERSION_MAJOR(api_ver), VK_API_VERSION_MINOR(api_ver), VK_API_VERSION_PATCH(api_ver),
             drv_ver, dev_name_esc,
             ext_ahb ? "true" : "false",
             ext_tl ? "true" : "false",
             ext_dyn ? "true" : "false",
             ext_semfd ? "true" : "false",
             ahb_ok ? "true" : "false",
             err);
}

static void probe_gles_json(char *out, size_t out_cap) {
    int ok = 0, gles_major = 0, gles_minor = 0;
    int egl_gnb = 0, egl_inb = 0, gl_oes = 0, egl_fence = 0, ahb_ok = 0;
    int sw_renderer = 0;
    char renderer_esc[256] = "";
    char gles_ver_esc[128] = "";
    char err[128] = "";

    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (dpy == EGL_NO_DISPLAY) {
        snprintf(err, sizeof err, "egl_no_display");
        goto emit;
    }
    EGLint emaj = 0, emin = 0;
    if (!eglInitialize(dpy, &emaj, &emin)) {
        snprintf(err, sizeof err, "egl_init_failed");
        goto emit;
    }

    const EGLint cfg_attr[] = {
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_NONE
    };
    EGLConfig cfg = NULL;
    EGLint ncfg = 0;
    if (!eglChooseConfig(dpy, cfg_attr, &cfg, 1, &ncfg) || ncfg == 0) {
        snprintf(err, sizeof err, "egl_no_es3_config");
        eglTerminate(dpy);
        goto emit;
    }
    const EGLint pb_attr[] = { EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE };
    EGLSurface surf = eglCreatePbufferSurface(dpy, cfg, pb_attr);
    const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
    if (surf == EGL_NO_SURFACE || ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, surf, surf, ctx)) {
        snprintf(err, sizeof err, "egl_ctx_failed");
        if (surf != EGL_NO_SURFACE) eglDestroySurface(dpy, surf);
        if (ctx != EGL_NO_CONTEXT) eglDestroyContext(dpy, ctx);
        eglTerminate(dpy);
        goto emit;
    }

    const char *egl_exts = eglQueryString(dpy, EGL_EXTENSIONS);
    const char *gl_exts = (const char *)glGetString(GL_EXTENSIONS);
    const char *gl_ver = (const char *)glGetString(GL_VERSION);
    const char *gl_ren = (const char *)glGetString(GL_RENDERER);
    json_escape(gl_ver, gles_ver_esc, sizeof gles_ver_esc);
    json_escape(gl_ren, renderer_esc, sizeof renderer_esc);
    if (gl_ren && (strstr(gl_ren, "SwiftShader") || strstr(gl_ren, "Software") || strstr(gl_ren, "llvmpipe"))) {
        sw_renderer = 1;
    }
    glGetIntegerv(GL_MAJOR_VERSION, &gles_major);
    glGetIntegerv(GL_MINOR_VERSION, &gles_minor);
    ok = 1;

    egl_gnb = str_has_token(egl_exts, "EGL_ANDROID_get_native_client_buffer");
    egl_inb = str_has_token(egl_exts, "EGL_ANDROID_image_native_buffer");
    gl_oes = str_has_token(gl_exts, "GL_OES_EGL_image");
    egl_fence = str_has_token(egl_exts, "EGL_ANDROID_native_fence_sync");

    if (egl_gnb && egl_inb && gl_oes) {
        PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC fnGncb =
            (PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC)(void *)eglGetProcAddress("eglGetNativeClientBufferANDROID");
        PFNEGLCREATEIMAGEKHRPROC fnCreateImg =
            (PFNEGLCREATEIMAGEKHRPROC)(void *)eglGetProcAddress("eglCreateImageKHR");
        PFNEGLDESTROYIMAGEKHRPROC fnDestroyImg =
            (PFNEGLDESTROYIMAGEKHRPROC)(void *)eglGetProcAddress("eglDestroyImageKHR");
        PFNGLEGLIMAGETARGETTEXTURE2DOESPROC fnTexImg =
            (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)(void *)eglGetProcAddress("glEGLImageTargetTexture2DOES");

        if (fnGncb && fnCreateImg && fnDestroyImg && fnTexImg) {
            AHardwareBuffer_Desc desc;
            memset(&desc, 0, sizeof desc);
            desc.width = 64;
            desc.height = 64;
            desc.layers = 1;
            desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
            desc.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT |
                         AHARDWAREBUFFER_USAGE_CPU_READ_RARELY;
            AHardwareBuffer *ahb = NULL;
            if (AHardwareBuffer_allocate(&desc, &ahb) == 0 && ahb) {
                EGLClientBuffer cbuf = fnGncb(ahb);
                const EGLint img_attr[] = { EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE };
                EGLImageKHR img = cbuf ? fnCreateImg(dpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, cbuf, img_attr)
                                       : EGL_NO_IMAGE_KHR;
                if (img != EGL_NO_IMAGE_KHR) {
                    GLuint tex = 0, fbo = 0;
                    glGenTextures(1, &tex);
                    glBindTexture(GL_TEXTURE_2D, tex);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                    fnTexImg(GL_TEXTURE_2D, img);
                    glGenFramebuffers(1, &fbo);
                    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
                    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
                    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
                        glViewport(0, 0, 64, 64);
                        glClearColor(0.2f, 0.4f, 0.6f, 1.0f);
                        glClear(GL_COLOR_BUFFER_BIT);
                        glFinish();
                        unsigned char px[4] = {0, 0, 0, 0};
                        glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
                        if (px[3] >= 200 && px[1] > px[0] && px[2] > px[1]) {
                            ahb_ok = 1;
                        } else {
                            snprintf(err, sizeof err, "gles_readback_mismatch_%u_%u_%u_%u",
                                     px[0], px[1], px[2], px[3]);
                        }
                    } else {
                        snprintf(err, sizeof err, "gles_fbo_incomplete");
                    }
                    glBindFramebuffer(GL_FRAMEBUFFER, 0);
                    glDeleteFramebuffers(1, &fbo);
                    glDeleteTextures(1, &tex);
                    fnDestroyImg(dpy, img);
                } else {
                    snprintf(err, sizeof err, "egl_create_image_failed");
                }
                AHardwareBuffer_release(ahb);
            } else {
                snprintf(err, sizeof err, "gles_ahb_alloc_failed");
            }
        } else {
            snprintf(err, sizeof err, "missing_egl_ahb_symbols");
        }
    } else {
        snprintf(err, sizeof err, "missing_gles_ahb_exts");
    }

    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, surf);
    eglDestroyContext(dpy, ctx);
    eglTerminate(dpy);

emit:
    snprintf(out, out_cap,
             "{\"gles_ok\":%s,\"gles_major\":%d,\"gles_minor\":%d,\"gles_version\":\"%s\","
             "\"gles_renderer\":\"%s\",\"software_renderer\":%s,"
             "\"egl_ext_get_native_client_buffer\":%s,\"egl_ext_image_native_buffer\":%s,"
             "\"gl_ext_oes_egl_image\":%s,\"egl_ext_native_fence_sync\":%s,"
             "\"gles_ahb_import_ok\":%s,\"gles_error\":\"%s\"}",
             ok ? "true" : "false", gles_major, gles_minor, gles_ver_esc,
             renderer_esc, sw_renderer ? "true" : "false",
             egl_gnb ? "true" : "false",
             egl_inb ? "true" : "false",
             gl_oes ? "true" : "false",
             egl_fence ? "true" : "false",
             ahb_ok ? "true" : "false",
             err);
}

/* 嵌套 Seccomp 子进程 SIGSYS 处理：仅调用异步信号安全的 _exit */
static void pc_probe_sigsys_handler(int sig) {
    (void)sig;
    _exit(42);
}

/* 从 /proc/meminfo 解析 MemTotal 与 SwapTotal（单位转为字节） */
static void read_meminfo_bytes(uint64_t *total_ram, uint64_t *total_swap) {
    *total_ram = 0u;
    *total_swap = 0u;
    FILE *fp = fopen("/proc/meminfo", "r");
    if (!fp) return;
    char line[256];
    while (fgets(line, sizeof line, fp)) {
        unsigned long long kb = 0ULL;
        if (sscanf(line, "MemTotal: %llu kB", &kb) == 1) {
            *total_ram = (uint64_t)kb * 1024ULL;
        } else if (sscanf(line, "SwapTotal: %llu kB", &kb) == 1) {
            *total_swap = (uint64_t)kb * 1024ULL;
        }
    }
    fclose(fp);
}

/* 计算单调时钟毫秒差 */
static double mono_diff_ms(const struct timespec *a, const struct timespec *b) {
    double s = (double)(b->tv_sec - a->tv_sec);
    double ns = (double)(b->tv_nsec - a->tv_nsec);
    return s * 1000.0 + ns / 1000000.0;
}

/* 在独立 fork 子进程中探测单个系统调用的嵌套 Seccomp-BPF 四态行为 */
static uint32_t probe_nested_seccomp_one(long target_nr,
                                         long a0, long a1, long a2,
                                         long a3, long a4, long a5) {
    pid_t pid = fork();
    if (pid < 0) return PC_SC_PROBE_EPERM;
    if (pid == 0) {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = pc_probe_sigsys_handler;
        if (sigaction(SIGSYS, &sa, NULL) != 0) _exit(41);

        if (prctl(PR_SET_NO_NEW_PRIVS, 1L, 0L, 0L, 0L) != 0) {
            _exit(errno == EPERM ? 43 : 41);
        }

        struct sock_filter filter[] = {
            BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, nr)),
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)target_nr, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        };
        struct sock_fprog prog = {
            .len = (unsigned short)(sizeof(filter) / sizeof(filter[0])),
            .filter = filter,
        };
        if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog, 0L, 0L) != 0) {
            _exit(errno == EPERM ? 43 : 41);
        }

        errno = 0;
        long rc = syscall(target_nr, a0, a1, a2, a3, a4, a5);
        if (rc < 0 && errno == EPERM) _exit(43);
        _exit(40);
    }

    int st = 0;
    int waited = 0;
    for (int i = 0; i < 40; i++) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) {
            waited = 1;
            break;
        }
        if (r < 0 && errno != EINTR) break;
        struct timespec ts = { 0, 1000000L }; /* 1ms 轮询，上限 40ms */
        nanosleep(&ts, NULL);
    }
    if (!waited) {
        kill(pid, SIGKILL);
        waitpid(pid, &st, 0);
        return PC_SC_PROBE_KILL;
    }
    if (WIFEXITED(st)) {
        int code = WEXITSTATUS(st);
        if (code == 42) return PC_SC_PROBE_TRAP_OK;
        if (code == 43) return PC_SC_PROBE_EPERM;
        return PC_SC_PROBE_ALLOW;
    }
    if (WIFSIGNALED(st)) {
        int sig = WTERMSIG(st);
        if (sig == SIGSYS || sig == SIGKILL) return PC_SC_PROBE_KILL;
    }
    return PC_SC_PROBE_EPERM;
}

/* 阶段 sys：采集内核、页大小、内存、共享内存后端、pidfd 与嵌套 Seccomp 四态 */
static void probe_sys_json(const char *diag_dir, char *out, size_t out_cap) {
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);

    pc_host_caps_t caps;
    memset(&caps, 0, sizeof caps);

    char prop[PROP_VALUE_MAX];
    memset(prop, 0, sizeof prop);
    if (__system_property_get("ro.build.version.sdk", prop) > 0) {
        caps.host_api_level = (uint32_t)strtoul(prop, NULL, 10);
    }

    long ps = sysconf(_SC_PAGESIZE);
    caps.host_page_size = (ps > 0) ? (uint32_t)ps : 0u;

    struct utsname uts;
    memset(&uts, 0, sizeof uts);
    if (uname(&uts) == 0) {
        snprintf(caps.kernel_release, sizeof caps.kernel_release, "%s", uts.release);
        (void)pc_probe_parse_kernel_ver(uts.release, &caps.kernel_major,
                                        &caps.kernel_minor, &caps.kernel_patch);
    }

    memset(prop, 0, sizeof prop);
    if (__system_property_get("ro.soc.model", prop) > 0 && prop[0] != '\0') {
        snprintf(caps.soc_model, sizeof caps.soc_model, "%s", prop);
    } else if (__system_property_get("ro.hardware", prop) > 0) {
        snprintf(caps.soc_model, sizeof caps.soc_model, "%s", prop);
    }

    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    caps.cpu_core_count = (ncpu > 0) ? (uint32_t)ncpu : 0u;

    read_meminfo_bytes(&caps.total_ram_bytes, &caps.total_swap_bytes);

    /* 探测最优共享内存后端（若 diag_dir 有效则使用其作为回落测试目录） */
    const char *shm_how = NULL;
    size_t shm_sz = (caps.host_page_size > 0u) ? (size_t)caps.host_page_size : 0u;
    int shm_fd = pc_shm_create("pc_probe", (diag_dir && diag_dir[0]) ? diag_dir : NULL, shm_sz, 1, &shm_how);
    if (shm_fd >= 0) {
        close(shm_fd);
        if (shm_how && strcmp(shm_how, "ok") == 0) {
            caps.shm_backend = PC_SHM_KIND_MEMFD;
        } else if (shm_how && strcmp(shm_how, "fallback_tmpfile") == 0) {
            caps.shm_backend = PC_SHM_KIND_OTMPFILE;
        } else {
            caps.shm_backend = PC_SHM_KIND_UNLINK;
        }
    } else {
        caps.shm_backend = PC_SHM_KIND_UNLINK;
    }

    /* 探测 pidfd_open 是否可用 */
    long pfd = syscall(__NR_pidfd_open, (long)getpid(), 0L);
    if (pfd >= 0) {
        caps.has_pidfd_open = 1u;
        close((int)pfd);
    }

    /* 在隔离 fork 子进程内逐个探测 4 项关键系统调用的嵌套 Seccomp 行为（参数均无副作用） */
    caps.seccomp_reboot_res    = probe_nested_seccomp_one(__NR_reboot, 0L, 0L, 0L, 0L, 0L, 0L);
    caps.seccomp_mount_res     = probe_nested_seccomp_one(__NR_mount, 0L, 0L, 0L, 0L, 0L, 0L);
    caps.seccomp_prctl_res     = probe_nested_seccomp_one(__NR_prctl, 0x7FFFFFFFL, 0L, 0L, 0L, 0L, 0L);
    caps.seccomp_setresuid_res = probe_nested_seccomp_one(__NR_setresuid, 0xFFFFFFFEL, 0xFFFFFFFEL, 0xFFFFFFFEL, 0L, 0L, 0L);

    clock_gettime(CLOCK_MONOTONIC, &t1);
    double elapsed_ms = mono_diff_ms(&t0, &t1);

    char krel_esc[256];
    char soc_esc[128];
    json_escape(caps.kernel_release, krel_esc, sizeof krel_esc);
    json_escape(caps.soc_model, soc_esc, sizeof soc_esc);

    snprintf(out, out_cap,
             "{\"sys_ok\":true,\"sys_probe_ms\":%.2f,"
             "\"host_api_level\":%u,\"host_page_size\":%u,"
             "\"kernel_major\":%u,\"kernel_minor\":%u,\"kernel_patch\":%u,"
             "\"kernel_release\":\"%s\",\"soc_model\":\"%s\","
             "\"cpu_core_count\":%u,"
             "\"total_ram_bytes\":%llu,\"total_swap_bytes\":%llu,"
             "\"shm_backend\":%u,\"has_pidfd_open\":%u,"
             "\"seccomp_reboot_res\":%u,\"seccomp_mount_res\":%u,"
             "\"seccomp_prctl_res\":%u,\"seccomp_setresuid_res\":%u,"
             "\"seccomp_reboot_name\":\"%s\",\"seccomp_mount_name\":\"%s\","
             "\"seccomp_prctl_name\":\"%s\",\"seccomp_setresuid_name\":\"%s\"}",
             elapsed_ms,
             caps.host_api_level, caps.host_page_size,
             caps.kernel_major, caps.kernel_minor, caps.kernel_patch,
             krel_esc, soc_esc,
             caps.cpu_core_count,
             (unsigned long long)caps.total_ram_bytes,
             (unsigned long long)caps.total_swap_bytes,
             caps.shm_backend, caps.has_pidfd_open,
             caps.seccomp_reboot_res, caps.seccomp_mount_res,
             caps.seccomp_prctl_res, caps.seccomp_setresuid_res,
             pc_probe_sc_res_name(caps.seccomp_reboot_res),
             pc_probe_sc_res_name(caps.seccomp_mount_res),
             pc_probe_sc_res_name(caps.seccomp_prctl_res),
             pc_probe_sc_res_name(caps.seccomp_setresuid_res));
}

JNIEXPORT jstring JNICALL
Java_io_github_shtouq_phantomcore_GpuProbeService_nativeProbeStage(
    JNIEnv *env, jclass cls, jstring jstage, jstring jdiagDir,
    jstring jcrashStage, jboolean allowTestCrash) {
    (void)cls;
    const char *stage = jstage ? (*env)->GetStringUTFChars(env, jstage, NULL) : "";
    const char *diag_dir = jdiagDir ? (*env)->GetStringUTFChars(env, jdiagDir, NULL) : "";
    const char *crash_stage = jcrashStage ? (*env)->GetStringUTFChars(env, jcrashStage, NULL) : "";

    write_stage_file(diag_dir, stage);
    if (allowTestCrash && crash_stage[0] != '\0' && strcmp(stage, crash_stage) == 0) {
        __android_log_print(ANDROID_LOG_WARN, PROBE_TAG, "debuggable test abort at stage=%s", stage);
        abort();
    }

    char out[2048];
    if (strcmp(stage, "sys") == 0) {
        probe_sys_json(diag_dir, out, sizeof out);
    } else if (strcmp(stage, "vk") == 0) {
        probe_vulkan_json(out, sizeof out);
    } else if (strcmp(stage, "gles") == 0) {
        probe_gles_json(out, sizeof out);
    } else {
        snprintf(out, sizeof out, "{\"error\":\"unknown_stage\"}");
    }

    if (jstage) (*env)->ReleaseStringUTFChars(env, jstage, stage);
    if (jdiagDir) (*env)->ReleaseStringUTFChars(env, jdiagDir, diag_dir);
    if (jcrashStage) (*env)->ReleaseStringUTFChars(env, jcrashStage, crash_stage);
    return (*env)->NewStringUTF(env, out);
}
