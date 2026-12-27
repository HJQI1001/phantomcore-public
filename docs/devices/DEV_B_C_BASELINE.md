# DEV-B / DEV-C 双机只读基线（W0）

> 状态：**DEV-C 已完成只读采集；DEV-B 待 owner 确认荣耀 Magic7 Pro 就绪后采集，诚实记为 `BLOCKED`**
> 基线时间：2026-12-27（UTC+8）
> 上游基线：`wts112/phantomcore-public` `main` `f42e05b00faca3c65752640d5b09850a810d392a`
> 采集方式：仅只读 ADB 命令（`getprop` / `uname` / `getconf` / `dumpsys` / `cmd gpu vkjson` / `pm list features`），未安装 APK、未改动设备状态、未使用 Root。

---

## 1. 设备总览

| 项 | DEV-C（OPPO R11） | DEV-B（荣耀 Magic7 Pro） |
| :--- | :--- | :--- |
| 在线方式 | USB 调试，长期在线 | 无线调试（无限调试），需 owner 就绪 |
| 采集状态 | **已完成** | **BLOCKED**（设备当前不在 `adb devices` 中） |
| `ro.product.model` | `OPPO R11` | — |
| `ro.product.device` | `R11` | — |
| Android 版本 | `17` | — |
| SDK | `37` | — |
| 内核 | `Linux localhost 4.19.325-cip137-perf #1 SMP PREEMPT Tue Dec 17 23:36:49 UTC 2022 aarch64 Toybox` | — |
| 页大小（`getconf PAGE_SIZE`） | `4096` | — |
| SoC | `sdm660`（骁龙 660） | — |
| GPU Renderer | `Qualcomm, Adreno (TM) 512, OpenGL ES 3.2 V@0502.0` | — |
| Vulkan 设备版本 | `1.1.0`（`vulkanVersion=4198400`） | — |
| ABI | `arm64-v8a`（abilist：`arm64-v8a,armeabi-v7a,armeabi`） | — |
| SELinux | `Enforcing` | — |
| 屏幕 / 密度 | `1080 x 1920` / `480 dpi` | — |
| 刷新率档位 | `60 / 30 / 20 Hz`（仅 `60` 一个物理模式，最高 60Hz） | — |
| 内存 | `MemTotal 5757416 kB`（约 5.5 GiB） | — |
| 系统标识 | `ro.build.display.id=CP2A.260605.016`，`ro.build.date=Mon Dec 7 16:15:49 UTC 2026` | — |

> 备注（如实记录）：`ro.build.fingerprint` 为 `OPPO/R11/R11:9/PKQ1.190414.001/1588166940:user/release-keys`（沿用 OPPO 出厂 Android 9 指纹），而 `ro.build.version.release=17`、`sdk=37`、`display.id=CP2A.260605.016` 为 PixelOS 17 的自定义 ROM 属性。两者不一致属该 ROM 的正常表现，能力判定以 SDK / 运行时探针为准，不以 fingerprint 为准。
> 采集输出已剔除设备序列号（`adb devices` 输出未入库）。

---

## 2. DEV-C（OPPO R11）7 条只读命令原始关键输出

```text
$ adb shell getprop ro.product.model
OPPO R11

$ adb shell getprop ro.build.version.release
17

$ adb shell getprop ro.build.version.sdk
37

$ adb shell uname -a
Linux localhost 4.19.325-cip137-perf #1 SMP PREEMPT Tue Dec 17 23:36:49 UTC 2022 aarch64 Toybox

$ adb shell getconf PAGE_SIZE
4096

$ adb shell "dumpsys SurfaceFlinger | head -n 40"
Build configuration: [sf PRESENT_TIME_OFFSET=0 FORCE_HWC_FOR_RBG_TO_YUV=1 MAX_VIRT_DISPLAY_DIM=4096 RUNNING_WITHOUT_SYNC_FRAMEWORK=0 NUM_FRAMEBUFFER_SURFACE_BUFFERS=2]
Display 0 (HWC display 0): no display identification data
Device supports wide color: 0
ColorMode::NATIVE (0) / Current color mode: ColorMode::NATIVE (0)
Sync configuration: [using: EGL_ANDROID_native_fence_sync EGL_KHR_wait_sync]
Scheduler: PresentFences=true KernelIdleTimer=false ContentDetection=true
（截断：完整 40 行以设备实时输出为准）

$ adb shell "pm list features | grep -E 'vulkan|opengles'"
feature:android.hardware.opengles.aep
feature:android.hardware.vulkan.compute
feature:android.hardware.vulkan.level
feature:android.hardware.vulkan.version=4198400
```

### 2.1 补充只读探测（GPU / Vulkan / 显示 / 内存）

