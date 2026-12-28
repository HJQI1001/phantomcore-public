# DEV-B / DEV-C 双机只读基线（W0）

> 状态：**DEV-C 与 DEV-B 均已完成只读采集**（DEV-B 经 owner 提供配对码完成无线调试配对）
> 基线时间：2026-12-27（UTC+8）
> 上游基线：`wts112/phantomcore-public` `main` `f42e05b00faca3c65752640d5b09850a810d392a`
> 采集方式：仅只读 ADB 命令（`getprop` / `uname` / `getconf` / `dumpsys` / `cmd gpu vkjson` / `pm list features`），未安装 APK、未改动设备状态、未使用 Root。

---

## 0. 重要偏差（先看这里）

| 计划书假设 | 实机核实 | 结论 |
| :--- | :--- | :--- |
| DEV-B 为 16KB 页 | `getconf PAGE_SIZE = 4096`，内核 `...-4k`，`ro.boot.hardware.cpu.pagesize=4096` | **DEV-B 当前运行时是 4KB 页**，不是 16KB；但 `ro.product.cpu.pagesize.max=16384`、`ro.product.build.no_bionic_page_size_macro=true`，属于 16KB 能力内核（16KB-capable）。维护者 A 已裁定（issue #2，2026-12-27）：W1 的 16KB 验收按**方案 A**——构建期 `check_align.sh` 全部自编 ELF `LOAD Align == 0x4000` + `redline_scan.sh` 无裸 `4096` 硬编码 + 动态页大小代码审查作为门槛；`AC-203` / `AC-204` 如实标 `BLOCKED`，不计入完成，也不用 4KB 运行结果替代；以后能开 16KB 启动模式或有其他 16KB 真机时再按方案 B 补运行时验收 |
| DEV-B SDK 预期 34+ | SDK 37（Android 17，MagicOS 11.0.0.110） | 符合预期 |
| DEV-B GPU 预期 Adreno 830 | `Adreno (TM) 830`，GLES 3.2，Vulkan 1.3.0（186 扩展，含 `VK_KHR_dynamic_rendering`） | 符合预期 |
| DEV-B 高刷预期 120Hz | `120 / 90 / 60 / 30 Hz` 四档 | 符合预期；`185Hz` 超限钳制（`AC-303`）需真机实测 |

---

## 1. 设备总览

| 项 | DEV-C（OPPO R11） | DEV-B（荣耀 Magic7 Pro） |
| :--- | :--- | :--- |
| 在线方式 | USB 调试，长期在线 | 无线调试（`adb pair` 配对后 `adb connect`） |
| 采集状态 | **已完成** | **已完成** |
| `ro.product.model` | `OPPO R11` | `PTP-AN10` |
| `ro.product.device` | `R11` | `HNPTP` |
| Android 版本 | `17` | `17` |
| SDK | `37` | `37` |
| 内核 | `Linux localhost 4.19.325-cip137-perf #1 SMP PREEMPT Tue Dec 17 23:36:49 UTC 2022 aarch64 Toybox` | `Linux localhost 6.6.118-android15-8-g554929766a0d-abogki544555896-4k #1 SMP PREEMPT Mon Aug 10 13:00:09 UTC 2026 aarch64 Toybox` |
| 页大小（`getconf PAGE_SIZE`） | `4096` | `4096`（`ro.product.cpu.pagesize.max=16384`，见 §0） |
| SoC | `sdm660`（骁龙 660） | `sun`（骁龙 8 Elite） |
| GPU Renderer | `Qualcomm, Adreno (TM) 512, OpenGL ES 3.2 V@0502.0` | `Qualcomm, Adreno (TM) 830, OpenGL ES 3.2 V@0800.80` |
| Vulkan 设备版本 | `1.1.0`（`vulkanVersion=4198400`） | `1.3.0`（`vulkanVersion=4206592`） |
| ABI | `arm64-v8a`（abilist：`arm64-v8a,armeabi-v7a,armeabi`） | `arm64-v8a` |
| SELinux | `Enforcing` | `Enforcing` |
| 屏幕 / 密度 | `1080 x 1920` / `480 dpi` | `1280 x 2800` / `560 dpi` |
| 刷新率档位 | `60 / 30 / 20 Hz`（仅 `60` 一个物理模式，最高 60Hz） | `120 / 90 / 60 / 30 Hz` |
| 内存 | `MemTotal 5757416 kB`（约 5.5 GiB） | `MemTotal 15604716 kB`（约 14.9 GiB） |
| 系统标识 | `ro.build.display.id=CP2A.260605.016`，`ro.build.date=Mon Dec 7 16:15:49 UTC 2026` | `PTP-AN10 11.0.0.110(SP5C00E110R205P1)`，`ro.build.date=Sat Oct 10 14:48:49 CST 2026` |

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

