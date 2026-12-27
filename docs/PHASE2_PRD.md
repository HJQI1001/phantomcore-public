# PhantomCore Phase 2（多机硬件对齐）需求清单

| 项 | 内容 |
| :--- | :--- |
| 项目 | PhantomCore —— 免 Root 内核穿透安卓虚拟机 |
| 阶段 | Phase 2：多机硬件对齐（对应 Phase 1 PRD 范围外事项 N-01 / N-02 / N-03） |
| 版本 | `v1.0` |
| 状态 | **v1.0 已拍板（2026-12-26）**：Owner 已锁定第 8 节 q1 / q2 / q3（q1 远端真机验收模式；q2 = B；q3 = B），可交「架构 shtouq」设计 |
| 日期 | 2026-12-26（UTC+8） |
| 目标机 | DEV-A iQOO Z6（4KB，防退化基准）、DEV-B 荣耀 Magic7 Pro（16KB）、DEV-C OPPO R11（Adreno 512，老机下限），详见第 3 节 |
| 编写 | 项目经理 shtouq（立项 / 需求） |
| 交接对象 | 「架构 shtouq」（技术方案设计）、「测试 shtouq」（独立验收基准） |
| 依据 | `docs/PHASE1_PRD.md`、`docs/PHASE1_ARCH.md`、`docs/PHASE1_HANDOVER.md`、`README.md`、`AGENTS.md`、`skills/android-userspace-vm-architect/SKILL.md`（第 1–9 节红线与分阶段顺序）、`references/01_arm64_abi_paging_kernel.md`、`references/06_graphics_ahb_codec2_audio.md` |
| 上游基线 | `main` `de3f8b00be219dc915cdd0240270862d340de520`（PR #3 合入）；`dev` `5f54b84ab7da68ef92eba8ec1ec7d0d06b9bf2b9`（PR #4 同步）；两分支 tree SHA 一致（`360d7a21…aef4`）。Phase 1 终验 QA APK `app-qa.apk`：5,730,288 字节，SHA-256 `232831996268e429940c39c517e2ca780703fa4b200015c01affce0d4fe15e75`。Phase 1 受控 rootfs `rootfs.tar.zst` SHA-256 `6fefa86b61af34f1242cf4a5916a77fe3fc3a2b002c2141a7159ba22b4eb936a` |
| Phase 1 签收口径 | Phase 1（Seed MVP）已由 Owner 拍板签收（2026-12-26）；脚本证据的缺口与口径差异见 `docs/PHASE1_HANDOVER.md` §2 |

> 路径约定：本文档只使用仓库相对路径（`<repo-root>/...`）与用户目录相对路径（`~/phantomcore-dev/...`、`~/phantomcore-qa/...`），不写入任何本机绝对路径（G4 零泄密）。

---

## 1. 目标与定位

### 1.1 要解决的核心问题

Phase 1 只在**单一 4KB 基准机 iQOO Z6** 上证明了免 Root 内核穿透主链路可用（命令行基线）。Phase 2 要把这条主链路扩展到**三档真实硬件**，回答三个问题：

1. **16KB 页（N-01）**：在 16KB 页旗舰（DEV-B 荣耀 Magic7 Pro / Android 17）上，Phase 1 主链路能否不改行为地启动、加载、通信与上屏？Phase 1 只做了两个「留口」（运行时 `sysconf(_SC_PAGESIZE)` 与 `-Wl,-z,max-page-size=16384`，自研 ELF 13/13 `LOAD Align == 0x4000`），**留口不等于已完成 16KB 适配**，且从未在 16KB 真机上运行过。
2. **多 GPU（N-02）**：在 Vulkan 能力完整的 Adreno 830 / 642L 上走 gfxstream Vulkan + AHardwareBuffer 零拷贝主路径；在老旧 Adreno 512（DEV-C OPPO R11）上由独立 `:gpu_probe` 探测并自动降级到原生 GLES 指令流转发，保证画面持续上屏。
3. **媒体与基础外设（N-03）**：建立 Codec2 解码代理与最小基础外设 HAL，使 Guest 能使用宿主硬件视频解码、基础音频播放、基础传感器与触控输入，而不是退回 CPU 软解或完全没有外设。

同时收口 Phase 1 遗留的验收脚本与工程卫生问题（M2-4），让 Phase 2 的验收结论不再出现「脚本判定与实际现象不一致」。

### 1.2 阶段定位

- Phase 2 的交付基线仍是 **Phase 1 命令行基线**（`guest_init` 虚拟 PID 1 + 镜像自带 `servicemanager` + `sh` / `service` / `dumpsys` + 独立 Binder 协议测试 + `pc_gfxdemo` 动态画面），在三台机器上都要成立，并在其上叠加图形双后端与媒体 / 外设最小能力。
- Phase 2 **不**引入 `system_server`、`zygote64`、完整 Android Framework、Launcher / SystemUI 或商业 App 兼容（属后续阶段）。

### 1.3 退出判据

同时满足以下条件，Phase 2 才可提交 Owner 签收：

1. 第 5 节 AC-201 ~ AC-212 全部在其指定真机上实测通过，并附证据；AC-208 / AC-209 按 q2 锁定的 M2-3 集合（Codec2 解码代理 + 基础音频输出 + 基础传感器 + 基础触控）验收，其中 HEVC 为推荐项，不作必选门槛。
2. DEV-A（iQOO Z6）Phase 1 全量回归（AC-211）无退化。
3. DEV-B、DEV-C 的结论必须来自**真机**，按 q1 锁定的远端验收模式由 `qi` 在真机上执行并回传原始证据；模拟器、兼容模式或 4KB 设备上的结果只能作为开发自测，不能替代真机验收（见第 6 节风险 R2-01）。
4. G1–G8 闸门（第 4.2 节）全部通过；PR 经 Muse 审阅通过后再合入。
5. 最终签收以 Owner 拍板为准；若存在脚本结论与人工复核结论差异，按 Phase 1 交接文档的做法双轨记录，不得只写「全通过」。