```text
$ adb shell getprop ro.board.platform        -> sdm660
$ adb shell getprop ro.hardware.egl          -> adreno
$ adb shell getprop ro.hardware.vulkan       -> adreno
$ adb shell getprop ro.opengles.version      -> 196610   （OpenGL ES 3.2）
$ adb shell dumpsys SurfaceFlinger | grep -i vulkan -> vulkan_renderengine: false
$ adb shell dumpsys SurfaceFlinger | grep -i 'GLES:' ->
  GLES: Qualcomm, Adreno (TM) 512, OpenGL ES 3.2 V@0502.0 (GIT@015159c, Idb46f6465a, 1619423694) (Date:04/26/21)
$ adb shell dumpsys gpu | grep -iE 'vulkan|version' ->
  vulkanVersion = 4198400
  cpuVulkanVersion = 0
  glDriverLoadingTime: 70275938
$ adb shell cmd gpu vkjson | grep -E 'deviceName|apiVersion|driverVersion' ->
  deviceName      : Adreno (TM) 512
  apiVersion      : 1.1.0（device）
  driverVersion   : 2149539840
$ adb shell dumpsys display | grep -E 'supportedRefreshRates|supportedModes' ->
  supportedRefreshRates [60.000004, 30.000002, 20.0]
  supportedModes [{id=1, width=1080, height=1920, fps=60.000004, ...}]
$ adb shell wm size        -> Physical size: 1080x1920
$ adb shell wm density     -> Physical density: 480
$ adb shell getenforce     -> Enforcing
$ adb shell getprop ro.product.cpu.abilist -> arm64-v8a,armeabi-v7a,armeabi
$ adb shell cat /proc/meminfo | head -3 -> MemTotal: 5757416 kB / MemFree: 138780 kB / MemAvailable: 2990548 kB
```

### 2.2 Vulkan 设备扩展（`cmd gpu vkjson`，共 62 项，去重）

与 PhantomCore 图形链路直接相关的判定：

| 扩展 | 是否存在 | 影响 |
| :--- | :--- | :--- |
| `VK_ANDROID_external_memory_android_hardware_buffer`（AHB） | **有** | 零拷贝 AHB 导入路径存在硬件前提 |
| `VK_KHR_external_memory_fd` / `VK_KHR_external_semaphore_fd` / `VK_KHR_external_fence_fd` | **有** | sync_fd 跨进程同步可用 |
| `VK_EXT_queue_family_foreign` | **有** | 外部队列族导入可用 |
| `VK_KHR_sampler_ycbcr_conversion` | **有** | YUV 采样转换可用 |
| `VK_KHR_surface` / `VK_KHR_android_surface` / `VK_KHR_swapchain` | **有** | 基础呈现可用 |
| `VK_KHR_dynamic_rendering` | **无** | **gfxstream Vulkan 零拷贝默认路径的关键缺口**，Adreno 512 驱动不支持，需走 GLES 翻译/兜底 |
| `VK_KHR_synchronization2` | **无** | 同上，现代 Vulkan 同步路径不可用 |

完整扩展清单（62 项）：

```text
VK_ANDROID_external_memory_android_hardware_buffer, VK_EXT_debug_report, VK_EXT_device_memory_report,
VK_EXT_global_priority, VK_EXT_hdr_metadata, VK_EXT_index_type_uint8, VK_EXT_line_rasterization,
VK_EXT_pipeline_creation_cache_control, VK_EXT_pipeline_creation_feedback, VK_EXT_present_mode_fifo_latest_ready,
VK_EXT_queue_family_foreign, VK_EXT_sampler_filter_minmax, VK_EXT_surface_maintenance1, VK_EXT_swapchain_colorspace,
VK_EXT_swapchain_maintenance1, VK_EXT_texture_compression_astc_hdr, VK_GOOGLE_display_timing, VK_GOOGLE_surfaceless_query,
VK_KHR_android_surface, VK_KHR_bind_memory2, VK_KHR_create_renderpass2, VK_KHR_dedicated_allocation,
VK_KHR_descriptor_update_template, VK_KHR_device_group, VK_KHR_device_group_creation, VK_KHR_driver_properties,
VK_KHR_external_fence, VK_KHR_external_fence_capabilities, VK_KHR_external_fence_fd, VK_KHR_external_memory,
VK_KHR_external_memory_capabilities, VK_KHR_external_memory_fd, VK_KHR_external_semaphore,
VK_KHR_external_semaphore_capabilities, VK_KHR_external_semaphore_fd, VK_KHR_get_memory_requirements2,
VK_KHR_get_physical_device_properties2, VK_KHR_get_surface_capabilities2, VK_KHR_incremental_present,
VK_KHR_maintenance1, VK_KHR_maintenance2, VK_KHR_maintenance3, VK_KHR_multiview, VK_KHR_present_id,
VK_KHR_present_id2, VK_KHR_present_wait2, VK_KHR_push_descriptor, VK_KHR_relaxed_block_layout,
VK_KHR_sampler_mirror_clamp_to_edge, VK_KHR_sampler_ycbcr_conversion, VK_KHR_separate_depth_stencil_layouts,
VK_KHR_shader_draw_parameters, VK_KHR_shared_presentable_image, VK_KHR_storage_buffer_storage_class,
VK_KHR_surface, VK_KHR_surface_maintenance1, VK_KHR_surface_protected_capabilities, VK_KHR_swapchain,
VK_KHR_swapchain_maintenance1, VK_KHR_variable_pointers, VK_QCOM_render_pass_shader_resolve, VK_QCOM_render_pass_store_ops
```