| 核对项 | 要求 | DEV-C 实测 | DEV-B 实测 | 判定 |
| :--- | :--- | :--- | :--- | :--- |
| `sdk >= 34` | 是 | `37` | `37` | **PASS / PASS** |
| `PAGE_SIZE` | `4096`（DEV-C）/ `16384`（DEV-B 预期） | `4096` | `4096`（max `16384`） | DEV-C **PASS**；DEV-B **偏差**（见 §0；A 裁定方案 A：16KB 运行时 `AC-203` / `AC-204` 标 `BLOCKED`，W1 以构建期对齐 + redline + 动态页大小审查为门槛） |
| GPU Renderer | 记录 | `Adreno (TM) 512` | `Adreno (TM) 830` | 已记录 |
| Vulkan 版本与扩展 | 记录 | `1.1.0`，62 扩展，**无** `VK_KHR_dynamic_rendering` / `synchronization2`，有 AHB / sync_fd | `1.3.0`，186 扩展，**有** `VK_KHR_dynamic_rendering` / `synchronization2` / AHB / sync_fd | 已记录；DEV-C 与 `adreno5xx_legacy_vk_fallback` 规则相符，DEV-B 满足 Vulkan 零拷贝前提 |
| 刷新率档位 | 记录 | `60 / 30 / 20 Hz`（最高 60Hz） | `120 / 90 / 60 / 30 Hz` | 已记录；DEV-C 符合 `AC-303` 60Hz 上限预期，DEV-B 需测 120Hz 与 `185Hz` 钳制 |
| `arm64-v8a` ABI | 支持 | 支持 | 支持 | **PASS / PASS** |
| QA APK `AC-301` 能力探针 | 环境就绪时采集 `host_caps.json` / `display_pace.json` | **未执行**（本轮为纯只读命令，未构建/安装 APK） | **未执行**（同上） | `BLOCKED`（待工具链核对完成后另行采集） |

---

## 4. `profiles/device-quirks.json` 命中预判（待实机验证）

| 规则 `rule_id` | 匹配字段 | DEV-C 预期 | 说明 |
| :--- | :--- | :--- | :--- |
| `adreno5xx_legacy_vk_fallback` | `match_gl_renderer_regex = (?i)Adreno.*(506\|508\|509\|510\|512)` | **命中**（`Adreno (TM) 512`） | 动作 `FORCE_GLES_TRANSLATE`；与 Vulkan 缺少 `VK_KHR_dynamic_rendering` 的实测事实一致，W2 需在真机确认实际生效 |
| `hisilicon_k51043_direct_panic` | `match_kernel_prefix=5.10.43` + `match_soc_regex=(?i)kirin9000s` | 不命中 | 内核 `4.19.325`、SoC `sdm660` |

DEV-B（`Adreno (TM) 830`，内核 `6.6.118`）预期**不命中**上述两条规则，W1 实测确认后如有新怪癖再按 `rule_id` 追加。

> 本轮未修改 `profiles/device-quirks.json`：规则已存在且预期命中，是否需要追加新规则待 W2 真机实测（`AC-207` / `AC-303` / `AC-304`）后按 `rule_id` 追加，避免无实测依据的新增条目。

---

## 5. DEV-B（荣耀 Magic7 Pro）只读基线

### 5.1 7 条只读命令原始关键输出