---

## 2. 使用者与使用场景

| 角色 | 使用场景 |
| :--- | :--- |
| 项目所有者（shtouq） | 已拍板第 8 节 q1 / q2 / q3；在本地 DEV-A 上完成防退化基线；协调朋友处的 DEV-B / DEV-C 远端验收，并按验收表核对回传证据。 |
| 开发 / 架构 Agent（架构 shtouq 等） | 以本清单为输入做 Phase 2 技术方案与实现，遵守 SKILL.md 红线与第 4 节范围边界。 |
| 测试 Agent（测试 shtouq） | 以第 5 节 AC-201 ~ AC-212 为独立验收基准，负责 DEV-A 本地实测，并复核远端 `qi` 回传的 DEV-B / DEV-C 原始证据。 |
| 远端真机执行方（`qi`，经 `work` → Muse 转发派单） | 在朋友处的 DEV-B、DEV-C 上执行硬件基线采集与实测验收，回传原始证据（日志、截图 / 录屏、诊断文件、哈希）。 |
| 文档 Agent（文档 shtouq） | 跨阶段 / 停工时更新交接文档。 |

典型场景：同一 APK 分别装到 DEV-A / DEV-B / DEV-C → 打开宿主 App → 探针记录本机页大小与 GPU 能力 → 点击「启动」→ Guest 命令行基线就绪 → `pc_gfxdemo` 经本机选定的图形后端（gfxstream Vulkan AHB 或 GLES 兜底）持续上屏 → 运行媒体 / 外设测试程序 → 按 AC 表留证。

---

## 3. 目标硬件测试矩阵

只列出现有文档已确认的设备信息；文档未给出的参数一律标「待真机接入后实测采集」，不做推断。

| 编号 | 档位 | 机型 | 已确认型号 / 代号 | 系统 | SoC / GPU | 页大小 | 文档记载的关键约束 | 当前实测状态 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| DEV-A | 基准（Seed MVP） | iQOO Z6 | `V2220A` / `PD2220` / `SM7325` | Android 14 / SDK 34；内核 `5.4.281-qgki-gbfef221370b4` | Snapdragon 778G / Adreno 642L | 4 KB（`PAGE_SIZE=4096` 实测） | OriginOS 后台管理；PPK 默认限制 | **Phase 1 已三轮真机验收并由 Owner 签收**；Phase 2 作为防退化基准 |
| DEV-B | 旗舰 | 荣耀 Magic7 Pro | 待真机接入后实测采集 | Android 17（文档记载）；SDK、内核版本、构建号待真机接入后实测采集 | Snapdragon 8 Elite / Adreno 830 | 16 KB（文档记载，待真机 `getconf PAGE_SIZE` 实测确认） | 严格 16KB ELF 对齐、ARMv9 PAC/BTI、PPK 与 MagicOS 激进后台查杀、Vulkan + AHB 零拷贝主路径 | **未实测**；真机位于项目所有者朋友处，按 q1 经 `work` → Muse 转发 `qi` 远端采集基线并实测 |
| DEV-C | 老机下限 | OPPO R11 | 待真机接入后实测采集 | PixelOS 17（文档记载）；SDK、内核版本、构建号待真机接入后实测采集 | Snapdragon 660 / Adreno 512 | 4 KB（文档记载，待真机实测确认） | 老厂商内核（文档记载为 4.4/4.14 级）：无 `io_uring`、无 `SECCOMP_RET_USER_NOTIF`，`memfd_create` 可能缺失；Vulkan 扩展不全，须 GLES 兜底；内存紧张 | **未实测**；真机位于项目所有者朋友处，按 q1 经 `work` → Muse 转发 `qi` 远端采集基线并实测；是否已刷 PixelOS 17 待远端采集确认 |

**验收执行方式（q1 已拍板）**：DEV-A 在本地执行防退化基线；DEV-B、DEV-C 由 `work` → Muse 转发给 `qi` 远端执行真机硬件基线采集与实测验收，并回传原始证据。顺序为：DEV-A 本地防退化基线 → 远端派单（Muse → `qi`）执行 DEV-B 与 DEV-C 实测并回传原始证据。

每台新接入真机在首轮测试前必须采集并留档（写入该机证据目录 `meta.txt`）：`ro.product.model`、`ro.build.version.release` / `ro.build.version.sdk`、`uname -r`、`getconf PAGE_SIZE`、`ro.soc.model` 或等效 SoC 标识、GPU 渲染器字符串与 Vulkan 版本 / 关键扩展、总内存、`run-as` 是否可用、PPK 状态。采集结果与上表文档记载不一致时，以实测为准并回报项目经理 shtouq 评估是否调整验收口径。

---

## 4. Phase 2 功能范围（In Scope）

### M2-1（N-01）：16KB 页设备全量适配与真机回归

**起点**：Phase 1 自研 ELF 13/13 `LOAD Align == 0x4000`（`tools/check_align.sh` 输出 `ALIGN PASS: 13 ELF, all LOAD Align=0x4000`）；运行时页大小已存入 `g_pc_host_page_size`。

