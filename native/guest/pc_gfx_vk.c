/* PhantomCore M2-2: Guest Vulkan 渲染客户端（经 Mesa gfxstream ICD + kumquat 与 :gpu_slot 呈现）
 * 不使用着色器，通过 RenderPass + vkCmdClearAttachments 绘制背景、移动竖条、帧序号与时间戳。 */
#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vulkan/vulkan.h>
#include "guest_common.h"
#include "pc/pc_gpu.h"

#define PC_GPU_SOCK_PATH "/dev/socket/" PC_POLY_SOCK_GPU
#define PC_KQ_SOCK_PATH  "/dev/socket/kumquat-gpu-0"
#define PC_VK_ICD_PATH   "/data/local/tmp/libvulkan_gfxstream.so"

typedef PFN_vkVoidFunction (VKAPI_PTR *PFN_vk_icdGetInstanceProcAddr)(VkInstance, const char *);
typedef uint64_t (*PFN_gfxstream_vk_get_host_image_handle)(VkImage);

/* 5x7 点阵数字（与 GLES / SHM 版保持一致） */
static const uint8_t VFONT[10][7] = {
    {0x0e,0x11,0x13,0x15,0x19,0x11,0x0e}, {0x04,0x0c,0x04,0x04,0x04,0x04,0x0e},
    {0x0e,0x11,0x01,0x02,0x04,0x08,0x1f}, {0x1f,0x02,0x04,0x02,0x01,0x11,0x0e},
    {0x02,0x06,0x0a,0x12,0x1f,0x02,0x02}, {0x1f,0x10,0x1e,0x01,0x01,0x11,0x0e},
    {0x06,0x08,0x10,0x1e,0x11,0x11,0x0e}, {0x1f,0x01,0x02,0x04,0x08,0x08,0x08},
    {0x0e,0x11,0x11,0x0e,0x11,0x11,0x0e}, {0x0e,0x11,0x11,0x0f,0x01,0x02,0x0c}
};

static int vk_sock_send(int fd, uint16_t type, uint32_t seq, const void *payload, uint32_t len) {
    pc_gpu_hdr_t h;
    memset(&h, 0, sizeof h);
    h.magic = PC_GPU_MAGIC;
    h.version = PC_GPU_VERSION;
    h.type = type;
    h.seq = seq;
    h.len = len;
    struct iovec iov[2];
    iov[0].iov_base = &h;
    iov[0].iov_len = sizeof h;
    size_t niov = 1;
    if (payload && len > 0) {
        iov[1].iov_base = (void *)payload;
        iov[1].iov_len = len;
        niov = 2;
    }
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = iov;
    msg.msg_iovlen = niov;
    return sendmsg(fd, &msg, MSG_NOSIGNAL) >= (ssize_t)sizeof h ? 0 : -1;
}

static int vk_sock_recv(int fd, pc_gpu_hdr_t *h, void *buf, uint32_t cap) {
    struct iovec iov[2];
    iov[0].iov_base = h;
    iov[0].iov_len = sizeof *h;
    iov[1].iov_base = buf;
    iov[1].iov_len = cap;
    struct msghdr msg;
    memset(&msg, 0, sizeof msg);
    msg.msg_iov = iov;
    msg.msg_iovlen = 2;
    ssize_t n = recvmsg(fd, &msg, 0);
    if (n < (ssize_t)sizeof *h) return -1;
    if (pc_gpu_validate_hdr(h) != 0) return -1;
    return 0;
}

static void push_clear_rect_top(VkClearRect *rects, uint32_t *cnt, uint32_t cap,
                                uint32_t W, uint32_t H,
                                uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (*cnt >= cap || w == 0 || h == 0 || x >= W || y >= H) return;
    if (x + w > W) w = W - x;
    if (y + h > H) h = H - y;
    /* 与宿主 AHB 纹理采样（VS_AHB）方向保持一致，翻转 Y 坐标使文字正立 */
    uint32_t y_flip = H - (y + h);
    VkClearRect *r = &rects[(*cnt)++];
    r->rect.offset.x = (int32_t)x;
    r->rect.offset.y = (int32_t)y_flip;
    r->rect.extent.width = w;
    r->rect.extent.height = h;
    r->baseArrayLayer = 0;
    r->layerCount = 1;
}