```text
$ adb shell getprop ro.product.model
PTP-AN10

$ adb shell getprop ro.build.version.release
17

$ adb shell getprop ro.build.version.sdk
37

$ adb shell uname -a
Linux localhost 6.6.118-android15-8-g554929766a0d-abogki544555896-4k #1 SMP PREEMPT Mon Aug 10 13:00:09 UTC 2026 aarch64 Toybox

$ adb shell getconf PAGE_SIZE
4096

$ adb shell "dumpsys SurfaceFlinger | head -n 40"
Build configuration: [sf PRESENT_TIME_OFFSET=0 FORCE_HWC_FOR_RBG_TO_YUV=1 MAX_VIRT_DISPLAY_DIM=4096 RUNNING_WITHOUT_SYNC_FRAMEWORK=0 NUM_FRAMEBUFFER_SURFACE_BUFFERS=3]
Display 4630946974975440531 (HWC display 0): port=147 pnpId=QCM screenPartStatus=UNSUPPORTED displayName=""
Device supports wide color: 1
ColorMode::NATIVE (0) / SRGB (7) / DISPLAY_P3 (9) / Current: DISPLAY_P3 (9)
Sync configuration: [using: EGL_ANDROID_native_fence_sync EGL_KHR_wait_sync]
（截断：HDR 事件列表较长，以设备实时输出为准）

$ adb shell "pm list features | grep -E 'vulkan|opengles'"
feature:android.hardware.opengles.aep
feature:android.hardware.vulkan.compute
feature:android.hardware.vulkan.level=1
feature:android.hardware.vulkan.version=4206592
feature:android.software.opengles.deqp.level=132645633
feature:android.software.vulkan.deqp.level=132645633
```

### 5.2 补充只读探测

```text
$ adb shell getprop ro.board.platform        -> sun
$ adb shell getprop ro.hardware.egl          -> adreno
$ adb shell getprop ro.hardware.vulkan       -> adreno
$ adb shell getprop ro.opengles.version      -> 196610   （OpenGL ES 3.2）
$ adb shell getprop ro.product.cpu.pagesize.max -> 16384
$ adb shell getprop ro.boot.hardware.cpu.pagesize -> 4096
$ adb shell getprop ro.product.build.no_bionic_page_size_macro -> true
$ adb shell dumpsys SurfaceFlinger | grep -E 'GLES:' ->
  GLES: Qualcomm, Adreno (TM) 830, OpenGL ES 3.2 V@0800.80 (GIT@7853d15211, I1594d2c915, 1783590945) (Date:07/09/26)
$ adb shell dumpsys gpu | grep -iE 'vulkanVersion|glesVersion' ->
  vulkanVersion = 4206592
  glesVersion = 196610
$ adb shell cmd gpu vkjson | grep -E 'deviceName|apiVersion|driverVersion' ->
  deviceName      : Adreno (TM) 830
  apiVersion      : 1.3.0（device，4206876）
  driverVersion   : 2150760528
$ adb shell dumpsys display | grep -oE 'supportedRefreshRates \[[^]]*\]' ->
  supportedRefreshRates [120.00001, 90.0, 60.000004, 30.000002]
$ adb shell wm size        -> Physical size: 1280x2800
$ adb shell wm density     -> Physical density: 560
$ adb shell getenforce     -> Enforcing
$ adb shell getprop ro.product.cpu.abilist -> arm64-v8a
$ adb shell cat /proc/meminfo | head -3 -> MemTotal: 15604716 kB / MemFree: 223264 kB / MemAvailable: 4718520 kB
```

### 5.3 Vulkan 扩展判定（`cmd gpu vkjson`，共 186 项）