- **运行时页大小贯穿全链路**：所有 `mmap` / `munmap` / `mprotect` 的地址与长度、共享内存 RingBuffer、`binderd` 事务缓冲 `memfd`、帧缓冲共享区、ELF 段映射，统一按运行时 `sysconf(_SC_PAGESIZE)` 对齐（`PC_PAGE_ALIGN_UP` 等）；在 16KB 设备上必须得到 16384，在 4KB 设备上得到 4096。
- **ULX 加载器 16KB 适配**：ULX 在匿名内存映射目标 ELF 与 `linker64` 时，按宿主页大小满足 `p_vaddr % page_size == p_offset % page_size`；段尾保护、`.bss` 清零、`mprotect(PROT_READ | PROT_EXEC)`（必要时带 `PROT_BTI`）的边界按宿主页大小计算；`auxv` 中 `AT_PAGESZ` 等于运行时页大小；trampoline 搬迁不踩踏加载器自身地址空间。
- **ARMv9 PAC/BTI**：DEV-B 上 ULX trampoline、SIGSYS 信号处理与上下文切换不得破坏 PAC 签名返回链，间接跳转目标满足 BTI 要求；不得出现由此导致的 `SIGSEGV` / `SIGILL` / `SIGBUS`。
- **受控 rootfs 的 ELF 对齐门禁**：Phase 1 rootfs 来自官方 Android 14 GSI 裁剪，其中预编译二进制在 Phase 1 按 AC-08 口径豁免 16KB 对齐检查。16KB 宿主无法直接 `mmap` 4KB 对齐且 RX/RW 段跨 16KB 边界的 ELF。Phase 2 须在导入 / 启动期扫描 rootfs 内全部 ELF 的 `PT_LOAD` `p_align`，输出清单；对不满足 16KB 对齐且命令行基线必需的二进制，给出处理方案（由架构 shtouq 设计：门禁拦截并明确报错，或离线重排 ELF 段），**不得静默崩溃**。自编 16KB 对齐 AOSP 镜像的 CI 自动化属 Phase 5（N-08），不在本阶段。
- **16KB 兼容性开发自测**：开发阶段可使用支持 16KB 页的模拟器或内核启动参数做自测，但只作开发辅助。
- **DEV-A 无退化**：16KB 适配改动不得改变 DEV-A 上 Phase 1 的行为与指标。

### M2-2（N-02）：多 GPU 适配（`gpu_probe`、gfxstream Vulkan AHB 与 GLES 兜底）

- **独立 `:gpu_probe` 探测进程**：GPU 能力探测只在独立进程中进行，主 App 进程不初始化 Vulkan / EGL 做探测；探测进程崩溃不得影响宿主 UI。探测结果（Vulkan 版本、`VK_KHR_timeline_semaphore`、`VK_KHR_dynamic_rendering`、`VK_ANDROID_external_memory_android_hardware_buffer` 等关键扩展、GLES 版本、EGL AHB 导入能力）写入诊断文件，并记录最终选定的后端及原因。
- **主路径：gfxstream Vulkan + AHB 零拷贝**（目标 DEV-A Adreno 642L、DEV-B Adreno 830）：独立 `:gpu_slot` 宿主进程运行 gfxstream，基于宿主原生 Vulkan 与 AHB 外部内存；帧经 `AHardwareBuffer_sendHandleToUnixSocket` / `recvHandleFromUnixSocket` 传递，配合 acquire fence 显式同步；宿主经 Vulkan 或 EGLImage 导入后贴到 `SurfaceView` / `TextureView`。
- **兜底路径：原生 GLES 指令流转发**（目标 DEV-C Adreno 512）：`gpu_probe` 检测到关键 Vulkan 扩展或 AHB 导入能力缺失时，自动切换到 GLES 指令流转发后端，由宿主原生 GLES 驱动执行并渲染；除非 GPU 驱动完全不可用，不回落 CPU SwiftShader / LLVMpipe；若确实回落，必须在诊断文件中显式记录。
- **后端选择可复现**：同一设备多次启动选择同一后端；提供仅用于测试的强制后端开关（便于在 DEV-A 上验证 GLES 兜底路径本身可用），默认关闭。
- **与 Phase 1 上屏路径的兼容与演进边界**：Phase 1 路径为 `pc_gfxdemo` → 共享内存帧缓冲 → `GuestSurfaceView` 渲染线程，诊断输出 `files/diag/frames.csv`。Phase 2 中 `pc_gfxdemo` 仍是画面来源与防假帧判据（720×1280，递增帧号 + 单调时间戳 + 移动动画条）；新后端接入后，`frames.csv` 的字段与统计口径须保持可被 Phase 1 AC-06 统计方式读取，或提供等价统计输出。是否保留 Phase 1 共享内存路径作为第三级兜底，由架构 shtouq 在方案中给出并说明理由。Phase 2 不要求真实 Android UI、`surfaceflinger` 或 Guest 多窗口。
- **图形身份字符串净化**（`GL_VENDOR` / `GL_RENDERER`、Vulkan 设备名去除 `gfxstream` / `VirtIO` 等字样）服务于 Phase 5 环境一致性（N-07），Phase 2 不作为验收门槛，也不提前实现。

### M2-3（N-03）：Codec2 媒体编解码代理与基础外设 HAL

Phase 1 PRD 将 N-03 定义为「Codec2 代理、Camera / GNSS / RIL / Wi-Fi / Sensors / Bluetooth 等外设 HAL」。Phase 2 只纳入**最小可用集合**，其余外设明确排除（见第 4.1 节）。以下最小集合已由 Owner 拍板锁定为 **q2 = B**：Codec2 解码代理（H.264 必选，HEVC 推荐）+ 基础音频输出 + 基础传感器（加速度计 / 陀螺仪）+ 基础触控。