---

## 3. 基线核对结论（对照计划书 B §3 W0）

| 核对项 | 要求 | DEV-C 实测 | 判定 |
| :--- | :--- | :--- | :--- |
| `sdk >= 34` | 是 | `37` | **PASS** |
| `PAGE_SIZE` | `16384`（DEV-B）/ `4096`（DEV-C） | `4096` | **PASS**（符合 DEV-C 预期） |
| GPU Renderer | 记录 | `Adreno (TM) 512` | 已记录 |
| Vulkan 版本与扩展 | 记录 | `1.1.0`，62 扩展，**无** `VK_KHR_dynamic_rendering` / `VK_KHR_synchronization2`，有 AHB / sync_fd | 已记录；与 `adreno5xx_legacy_vk_fallback` 规则相符 |
| 刷新率档位 | 记录 | `60 / 30 / 20 Hz`，仅 1 个物理模式（60Hz 上限） | 已记录；符合 W2 的 `AC-303` 60Hz 上限钳制预期 |
| `arm64-v8a` ABI | 支持 | 支持 | **PASS** |
| QA APK `AC-301` 能力探针 | 环境就绪时采集 `host_caps.json` / `display_pace.json` | **未执行**（本轮为纯只读命令，未构建/安装 APK） | `BLOCKED`（待工具链核对完成后另行采集） |

---

## 4. `profiles/device-quirks.json` 命中预判（待实机验证）

| 规则 `rule_id` | 匹配字段 | DEV-C 预期 | 说明 |
| :--- | :--- | :--- | :--- |
| `adreno5xx_legacy_vk_fallback` | `match_gl_renderer_regex = (?i)Adreno.*(506\|508\|509\|510\|512)` | **命中**（`Adreno (TM) 512`） | 动作 `FORCE_GLES_TRANSLATE`；与 Vulkan 缺少 `VK_KHR_dynamic_rendering` 的实测事实一致，W2 需在真机确认实际生效 |
| `hisilicon_k51043_direct_panic` | `match_kernel_prefix=5.10.43` + `match_soc_regex=(?i)kirin9000s` | 不命中 | 内核 `4.19.325`、SoC `sdm660` |

> 本轮未修改 `profiles/device-quirks.json`：规则已存在且预期命中，是否需要追加新规则待 W2 真机实测（`AC-207` / `AC-303` / `AC-304`）后按 `rule_id` 追加，避免无实测依据的新增条目。

---

## 5. DEV-B（荣耀 Magic7 Pro）采集清单（`BLOCKED`，待 owner 就绪）

| 项 | 状态 | 说明 |
| :--- | :--- | :--- |
| 设备在线 | **BLOCKED** | 当前 `adb devices` 无该设备（无线调试，需 owner 提前准备） |
| 7 条只读命令 | 待采集 | 同上 |
| `PAGE_SIZE` 是否 `16384` | 待核实 | 计划书标注「待实机只读核实」 |
| Adreno 830 Vulkan 扩展 | 待采集 | 重点 `VK_KHR_dynamic_rendering` / AHB / sync_fd |
| 刷新率档位 | 待采集 | 重点高刷上限与 `185Hz` 超限钳制 |

> 采集命令与 DEV-C 完全相同（7 条只读命令 + §2.1 补充探测），输出同样剔除序列号后回填本节。

---

## 6. 复现方式

```bash
# 仅只读；输出中不得包含设备序列号
adb shell getprop ro.product.model
adb shell getprop ro.build.version.release
adb shell getprop ro.build.version.sdk
adb shell uname -a
adb shell getconf PAGE_SIZE
adb shell "dumpsys SurfaceFlinger | head -n 40"
adb shell "pm list features | grep -E 'vulkan|opengles'"
```