| 扩展 | 是否存在 | 影响 |
| :--- | :--- | :--- |
| `VK_KHR_dynamic_rendering` | **有** | gfxstream Vulkan 零拷贝默认路径的硬件前提满足（W1 `M2-2` 需真机实测帧率/稳定性） |
| `VK_KHR_synchronization2` | **有** | 现代 Vulkan 同步路径可用 |
| `VK_ANDROID_external_memory_android_hardware_buffer`（AHB） | **有** | 零拷贝 AHB 导入可用 |
| `VK_KHR_external_memory_fd` / `VK_KHR_external_semaphore_fd` / `VK_KHR_external_fence_fd` | **有** | sync_fd 跨进程同步可用 |
| `VK_EXT_queue_family_foreign` | **有** | 外部队列族导入可用 |
| `VK_KHR_sampler_ycbcr_conversion` | **有** | YUV 采样转换可用 |
| `VK_EXT_swapchain_maintenance1` / `VK_KHR_present_id` / `VK_KHR_shared_presentable_image` | **有** | 呈现相关扩展齐全 |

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

> DEV-B 经无线调试采集：先 `adb pair <配对地址:配对端口> <6 位配对码>`，再 `adb connect <连接地址:连接端口>`，多设备并存时用 `adb -s <连接地址:连接端口> shell ...` 指定目标；配对地址与序列号不入库。

---

## 7. PR-B1 门禁输出（2026-12-27，构建机 Windows）

### 7.1 构建环境与产物

| 项 | 值 |
| :--- | :--- |
| JDK | Eclipse Adoptium 21.0.7（`JAVA_HOME` 指向 JDK 21） |
| Gradle | 9.5.0（本机缓存发行版；公开快照未含 `gradle-wrapper.jar`，故直接调用 `gradle`） |
| AGP / SDK / NDK | AGP 9.3.3 / `compileSdk 36` / NDK `30.0.16248370` |
| 构建方式 | 工程路径含非 ASCII 字符，AGP 路径检查拦截；通过系统 `subst` 映射为 ASCII 盘符后构建，**未修改 `gradle.properties` 等共享契约文件**，`local.properties` 未入库 |
| 产物 | `app/build/outputs/apk/qa/app-qa.apk`，`2.8 MiB`，SHA-256 `6422639c87e7822fe2fe36c3bb82f854623fda7118bb44d15abb2f1846d46985` |
| 原生库 | `lib/arm64-v8a/` 下 7 个 `.so`（`libphantom_binderd`、`gpuprobe`、`gpuslot`、`hw`、`init`、`jni`、`ulx`），本次构建重新编译 |

### 7.2 三项门禁结果

| 门禁 | 结论行 | 备注 |
| :--- | :--- | :--- |
| `tools/check_align.sh` | `ALIGN PASS: 15 ELF, all LOAD Align=0x4000`（`assets/` 15 个 Guest 程序）＋ `ALIGN PASS: 7 ELF, all LOAD Align=0x4000`（`lib/arm64-v8a/` 7 个 `.so`，先解包到临时目录再检） | 本机 Info-ZIP 对 APK 内 `lib/*` 通配匹配失败，故对解包出的 `.so` 单独复检；合计 22 个 ELF 全部 `0x4000` |
| `tools/redline_scan.sh` | `REDLINE PASS` | — |
| `tools/verify_prerelease.sh` | `PRERELEASE 结论：REVIEW（FAIL=0 BLOCKED=0）` | 3 项 `REVIEW` 均为仓库既有：检查2 疑似写死假数据 2 处（`binderd_test.c:666-667` 的 `dummy`）、检查5 硬编码秘密 9 处（`rootwalk_test.c` 的 `/etc/passwd` 测试用例等关键字命中）、检查5 `system/popen` 1 处（`props_test.c:180`）；与 `docs/PHASE1_HANDOVER.md` 的记录一致，本次仅新增文档，**无新增 REVIEW** |
| 宿主单测（`overlay_test` / `gpu_proto_test` / `backend_test`） | 未运行 | 本次未改动 `native/include/pc/*.h`，按计划书 §4.3 无需编跑 |

### 7.3 脱敏复查

- 文档中无设备序列号、无本机绝对路径、无配对地址与端口；`adb devices` 原始输出未入库。
- 未向 `wts112/phantomcore-public` 推送或提交任何内容；全部改动仅在 fork 的 `adapt/devbc-baseline` 分支。