| 子项 | Phase 2 纳入（q2 = B 已锁定） | 边界 |
| :--- | :--- | :--- |
| M2-3a Codec2 解码代理 | Guest 侧注册代理 Codec2 解码组件，把 H.264（必选）与 HEVC（推荐）码流经共享内存交给宿主，由宿主 `MediaCodec` 硬件解码，输出 AHB / YUV 帧回传 Guest；宿主硬件解码不可用时回落软解并显式记录 | 只做**解码**；编码、AV1、DRM 内容不做；Phase 2 无 Framework，验证对象是命令行 / 原生测试程序，不是 Guest App 播放器 |
| M2-3b 基础音频输出 | Guest 测试程序输出 PCM，经共享内存环转发到宿主 AAudio 播放 | 只做播放；麦克风采集、通话双向、低延迟 MMAP 独占模式不作为门槛 |
| M2-3c 基础传感器 | 转发宿主加速度计、陀螺仪数据到 Guest 测试程序 | 只做数据转发；传感器微抖动、电池信息同步等一致性处理属 Phase 5 |
| M2-3d 基础触控输入 | 宿主 `SurfaceView` 上的触摸事件转发为 Guest 输入事件，坐标映射正确 | 只做触摸；宿主中文输入法、通知 / Intent 桥接属 Phase 4（N-06） |

- 所有媒体 / 外设通道使用 Unix socket + 共享内存（`memfd`，失败回落 `O_TMPFILE` 或已 unlink 私有临时文件），缓冲区按运行时页大小对齐；转发的 FD 及时关闭，防止 `EMFILE`。
- 不依赖 `mount()`、命名空间、宿主 Root；不向仓库提交厂商闭源 `.so`、固件或 GMS 资产。

### M2-4：Phase 1 遗留脚本 / 工程卫生收口

轻量收口项，**与 M2-1 ~ M2-3 功能开发解耦**，单独提交、单独验证，不改变引擎运行行为：

| 编号 | 遗留问题（来源：`docs/PHASE1_HANDOVER.md` §2.2、§2.3、§4.1、§4.5） | 收口要求 |
| :--- | :--- | :--- |
| H-01 | AC-02 负对照：`neg_direct_exec.txt` 实际为 `dynamic 0/100`、`static exit=126`、`summary FAIL failed=4`、`__RC=1`，直接执行确实被拒，但脚本因输出无字面 `Permission denied` 判 FAIL | 负对照判定改为依据退出码 / 测试程序自身 `summary` 与成功次数，不再依赖字面字符串；用 Phase 1 原始证据回放，判定应为「负对照成立」 |
| H-02 | AC-08：R1 `txn_failed == 0` 检查取到空值判 FAIL，而 soak 汇总本身为 `txn_ok=180000 txn_failed=0` | 修正 `txn_failed` 取值来源；取不到值时判为「取值失败」并显式报错，不得当作 0，也不得静默 FAIL；用 R1 原始证据回放应为 PASS |
| H-03 | `verify_prerelease.sh` 不在仓库内，且无豁免名单，3 处既定非缺陷（`native/include/pc/pc_gfx.h:33`、`native/host_tests/binderd_test.c:571`、`native/host_tests/props_test.c:154`）导致三轮 PRERELEASE 均 FAIL | 脚本归入仓库 `tools/`，附带按「文件 + 行内容」精确匹配的豁免名单，仅豁免上述 3 处；新增命中仍须 FAIL；其余 REVIEW 项保留人工裁定 |
| H-04 | 主人 Mac `~/phantomcore-dev/` 缺 `rootfs.tar.zst.sha256`，直接运行 `tools/push_image.sh` 会在 `sha256sum -c` 处失败 | `tools/push_image.sh` 在校验文件缺失时给出明确错误与生成方法，或文档写明生成命令；不改变校验本身 |
| H-05 | `README.md` 路线图表格 Phase 1 行仍写「已完成终验签收」（Muse 复审遗留 P2） | 对齐为「Owner 拍板签收（2026-12-26），脚本证据缺口与口径差异见 `docs/PHASE1_HANDOVER.md` §2」；只改这一处措辞 |
| H-06 | box 工作区 git 元数据滞后（无 remote，HEAD 停在 `abf1898`，源码多为 untracked） | 仅在 Owner 同意后，先整库备份再对齐；**禁止** `git reset --hard` / `git clean`；不属于代码改动 |

**安排（q3 = B 已拍板）**：M2-4（H-01 ~ H-06）单独先开一个轻量 PR 合入 `dev`，经 Muse 审阅通过后合入，再推进 Phase 2 功能 PR。

### 4.1 明确不做什么（Out of Scope / 红线）

| 编号 | 不做的内容 | 归属 |
| :--- | :--- | :--- |
| X-01 | `system_server`、`zygote64`、完整 Android Framework、Launcher / SystemUI、商业 App 兼容 | 后续阶段 |
| X-02 | 软件夹层 KernelSU（双协议 Supercall、宿主机控制台）、用户态 OverlayFS / Whiteout、Zygisk 夹层 | Phase 3（N-04） |
| X-03 | 双态分区、虚拟 Fastboot / Recovery、A/B 槽与回滚 | Phase 3（N-05） |
| X-04 | Coherence 融合模式、多任务卡片与桌面快捷方式、按应用「隐身真后台」、OffscreenSink、空闲 SIGSTOP 冻结、宿主输入法 / 通知 / Intent 桥接；多开编排 | Phase 4（N-06） |
| X-05 | 全量 `/proc` & `NETLINK_ROUTE` 反检测与环境一致性净化、图形身份字符串净化 | Phase 5（N-07） |
| X-06 | 编译期多态、GitHub Actions 自动编译 16KB 对齐 AOSP 镜像、自动化三机回归 | Phase 5（N-08） |
| X-07 | Camera / GNSS / RIL / Wi-Fi / Bluetooth 外设 HAL；音频采集与通话；视频编码 | 不纳入 Phase 2 最小集合（q2 = B 已锁定；如需变更须 Owner 重新拍板并更新本文档） |
| X-08 | 公开发布与脱敏流程、关闭 `debuggable` 的正式发布变体、对外公开发布 | 需 Owner 单独授权 |
| X-09 | 宿主 Root、KVM / Gunyah、`mount()`、命名空间、加载 `.ko` / KPM | 永不（N-09 红线） |