static void emit_number_top(PFN_vkCmdClearAttachments pCmdClear, VkCommandBuffer cmd,
                            uint32_t W, uint32_t H, uint64_t val,
                            uint32_t x0, uint32_t y0, uint32_t scale,
                            float r, float g, float b) {
    VkClearRect rects[512];
    uint32_t cnt = 0;
    char s[24];
    int n = snprintf(s, sizeof s, "%llu", (unsigned long long)val);
    for (int i = 0; i < n; i++) {
        int d = s[i] - '0';
        if (d < 0 || d > 9) continue;
        uint32_t dx = x0 + (uint32_t)i * 6u * scale;
        for (int row = 0; row < 7; row++) {
            for (int col = 0; col < 5; col++) {
                if (VFONT[d][row] & (0x10u >> col)) {
                    push_clear_rect_top(rects, &cnt, 512u, W, H,
                                        dx + (uint32_t)col * scale,
                                        y0 + (uint32_t)row * scale,
                                        scale, scale);
                }
            }
        }
    }
    if (cnt == 0) return;
    VkClearAttachment att;
    memset(&att, 0, sizeof att);
    att.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    att.colorAttachment = 0;
    att.clearValue.color.float32[0] = r;
    att.clearValue.color.float32[1] = g;
    att.clearValue.color.float32[2] = b;
    att.clearValue.color.float32[3] = 1.0f;
    pCmdClear(cmd, 1, &att, cnt, rects);
}