### 4.2 闸门与仓库隔离红线（G1–G8）

| 闸门 | Phase 2 要求 |
| :--- | :--- |
| G1 16KB / ABI | 不硬编码 `4096` / `PAGE_SIZE`；自研产物 `LOAD Align == 0x4000`；`AT_PAGESZ` 等于运行时页大小；不破坏 `x18`，信号边界 `sp` 16 字节对齐；PAC/BTI 安全 |
| G2 老核免 Root | 不依赖宿主 Root、KVM / Gunyah、`mount()`、命名空间、`.ko` / KPM；不在可写 App 数据目录 `execve()`；不使用 zpoline 等 `execmod` 技术；兼容 DEV-C 老内核 |
| G3 并发 / FD | 共享核心不用 `io_uring` 与 `SECCOMP_RET_USER_NOTIF`，兜底用 `SECCOMP_RET_TRAP`；`RLIMIT_NOFILE` 提升到硬上限；转发 FD 及时关闭，无 `EMFILE` |
| G4 零泄密 | 仓库与文档不写入本机用户目录或 box 工作区的绝对路径（以斜杠开头的本机路径前缀）；不提交密钥、keystore、`.env`；不提交厂商闭源 `.so`、固件、GMS |
| G5 范围 | 只做第 4 节 M2-1 ~ M2-4；不提前实现第 4.1 节内容；新增需求回到项目经理 shtouq 立项 |
| G6 许可证 | 核心引擎与宿主 App 保持宽松协议；GPLv2 工具编译为独立 CLI，经进程边界调用；gfxstream / ANGLE / Mesa 等第三方依赖引入前核对许可证并记录 |
| G7 真实验收 | 日志成功不等于真成功；每项附真机证据；脚本结论与人工复核结论有差异时双轨记录 |
| G8 工程卫生 | 提交带 `Agent-Role:` / `Task-ID:` trailer；PR 提交后交 work 转 Muse 审阅，通过后再合入；`main` 合入后同步回 `dev` |

仓库隔离：`wts112/phantomcore-vault` 为人类专用仓库，任何 Agent 严禁访问、读取或修改；未经 Owner 明确要求，不得向 `wts112/phantomcore-public` 推送任何内容。Phase 2 全部工作只在私有主仓 `wts112/PhantomCore` 进行。

---

## 5. 可量化验收标准（测试 shtouq 独立验收基准）

**通用规则**

- 每项必须附真机实测证据（`adb` 输出、logcat、诊断文件、截图 / 录屏、单测结果），注明设备编号（DEV-A / DEV-B / DEV-C）、实测型号、系统版本、内核、页大小、被测 APK 的 SHA-256、代码 commit 与测试时间（UTC+8）。
- 三台机器使用**同一个** Phase 2 QA APK；验收构建保持 `debuggable=true`，`/proc/<pid>` 核验统一经 `adb shell run-as <host_pkg>` 执行（先确认该机未禁用 `run-as`）。
- 日志显示成功但现象不符，按不通过处理；真机未接入或远端证据未回传导致无法执行的项记为 **BLOCKED**，不得记为 PASS。
- **远端验收（q1）**：DEV-B、DEV-C 的实测由 `qi` 执行；派单须附同一 Phase 2 QA APK（含 SHA-256）、对应 commit、验收步骤与证据目录要求；回传的原始证据由测试 shtouq 复核，复核结论与 `qi` 结论不一致时双轨记录。
- 证据目录建议：`~/phantomcore-qa/phase2_<设备>_<日期>_r<轮次>/`。
- 下表阈值为**需求侧草案**；标注「待架构确认」的阈值由架构 shtouq 在技术方案中确认或提出调整，最终由 Owner 拍板锁死（沿用 Phase 1 做法）。

| 编号 | 对应模块 | 目标真机 | 前置条件 | 量化通过门槛 | 实测取证方式 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| AC-201 | M2-1 静态对齐与页大小红线 | 构建机 + 三机 | Phase 2 QA APK 已构建 | APK 内全部自研 ELF（含 Phase 2 新增的 `:gpu_probe` / `:gpu_slot` / 媒体与外设相关产物）`LOAD Align == 0x4000`，`tools/check_align.sh` 输出 `ALIGN PASS` 且计数等于自研 ELF 总数；`tools/redline_scan.sh` 输出 `REDLINE PASS`，无未登记的硬编码 `4096` / `0x1000` / `PAGE_SIZE`，零 `io_uring` / `SECCOMP_RET_USER_NOTIF` / `execmod` / `mount(` / 命名空间依赖 | `tools/check_align.sh <apk>`、`readelf -lW` 逐个产物、`tools/redline_scan.sh` 输出原文 |
| AC-202 | M2-1 rootfs ELF 对齐门禁 | DEV-B（清单生成可在构建机） | rootfs 已部署 | 输出 rootfs 内全部 ELF 的 `PT_LOAD` `p_align` 清单；命令行基线启动链上的每个 ELF 要么 `p_align >= 16384`，要么已被既定处理方案处理；DEV-B 启动过程中无因对齐导致的加载失败、`SIGSEGV` / `SIGBUS`，无 SELinux `execmem` 拒绝；若存在无法处理的二进制，必须明确报错并记为不通过，不得静默崩溃 | 对齐清单文件、`adb logcat -b all -d \| grep -E 'avc:.*(execmem\|execute)'`、Guest 启动日志 |
| AC-203 | M2-1 16KB 运行时主链路 | DEV-B | DEV-B 真机接入；PPK 已解除；`getconf PAGE_SIZE` 实测为 16384 | 探针记录页大小 = 16384；ULX 动态 / 静态 ELF 各连续 100 次加载成功率 100%，`#!` 脚本可递归执行；`AT_PAGESZ` = 16384；`service list` 可查且全程无 `libbinder` `abort()`；Guest 内 `guest_init` 为 PID 1；连续冷启动 20 次成功 ≥ 19 次，单次 ≤ 30 秒；全程无 PAC/BTI 相关 `SIGSEGV` / `SIGILL` / `SIGBUS`，无宿主 Root | `adb shell getconf PAGE_SIZE`、`files/diag/probe.json`、复用 `tools/ac/ac01.sh` ~ `ac05.sh`、`ac07.sh` 在 DEV-B 上的输出、tombstone / crash logcat |
| AC-204 | M2-1 16KB 稳定性 | DEV-B | AC-203 通过 | 周期负载（Binder 事务 + `pc_gfxdemo` 动态帧 + 定时子进程 spawn/exit）连续运行 ≥ 30 分钟（1800 秒），无崩溃、无 `EMFILE`、无被 PPK / LMKD 查杀；`txn_failed == 0`（取值必须非空）；PSS 增长记录在案 | 复用 `tools/ac/ac08.sh`（soak 不得 `SKIP_SOAK=1`）、`soak_timeseries.csv`、`pc_soak` 汇总 |
| AC-205 | M2-2 `gpu_probe` 探测与后端选择 | DEV-A、DEV-B、DEV-C | Phase 2 QA APK 已安装 | 探测只发生在独立 `:gpu_probe` 进程；三机各连续启动 10 次，后端选择结果 10/10 一致；DEV-A、DEV-B 选择 gfxstream Vulkan AHB 主路径（若实测不支持须记录原因并回报）；DEV-C 在关键扩展缺失时自动选择 GLES 兜底；人为使探测进程崩溃（测试开关）时宿主 UI 不崩溃；诊断文件记录探测结果、选定后端与原因 | `adb shell ps -A \| grep gpu_probe`、`gpu_probe` 诊断文件、10 次启动记录、崩溃注入前后 logcat |
| AC-206 | M2-2 主路径上屏（gfxstream Vulkan AHB） | DEV-A、DEV-B | AC-205 通过且选定主路径 | `pc_gfxdemo` 画面连续 60 秒无崩溃 / 黑屏 / 明显花屏；10s / 30s / 60s 截图像素哈希持续变化；平均帧率 ≥ 30fps、任一秒 ≥ 24fps、最大帧间隔 ≤ 500ms；`frames.csv`（或等价输出）`crc_bad == 0`；Surface 销毁重建后帧记录继续增长且不清空；诊断记录确认帧经 AHB 句柄传递（零拷贝路径），而非 CPU 像素拷贝 | `adb exec-out screencap -p` 三次截图及哈希、帧统计输出、后端诊断日志、Surface 重建前后记录、录屏 |
| AC-207 | M2-2 GLES 兜底上屏 | DEV-C（必测）；DEV-A（用强制后端开关复测兜底路径） | AC-205 通过 | DEV-C 自动进入 GLES 兜底；DEV-C 与 DEV-A 强制兜底两种情况下，`pc_gfxdemo` 连续 60 秒无崩溃 / 黑屏 / 明显花屏，截图哈希持续变化；DEV-C 帧率门槛：平均 ≥ 24fps、任一秒 ≥ 18fps、最大帧间隔 ≤ 500ms（待架构确认）；DEV-A 强制兜底沿用 AC-206 门槛；未回落 CPU SwiftShader，若回落须显式记录并说明原因 | 同 AC-206，另附后端选择记录证明为 GLES 兜底 |
| AC-208 | M2-3a Codec2 解码代理 | DEV-A（必测）；DEV-B、DEV-C（远端 `qi` 实测并回传证据） | 准备固定测试码流：H.264 1280×720，≥ 30 秒（必选）；HEVC 同规格（推荐项，完成则记录结果，未完成不单独判不通过） | 代理组件在 Guest 侧可枚举；完整解码测试码流，输出帧数 = 码流帧数，逐帧校验和与参考解码结果一致（或逐帧比对差异为 0）；解码走宿主硬件解码器，诊断记录解码器名称与「硬件 / 软件」标记；禁用宿主硬件解码时回落软解且结果正确、有显式记录；连续解码 10 分钟无崩溃、无 FD 泄漏（前后 FD 数差值 = 0） | Guest 测试程序输出、解码器诊断记录、逐帧校验和文件、FD 计数前后对比、测试码流 SHA-256 |
| AC-209 | M2-3b / c / d 基础外设 HAL（q2 = B 锁定：基础音频输出 + 基础传感器（加速度计 / 陀螺仪）+ 基础触控，三项均为必选） | DEV-A（必测）；DEV-B、DEV-C（远端 `qi` 实测并回传证据） | M2-3b / c / d 已实现 | 音频输出：Guest 播放固定 PCM（如 48kHz 双声道，≥ 10 秒），宿主实际出声，Guest 写入帧数 = 宿主播放帧数，underrun = 0（待架构确认）；传感器：加速度计与陀螺仪各连续采集 ≥ 30 秒，Guest 收到的样本与宿主同期读数一致（同一时间窗样本序列可对应），采样率 ≥ 50Hz（待架构确认）；触控：在画面四角与中心各点击 ≥ 5 次、完成 ≥ 5 次滑动，Guest 收到的坐标与注入坐标映射误差 ≤ 2 像素（待架构确认），事件无丢失、无重复；各通道结束前后 FD 差值 = 0 | Guest 测试程序日志、宿主侧对照日志、录屏（音频出声）、点击坐标对照表 |
| AC-210 | M2-4 遗留脚本 / 工程卫生收口 | 构建机 + DEV-A | Phase 1 原始证据可读取 | H-01：用 Phase 1 R3 `neg_direct_exec.txt` 回放，负对照判定为成立；H-02：用 R1 soak 证据回放，`txn_failed` 判定为 PASS，人为清空取值时显式报「取值失败」；H-03：`verify_prerelease.sh` 已在仓库 `tools/` 内，对 Phase 1 基线运行时 3 处既定豁免不再计 FAIL，人为加入新的占位命中时仍 FAIL；H-04：缺 `rootfs.tar.zst.sha256` 时给出明确错误与生成方法；H-05：README 对应措辞已对齐且只改该处；M2-4 提交不包含引擎行为改动 | 回放命令与输出、`git diff --stat` 改动清单、脚本退出码 |
| AC-211 | 横切：DEV-A 全量防退化回归 | DEV-A | Phase 2 候选 APK；PPK 已解除 | 在 DEV-A 上重跑 Phase 1 AC-01 ~ AC-08 全部项目，沿用 `docs/PHASE1_PRD.md` 第 5 节原门槛，全部通过：AC-06 平均 ≥ 30fps、任一秒 ≥ 24fps、最大帧间隔 ≤ 500ms；AC-07 连续冷启动 20 次成功 ≥ 19 次、单次 ≤ 30 秒；AC-08 含 1800 秒 soak（不得 `SKIP_SOAK=1`）；AC-02 负对照、AC-08 `txn_failed` 使用 M2-4 修正后的判定；探针页大小 = 4096 | `tools/ac/ac01.sh` ~ `ac08.sh` 全套输出、verdict、截图、soak 记录、与 Phase 1 终验数据的对照表 |
| AC-212 | 横切：红线、范围与零泄密 | 构建机 + 三机 | Phase 2 候选分支 | 三台机器全程 `Uid != 0`，引擎可执行文件位于 `nativeLibraryDir`；源码与产物无 `io_uring` / `SECCOMP_RET_USER_NOTIF` 依赖；`git ls-files` 与源码中无 Phase 3–5 占位目录或实现（ksu / zygisk / overlayfs / fastboot / recovery / coherence 等）；对 Phase 2 新增与修改文件执行本机绝对路径扫描（检查项同 G4），结果 0 命中；无密钥、厂商闭源 `.so`、固件、GMS；未访问 `phantomcore-vault`，未推送 `phantomcore-public`；提交带 `Agent-Role:` / `Task-ID:` trailer | 红线扫描输出、`git ls-files`、`git log --format=full` trailer 检查、路径 grep 输出、`/proc/<pid>/status` 的 Uid |