int pc_gfx_vk_run(long frames, long fps, long sec) {
    if (fps <= 0) fps = 30;
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        printf("pc_gfxdemo: vk socket failed: %s\n", strerror(errno));
        return 1;
    }
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, PC_GPU_SOCK_PATH, sizeof sa.sun_path - 1);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        printf("pc_gfxdemo: vk connect %s failed: %s\n", PC_GPU_SOCK_PATH, strerror(errno));
        close(fd);
        return 1;
    }

    pc_gpu_hdr_t rh;
    pc_gpu_backend_info_t info;
    memset(&info, 0, sizeof info);
    if (vk_sock_send(fd, PC_GPU_HELLO, 1, NULL, 0) != 0 ||
        vk_sock_recv(fd, &rh, &info, sizeof info) != 0 ||
        rh.type != PC_GPU_BACKEND || info.width == 0 || info.height == 0) {
        printf("pc_gfxdemo: vk handshake failed\n");
        close(fd);
        return 1;
    }

    setenv("KUMQUAT_GPU_SOCKET_PATH", PC_KQ_SOCK_PATH, 0);
    void *lib = dlopen(PC_VK_ICD_PATH, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        printf("pc_gfxdemo: dlopen %s failed: %s\n", PC_VK_ICD_PATH, dlerror());
        close(fd);
        return 2;
    }
    PFN_vk_icdGetInstanceProcAddr gipa =
        (PFN_vk_icdGetInstanceProcAddr)dlsym(lib, "vk_icdGetInstanceProcAddr");
    PFN_gfxstream_vk_get_host_image_handle fn_host_img =
        (PFN_gfxstream_vk_get_host_image_handle)dlsym(lib, "gfxstream_vk_get_host_image_handle");
    if (!gipa || !fn_host_img) {
        printf("pc_gfxdemo: missing ICD symbols\n");
        dlclose(lib);
        close(fd);
        return 2;
    }

    PFN_vkCreateInstance pCreateInstance = (PFN_vkCreateInstance)gipa(VK_NULL_HANDLE, "vkCreateInstance");
    if (!pCreateInstance) {
        dlclose(lib);
        close(fd);
        return 2;
    }

    VkApplicationInfo app;
    memset(&app, 0, sizeof app);
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "pc_gfxdemo";
    app.applicationVersion = 1;
    app.pEngineName = "PhantomCore";
    app.engineVersion = 1;
    app.apiVersion = VK_API_VERSION_1_1;

    VkInstanceCreateInfo ici;
    memset(&ici, 0, sizeof ici);
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;

    VkInstance inst = VK_NULL_HANDLE;
    VkResult vr = pCreateInstance(&ici, NULL, &inst);
    if (vr != VK_SUCCESS || !inst) {
        printf("pc_gfxdemo: vkCreateInstance=%d\n", (int)vr);
        dlclose(lib);
        close(fd);
        return 2;
    }

    PFN_vkDestroyInstance pDestroyInstance = (PFN_vkDestroyInstance)gipa(inst, "vkDestroyInstance");
    PFN_vkEnumeratePhysicalDevices pEnumPhys = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties pGetProps = (PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties");
    PFN_vkGetPhysicalDeviceQueueFamilyProperties pGetQF = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)gipa(inst, "vkGetPhysicalDeviceQueueFamilyProperties");
    PFN_vkGetPhysicalDeviceMemoryProperties pGetMP = (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(inst, "vkGetPhysicalDeviceMemoryProperties");
    PFN_vkCreateDevice pCreateDevice = (PFN_vkCreateDevice)gipa(inst, "vkCreateDevice");
    PFN_vkGetDeviceProcAddr pGetDPA = (PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr");

    uint32_t pd_count = 0;
    if (pEnumPhys(inst, &pd_count, NULL) != VK_SUCCESS || pd_count == 0) {
        pDestroyInstance(inst, NULL);
        dlclose(lib);
        close(fd);
        return 3;
    }
    VkPhysicalDevice *pds = calloc(pd_count, sizeof *pds);
    if (!pds || pEnumPhys(inst, &pd_count, pds) != VK_SUCCESS) {
        free(pds);
        pDestroyInstance(inst, NULL);
        dlclose(lib);
        close(fd);
        return 3;
    }
    VkPhysicalDevice pd = pds[0];
    VkPhysicalDeviceProperties props;
    memset(&props, 0, sizeof props);
    pGetProps(pd, &props);
    free(pds);

    uint32_t qf_count = 0;
    pGetQF(pd, &qf_count, NULL);
    VkQueueFamilyProperties *qfs = calloc(qf_count, sizeof *qfs);
    if (!qfs) {
        pDestroyInstance(inst, NULL);
        dlclose(lib);
        close(fd);
        return 3;
    }
    pGetQF(pd, &qf_count, qfs);
    uint32_t gfx_qf = 0;
    int qf_found = 0;
    for (uint32_t i = 0; i < qf_count; i++) {
        if (qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            gfx_qf = i;
            qf_found = 1;
            break;
        }
    }
    free(qfs);
    if (!qf_found) {
        pDestroyInstance(inst, NULL);
        dlclose(lib);
        close(fd);
        return 3;
    }

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci;
    memset(&qci, 0, sizeof qci);
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = gfx_qf;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;

    VkDeviceCreateInfo dci;
    memset(&dci, 0, sizeof dci);
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;

    VkDevice dev = VK_NULL_HANDLE;
    vr = pCreateDevice(pd, &dci, NULL, &dev);
    if (vr != VK_SUCCESS || !dev) {
        printf("pc_gfxdemo: vkCreateDevice=%d\n", (int)vr);
        pDestroyInstance(inst, NULL);
        dlclose(lib);
        close(fd);
        return 4;
    }

    PFN_vkGetDeviceQueue pGetQueue = (PFN_vkGetDeviceQueue)pGetDPA(dev, "vkGetDeviceQueue");
    PFN_vkCreateImage pCreateImage = (PFN_vkCreateImage)pGetDPA(dev, "vkCreateImage");
    PFN_vkDestroyImage pDestroyImage = (PFN_vkDestroyImage)pGetDPA(dev, "vkDestroyImage");
    PFN_vkGetImageMemoryRequirements pGetImgMemReq = (PFN_vkGetImageMemoryRequirements)pGetDPA(dev, "vkGetImageMemoryRequirements");
    PFN_vkAllocateMemory pAllocMem = (PFN_vkAllocateMemory)pGetDPA(dev, "vkAllocateMemory");
    PFN_vkFreeMemory pFreeMem = (PFN_vkFreeMemory)pGetDPA(dev, "vkFreeMemory");
    PFN_vkBindImageMemory pBindImgMem = (PFN_vkBindImageMemory)pGetDPA(dev, "vkBindImageMemory");
    PFN_vkCreateImageView pCreateImgView = (PFN_vkCreateImageView)pGetDPA(dev, "vkCreateImageView");
    PFN_vkDestroyImageView pDestroyImgView = (PFN_vkDestroyImageView)pGetDPA(dev, "vkDestroyImageView");
    PFN_vkCreateRenderPass pCreateRP = (PFN_vkCreateRenderPass)pGetDPA(dev, "vkCreateRenderPass");
    PFN_vkDestroyRenderPass pDestroyRP = (PFN_vkDestroyRenderPass)pGetDPA(dev, "vkDestroyRenderPass");
    PFN_vkCreateFramebuffer pCreateFB = (PFN_vkCreateFramebuffer)pGetDPA(dev, "vkCreateFramebuffer");
    PFN_vkDestroyFramebuffer pDestroyFB = (PFN_vkDestroyFramebuffer)pGetDPA(dev, "vkDestroyFramebuffer");
    PFN_vkCreateCommandPool pCreatePool = (PFN_vkCreateCommandPool)pGetDPA(dev, "vkCreateCommandPool");
    PFN_vkDestroyCommandPool pDestroyPool = (PFN_vkDestroyCommandPool)pGetDPA(dev, "vkDestroyCommandPool");
    PFN_vkAllocateCommandBuffers pAllocCmd = (PFN_vkAllocateCommandBuffers)pGetDPA(dev, "vkAllocateCommandBuffers");
    PFN_vkResetCommandBuffer pResetCmd = (PFN_vkResetCommandBuffer)pGetDPA(dev, "vkResetCommandBuffer");
    PFN_vkBeginCommandBuffer pBeginCmd = (PFN_vkBeginCommandBuffer)pGetDPA(dev, "vkBeginCommandBuffer");
    PFN_vkEndCommandBuffer pEndCmd = (PFN_vkEndCommandBuffer)pGetDPA(dev, "vkEndCommandBuffer");
    PFN_vkCmdBeginRenderPass pBeginRP = (PFN_vkCmdBeginRenderPass)pGetDPA(dev, "vkCmdBeginRenderPass");
    PFN_vkCmdEndRenderPass pEndRP = (PFN_vkCmdEndRenderPass)pGetDPA(dev, "vkCmdEndRenderPass");
    PFN_vkCmdClearAttachments pCmdClear = (PFN_vkCmdClearAttachments)pGetDPA(dev, "vkCmdClearAttachments");
    PFN_vkCreateFence pCreateFence = (PFN_vkCreateFence)pGetDPA(dev, "vkCreateFence");
    PFN_vkDestroyFence pDestroyFence = (PFN_vkDestroyFence)pGetDPA(dev, "vkDestroyFence");
    PFN_vkWaitForFences pWaitFence = (PFN_vkWaitForFences)pGetDPA(dev, "vkWaitForFences");
    PFN_vkResetFences pResetFence = (PFN_vkResetFences)pGetDPA(dev, "vkResetFences");
    PFN_vkQueueSubmit pQueueSubmit = (PFN_vkQueueSubmit)pGetDPA(dev, "vkQueueSubmit");
    PFN_vkDeviceWaitIdle pWaitIdle = (PFN_vkDeviceWaitIdle)pGetDPA(dev, "vkDeviceWaitIdle");
    PFN_vkDestroyDevice pDestroyDevice = (PFN_vkDestroyDevice)pGetDPA(dev, "vkDestroyDevice");

    uint32_t W = info.width, H = info.height;
    VkQueue queue = VK_NULL_HANDLE;
    pGetQueue(dev, gfx_qf, 0, &queue);

    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkRenderPass rp = VK_NULL_HANDLE;
    VkFramebuffer fb = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    int ret = 1;

    VkImageCreateInfo imgCi;
    memset(&imgCi, 0, sizeof imgCi);
    imgCi.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imgCi.imageType = VK_IMAGE_TYPE_2D;
    imgCi.format = VK_FORMAT_R8G8B8A8_UNORM;
    imgCi.extent.width = W;
    imgCi.extent.height = H;
    imgCi.extent.depth = 1;
    imgCi.mipLevels = 1;
    imgCi.arrayLayers = 1;
    imgCi.samples = VK_SAMPLE_COUNT_1_BIT;
    imgCi.tiling = VK_IMAGE_TILING_OPTIMAL;
    imgCi.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    imgCi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imgCi.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (pCreateImage(dev, &imgCi, NULL, &image) != VK_SUCCESS) goto cleanup;

    VkMemoryRequirements mreq;
    memset(&mreq, 0, sizeof mreq);
    pGetImgMemReq(dev, image, &mreq);
    VkPhysicalDeviceMemoryProperties mp;
    memset(&mp, 0, sizeof mp);
    pGetMP(pd, &mp);
    uint32_t mem_idx = UINT32_MAX;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
        if ((mreq.memoryTypeBits & (1u << i)) &&
            (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
            mem_idx = i;
            break;
        }
    }
    if (mem_idx == UINT32_MAX) {
        for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
            if (mreq.memoryTypeBits & (1u << i)) {
                mem_idx = i;
                break;
            }
        }
    }
    if (mem_idx == UINT32_MAX) goto cleanup;

    VkMemoryAllocateInfo mai;
    memset(&mai, 0, sizeof mai);
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = mreq.size;
    mai.memoryTypeIndex = mem_idx;
    if (pAllocMem(dev, &mai, NULL, &mem) != VK_SUCCESS) goto cleanup;
    if (pBindImgMem(dev, image, mem, 0) != VK_SUCCESS) goto cleanup;

    VkImageViewCreateInfo ivci;
    memset(&ivci, 0, sizeof ivci);
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = image;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = VK_FORMAT_R8G8B8A8_UNORM;
    ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ivci.subresourceRange.levelCount = 1;
    ivci.subresourceRange.layerCount = 1;
    if (pCreateImgView(dev, &ivci, NULL, &view) != VK_SUCCESS) goto cleanup;

    VkAttachmentDescription att;
    memset(&att, 0, sizeof att);
    att.format = VK_FORMAT_R8G8B8A8_UNORM;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

    VkAttachmentReference colorRef = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub;
    memset(&sub, 0, sizeof sub);
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &colorRef;

    VkRenderPassCreateInfo rpci;
    memset(&rpci, 0, sizeof rpci);
    rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 1;
    rpci.pAttachments = &att;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &sub;
    if (pCreateRP(dev, &rpci, NULL, &rp) != VK_SUCCESS) goto cleanup;

    VkFramebufferCreateInfo fbci;
    memset(&fbci, 0, sizeof fbci);
    fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fbci.renderPass = rp;
    fbci.attachmentCount = 1;
    fbci.pAttachments = &view;
    fbci.width = W;
    fbci.height = H;
    fbci.layers = 1;
    if (pCreateFB(dev, &fbci, NULL, &fb) != VK_SUCCESS) goto cleanup;

    VkCommandPoolCreateInfo cpci;
    memset(&cpci, 0, sizeof cpci);
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = gfx_qf;
    if (pCreatePool(dev, &cpci, NULL, &pool) != VK_SUCCESS) goto cleanup;

    VkCommandBufferAllocateInfo cbai;
    memset(&cbai, 0, sizeof cbai);
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = pool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    if (pAllocCmd(dev, &cbai, &cmd) != VK_SUCCESS) goto cleanup;

    VkFenceCreateInfo fci;
    memset(&fci, 0, sizeof fci);
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (pCreateFence(dev, &fci, NULL, &fence) != VK_SUCCESS) goto cleanup;

    uint64_t host_img = fn_host_img(image);
    uint64_t seq = info.start_seq;
    uint64_t done = 0;
    uint32_t msg_seq = 2;

    pc_gpu_pace_t pace = pc_gpu_clamp_pace((uint32_t)fps, PC_GPU_PACE_SAFE_MAX_HZ, 0);
    pc_gpu_pace_t preq;
    memset(&preq, 0, sizeof preq);
    preq.target_hz = (uint32_t)fps;
    if (vk_sock_send(fd, PC_GPU_SET_PACE, msg_seq++, &preq, sizeof preq) == 0 &&
        vk_sock_recv(fd, &rh, &pace, sizeof pace) == 0 &&
        rh.type == PC_GPU_SET_PACE && pc_gpu_validate_pace(&pace) == 0) {
        /* 使用服务端钳制后的节拍 */
    } else {
        pace = pc_gpu_clamp_pace((uint32_t)fps, PC_GPU_PACE_SAFE_MAX_HZ, 0);
    }

    uint64_t period = pace.interval_ns;
    uint64_t start_ns = pc_mono_ns();
    uint64_t next = start_ns;
    uint64_t end_ns = (sec > 0) ? (start_ns + (uint64_t)sec * 1000000000ull) : 0ull;

    printf("pc_gfxdemo: backend=vk device='%s' %ux%u target_fps=%u clamped_fps=%u interval_ns=%llu start_seq=%llu img=0x%llx\n",
           props.deviceName, W, H, pace.target_hz, pace.clamped_hz,
           (unsigned long long)period, (unsigned long long)seq, (unsigned long long)host_img);
    fflush(stdout);

    for (;;) {
        uint64_t t0 = pc_mono_ns();
        seq++;
        float br = (float)((seq * 3u) % 256u) / 255.0f;
        float bg = (float)((seq * 5u) % 256u) / 255.0f;
        float bb = (float)((seq * 7u) % 256u) / 255.0f;

        if (pResetCmd(cmd, 0) != VK_SUCCESS) break;
        VkCommandBufferBeginInfo bi;
        memset(&bi, 0, sizeof bi);
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (pBeginCmd(cmd, &bi) != VK_SUCCESS) break;

        VkClearValue clearBg;
        memset(&clearBg, 0, sizeof clearBg);
        clearBg.color.float32[0] = br;
        clearBg.color.float32[1] = bg;
        clearBg.color.float32[2] = bb;
        clearBg.color.float32[3] = 1.0f;

        VkRenderPassBeginInfo rpbi;
        memset(&rpbi, 0, sizeof rpbi);
        rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rpbi.renderPass = rp;
        rpbi.framebuffer = fb;
        rpbi.renderArea.extent.width = W;
        rpbi.renderArea.extent.height = H;
        rpbi.clearValueCount = 1;
        rpbi.pClearValues = &clearBg;

        pBeginRP(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

        /* 移动白色竖条 */
        uint32_t bar = (uint32_t)((seq * 8u) % W);
        uint32_t bw = (W - bar < 24u) ? (W - bar) : 24u;
        VkClearRect barRect;
        uint32_t bcnt = 0;
        push_clear_rect_top(&barRect, &bcnt, 1u, W, H, bar, 0, bw, H);
        if (bcnt > 0) {
            VkClearAttachment wAtt;
            memset(&wAtt, 0, sizeof wAtt);
            wAtt.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            wAtt.colorAttachment = 0;
            wAtt.clearValue.color.float32[0] = 1.0f;
            wAtt.clearValue.color.float32[1] = 1.0f;
            wAtt.clearValue.color.float32[2] = 1.0f;
            wAtt.clearValue.color.float32[3] = 1.0f;
            pCmdClear(cmd, 1, &wAtt, 1, &barRect);
        }

        /* 大号帧序号与单调毫秒时间戳 */
        emit_number_top(pCmdClear, cmd, W, H, seq, 40, 200, 16, 1.0f, 1.0f, 0.0f);
        emit_number_top(pCmdClear, cmd, W, H, t0 / 1000000ull, 40, 500, 10, 0.0f, 1.0f, 0.0f);

        pEndRP(cmd);
        if (pEndCmd(cmd) != VK_SUCCESS) break;

        pResetFence(dev, 1, &fence);
        VkSubmitInfo si;
        memset(&si, 0, sizeof si);
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        if (pQueueSubmit(queue, 1, &si, fence) != VK_SUCCESS) break;
        if (pWaitFence(dev, 1, &fence, VK_TRUE, 2000000000ULL) != VK_SUCCESS) break;

        pc_gpu_vk_present_t req;
        memset(&req, 0, sizeof req);
        req.frame.frame_seq = seq;
        req.frame.guest_mono_ns = pc_mono_ns();
        req.frame.width = W;
        req.frame.height = H;
        req.guest_vk_image = host_img;
        if (vk_sock_send(fd, PC_GPU_VK_PRESENT, msg_seq++, &req, sizeof req) != 0) {
            printf("pc_gfxdemo: vk send present failed\n");
            break;
        }
        pc_gpu_frame_t ack;
        if (vk_sock_recv(fd, &rh, &ack, sizeof ack) != 0 || rh.type != PC_GPU_FRAME_DONE) {
            printf("pc_gfxdemo: vk frame_done failed\n");
            break;
        }
        if (rh.status != 0) {
            printf("pc_gfxdemo: vk present status=%d\n", rh.status);
            break;
        }

        if (seq % pace.clamped_hz == 0) {
            printf("pc_gfxdemo: frame seq=%llu (vk)\n", (unsigned long long)seq);
            fflush(stdout);
        }
        done++;
        if (frames > 0 && (long)done >= frames) break;
        if (end_ns > 0ull && pc_mono_ns() >= end_ns) break;
        next += period;
        uint64_t now = pc_mono_ns();
        if (now < next) pc_sleep_until_mono_ns(next);
        else if (now - next > period) next = now;
    }

    uint64_t elapsed_ns = pc_mono_ns() - start_ns;
    double avg_fps = elapsed_ns > 0ull ? ((double)done * 1000000000.0) / (double)elapsed_ns : 0.0;
    ret = (frames > 0 && (long)done < frames) ? 1 : 0;
    printf("pc_gfxdemo: done backend=vk frames=%llu target_fps=%u clamped_fps=%u elapsed_ms=%.1f avg_fps=%.2f\n",
           (unsigned long long)done, pace.target_hz, pace.clamped_hz,
           (double)elapsed_ns / 1000000.0, avg_fps);

cleanup:
    pWaitIdle(dev);
    if (fence) pDestroyFence(dev, fence, NULL);
    if (pool) pDestroyPool(dev, pool, NULL);
    if (fb) pDestroyFB(dev, fb, NULL);
    if (rp) pDestroyRP(dev, rp, NULL);
    if (view) pDestroyImgView(dev, view, NULL);
    if (mem) pFreeMem(dev, mem, NULL);
    if (image) pDestroyImage(dev, image, NULL);
    pDestroyDevice(dev, NULL);
    pDestroyInstance(inst, NULL);
    dlclose(lib);
    close(fd);
    return ret;
}