**覆盖关系**：M2-1 → AC-201 ~ AC-204；M2-2 → AC-205 ~ AC-207；M2-3 → AC-208 ~ AC-209；M2-4 → AC-210；防退化 → AC-211；红线 → AC-212。DEV-B / DEV-C 在完成各自专项后，也应执行 Phase 1 AC-01 ~ AC-05、AC-07 的同等检查作为该机基线，结果并入对应 AC 证据目录。

---

## 6. 前置依赖、风险与可逆退路

**免费优先**：唯一推荐路线是继续使用开源工具链（Android NDK / SDK、CMake、`adb`、AOSP 源码、gfxstream / Mesa / ANGLE 等开源图形组件），不需要付费服务或绑卡。风险：① 第三方图形组件依赖体积与许可证需核对；② DEV-B / DEV-C 在朋友处，依赖远端派单与证据回传，链路中断时相关验收只能 BLOCKED；③ 老机驱动问题可能消耗较多调试轮次。退路均为可逆的分层降级，不引入付费依赖。

### 6.1 前置依赖

| 编号 | 依赖 | 说明 | 责任 |
| :--- | :--- | :--- | :--- |
| D2-01 | DEV-B、DEV-C 远端真机验收 | 两台真机位于项目所有者朋友处（q1 已确认）；需 `work` → Muse 转发 `qi` 派单，`qi` 侧具备 ADB 接入条件；DEV-C 是否已刷 PixelOS 17 由远端基线采集确认 | 项目所有者协调；`qi` 执行 |
| D2-02 | 各机 PPK 解除与后台白名单 | 沿用 Phase 1 D-02 命令；MagicOS 后台查杀需额外确认白名单 | 项目所有者 |
| D2-03 | 各机 `run-as` 可用 | 验收依赖 `run-as` 读取 `/proc/<pid>` | 测试侧接入时确认 |
| D2-04 | Phase 1 原始验收证据 | M2-4 回放需要 Phase 1 R1 / R3 证据目录（`~/phantomcore-qa/`） | 项目所有者 / 测试侧 |
| D2-05 | 固定媒体测试码流 | AC-208 需要固定 H.264（及 HEVC）测试码流与参考解码结果 | 开发侧准备，测试侧记录 SHA-256 |

### 6.2 关键风险与可逆退路

| 编号 | 风险 | 影响 | 可逆退路 / 分层降级 |
| :--- | :--- | :--- | :--- |
| R2-01 | DEV-B / DEV-C 远端验收链路受阻（派单未送达、远端 ADB 不可用、原始证据回传不全） | M2-1 等 DEV-B / DEV-C 项无法真机验收 | 开发期用 16KB 模拟器 / 内核参数自测；真机项记 BLOCKED，不以模拟器结果签收；可先推进 M2-2 / M2-3 在 DEV-A 上的开发 |
| R2-02 | Phase 1 rootfs 中官方 GSI 预编译二进制为 4KB 对齐，16KB 宿主无法加载 | DEV-B 命令行基线起不来 | 先出门禁清单定位具体二进制；优先对命令行基线必需的少量二进制做离线 ELF 段重排；仍不行则评估替换为自编 16KB 对齐版本；自编完整 16KB AOSP 镜像留给 Phase 5 |
| R2-03 | DEV-C OPPO R11 内核或 GPU 驱动过老（`memfd_create` 缺失、Vulkan 扩展不全、EGL AHB 导入不可用） | 引擎启动失败或 GLES 兜底也无法经 AHB 上屏 | 共享内存回落 `O_TMPFILE` / 已 unlink 私有临时文件；图形按「gfxstream Vulkan AHB → GLES 兜底 → 保留 Phase 1 共享内存帧缓冲路径」分层降级；CPU SwiftShader 仅作最后手段并显式记录 |
| R2-04 | gfxstream / ANGLE / Mesa 引入导致编译体积、依赖与许可证复杂度膨胀 | APK 体积增大、构建变慢、许可证风险 | 引入前记录依赖清单、体积增量与许可证；只编译 ARM64 所需组件；若集成成本过高，架构方案中评估缩小 gfxstream 使用范围，保留 Phase 1 上屏路径兜底 |
| R2-05 | 16KB 适配改动引起 DEV-A 退化 | Phase 1 已签收能力受损 | 每个 Phase 2 PR 在 DEV-A 上跑 Phase 1 回归冒烟；AC-211 全量回归不过不合入；保留 Phase 1 终验 APK（SHA-256 `23283199…15e75`）作为回滚对照 |
| R2-06 | 范围蔓延到完整外设或 Phase 3–5 | 延误多机硬件对齐 | 以第 4.1 节为准；M2-3 最小集合已锁定为 q2 = B；新增需求回到项目经理 shtouq 立项 |

---

## 7. 下游交接约定

| 环节 | 角色 | 输入 | 输出 / 约定 |
| :--- | :--- | :--- | :--- |
| 上游 | 项目经理 shtouq | 项目所有者需求、Phase 1 交接文档 | 本需求清单；维护任务清单与进度；范围变更统一回到此处 |
| 下游设计 | 架构 shtouq | 本文档（v1.0 已拍板，q1 / q2 / q3 已锁定）+ `SKILL.md` + 按需 `references/01`、`references/06` | Phase 2 技术方案：16KB 适配点清单与 rootfs 对齐门禁方案、`gpu_probe` / `:gpu_slot` 双后端设计、与 Phase 1 上屏路径的兼容方案、Codec2 与基础外设通道设计、第三方依赖与许可证清单、确认第 5 节「待架构确认」阈值 |
| 下游验收 | 测试 shtouq | 本文档第 5 节 AC-201 ~ AC-212 + 架构方案 | DEV-A 本地逐项真机实测并附证据；复核远端 `qi` 回传的 DEV-B / DEV-C 原始证据；不合格项打回上一环并写明失败项与证据；同一项打回两次仍不过，停下来交 Owner 拍板 |
| PR 审阅 | work → Muse | 每个 Phase 2 PR | 按 G1–G8 审阅；通过后再合入 `main` 并同步 `dev` |
| 远端真机验收 | work → Muse → `qi` | q1 派单：同一 Phase 2 QA APK 与 SHA-256、commit、DEV-B / DEV-C 基线采集清单与对应 AC 步骤 | 在 DEV-B、DEV-C 真机上采集基线并实测，回传原始证据 |
| 文档交接 | 文档 shtouq | 跨阶段 / 停工时的进度与产物 | 更新交接文档 |

最终拍板权在项目所有者。

---

## 8. Owner 拍板结论（q1 / q2 / q3，2026-12-26 已锁定）

| 编号 | 问题 | 最终拍板结论 |
| :--- | :--- | :--- |
| q1 | DEV-B（荣耀 Magic7 Pro）、DEV-C（OPPO R11）真机验收方式与顺序 | **远端真机验收模式**：DEV-B 与 DEV-C 位于项目所有者朋友处，通过 `work` → Muse 转发给 `qi` 执行真机硬件基线采集与实测验收。验收顺序：**DEV-A 本地防退化基线 → 远端派单（Muse → `qi`）执行 DEV-B 与 DEV-C 实测并回传原始证据**。DEV-B / DEV-C 结论必须来自真机原始证据，回传证据由测试 shtouq 复核。 |
| q2 | M2-3 外设 HAL 的最小范围 | **B**：Codec2 解码代理（H.264 必选，HEVC 推荐）+ 基础音频输出 + 基础传感器（加速度计 / 陀螺仪）+ 基础触控。AC-208 / AC-209 按此集合验收；麦克风采集不纳入。 |
| q3 | Phase 1 遗留验收脚本 / 工程卫生收口（M2-4）的安排 | **B**：M2-4（Phase 1 遗留 6 项脚本 / 文档卫生，H-01 ~ H-06）单独先开一个轻量 PR 合入 `dev`，经 Muse 审阅通过后合入，再推进 Phase 2 功能 PR。 |
