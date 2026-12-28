# PhantomCore

**PhantomCore** 是一个免 Root 的安卓用户态虚拟机项目：Guest 进程直接运行在宿主机 Android 内核上，通过纯 C17 用户态「内核穿透」拦截层（interposer）实现系统调用拦截、纯 C17 `binderd`、虚拟 PID 表、ARM64 用户态 ELF 加载器（ULX）、用户态多层 OverlayFS、AHB 零拷贝图形管线、离屏渲染槽（`OffscreenSink`）、空闲冻结与融合多任务/输入法/通知桥接，不依赖宿主 Root、KVM / Gunyah、`mount()` 或 Linux 命名空间。

## 当前状态（2026-12-28，UTC+8）

- **Phase 1（Seed MVP）**：已由 Owner 签收并合入 `main`（`de3f8b00be219dc915cdd0240270862d340de520`）。
- **Phase 2 ~ Phase 4**：已在基准机 **`DEV-A`（iQOO Z6）** 闭环收口并合入 `dev`（见各阶段报告）。
- **Phase 5**：`M5-0`（`/proc` / `uname` 净化、`SO_PEERCRED`、`NETLINK_ROUTE`）、`M5-1`（编译期多态 `pc_build_poly.h`）、`M5-2`（免费 GitHub Actions `16KB` 镜像流水线、默认 `pc.gvisor=false`、`:gpu_slot` `120Hz` 丢帧优化清零）均已合入 `dev`（`95154b8dccc9b15e428022d92f888ec37ec717d9`，PR #49）；当前处于 **`M5-3a`**（社区配置解耦、三机回归编排与文档同步），下一步进入 `M5-3b` 全量 `DEV-A` 防退化闭环。

| 项 | 值 |
| :--- | :--- |
| 主私有仓库 | `wts112/PhantomCore`（Private） |
| `main` 基线 | `de3f8b00be219dc915cdd0240270862d340de520`（Phase 1 签收基线） |
| `dev` 最新基线 | `95154b8dccc9b15e428022d92f888ec37ec717d9`（含 PR #43 ~ PR #49） |
| 默认 APK 特性 | `pc.gvisor=false`（默认剔除 `libphantom_gvisor.so`，`39` 个自研 ELF 全部 `LOAD Align == 0x4000`，零宿主 `ptrace`）；`-Ppc.gvisor=true` 可按需打入可选 `gVisor systrap` 后端（`40` ELF） |
| `DEV-A` `120Hz` 实测（PR #49） | `pc_gfxdemo --sec 60 --fps 120`：`7051` 帧、**`0` 丢帧（`0.0%`）**、`avg_fps=117.52`、`csv_fps=117.58`、`crc_bad=0`、`zero_copy=true`、`cpu_copy_bytes=0` |
| 许可证 | 自研代码采用 [MIT + NO CLAUDE License (MITNC-1.0)](LICENSE)；第三方组件保留上游协议，详见 [NOTICE](NOTICE) |

> `DEV-B`（荣耀 Magic7 Pro）与 `DEV-C`（OPPO R11）已完成只读基线采集（见 [docs/devices/DEV_B_C_BASELINE.md](docs/devices/DEV_B_C_BASELINE.md)），运行时验收项仍诚实标记为 **`BLOCKED`**，绝不以模拟器或 4KB 结果冒充 16KB 签收。

## 仓库结构

```text
PhantomCore/
├── .github/workflows/
│   ├── build-rootfs-16k.yml              # 免费 Actions 拉取官方 Android 15 16KB GSI + 裁剪 + 16KB 门禁 + 4KB 负例守卫
│   ├── ci-symbols.yml                    # DWARF 符号归档流水线
│   └── crash-symbolize.yml               # 按 gitCommitSha 符号化崩溃包
├── AGENTS.md                             # Agent 入口与硬约束（Phase 1–5 现状）
├── README.md                             # 本文件
├── LICENSE / NOTICE                      # MITNC-1.0 与第三方上游许可证声明
├── build.gradle.kts / settings.gradle.kts / gradle.properties / gradlew
├── app/
│   ├── build.gradle.kts                  # AGP 9.3.3、compileSdk=36、minSdk=34、pc.gvisor/pc.polySeed 开关、profiles 打包
│   └── src/
│       ├── main/java/io/github/shtouq/phantomcore/
│       │   ├── MainActivity.kt / GuestService.kt / GuestSurfaceView.kt / RootfsInstaller.kt / PpkDetector.kt / CtlClient.kt
│       │   ├── DisplayPaceController.kt / GpuBackend.kt / GpuProbeService.kt / GpuSlotService.kt / HwBridgeService.kt
│       │   ├── PhoneInjectionAnalyzer.kt / RecoveryManager.kt / SafeMode.kt
│       │   ├── probe/                    # PhantomAppComponentFactory、QuirksMatcher
│       │   ├── ksu/                      # KsuConsoleActivity、KsuRepository、ModuleInstaller
│       │   ├── clone/                    # HostSystemCloner（免 Root 本机克隆）
│       │   ├── diag/                     # CrashReportBundle、GuestStopReceiver、ScopedFileProvider
│       │   ├── fusion/                   # FusionAppActivity、FusionSessionStore、FusionShortcutManager
│       │   └── bridge/                   # GuestBridgeController、GuestImeBridgeView
│       ├── debug/java/.../QaActionHook.kt    # 仅 debug/qa 源集编译的验收钩子
│       └── release/java/.../QaActionHook.kt  # release 空实现（剥离 QA 动作）
├── native/
│   ├── CMakeLists.txt                    # C17、-mbranch-protection=standard、16KB 对齐与多态头文件生成
│   ├── include/pc/                       # 自然对齐 ABI 头文件（禁用 packed）
│   ├── common/                           # 页大小、日志、ctl 协议、memfd / pc_shm 回落
│   ├── boot/                             # 监督进程 phantom_init：探针、后端矩阵、生命周期冻结、融合表、诊断
│   ├── ulx/                              # ARM64 用户态 ELF 加载器 phantom_ulx
│   ├── engine/                           # Seccomp-BPF、SIGSYS、fdcloak、procfs/proc_sanitize、net_filter、overlay、ksu_trap、meta_hook、vpid
│   ├── binderd/                          # 纯 C17 用户态 binderd
│   ├── gpu/                              # :gpu_probe 与 :gpu_slot（三槽 AHB 零拷贝、GLES 3.0 指令流、gfxstream Vulkan 挂钩）
│   ├── hw/                               # :hw_bridge（Codec2、AAudio、传感器、触控、IME、通知/Intent 桥接）
│   ├── jni/                              # libphantom_jni（ctl 与渲染消费者）
│   ├── workbench/                        # 虚拟分区 Sidecar WAL DB / Sparse / EROFS / Recovery 离线库
│   ├── guest/                            # guest_init、pc_gfxdemo、pc_soak 及各专项测试程序
│   └── host_tests/                       # 22 个宿主机 C17 单测（macOS 可直跑 20 个，Linux 额外含 rootwalk/props）
├── profiles/
│   ├── device-quirks.json                # MIT 声明式怪癖规则（QuirksMatcher.kt 运行时读取）
│   ├── mem_tier/                         # low_6g / balanced_8g / flagship_12g 内存档位调优配置
│   └── gpu_quirks/                       # adreno_5xx / adreno_6xx_7xx_8xx / mali_legacy GPU 怪癖表
├── recipes/
│   ├── android14_4k_gsi.json             # 4KB 基准镜像配方（DEV-A / DEV-C）
│   └── android15_16k_gsi.json            # 16KB 页大小无关官方 GSI 配方（DEV-B / CI）
├── third_party/                          # gfxstream / rutabaga_gfx / Mesa / 可选 gVisor 最小补丁与说明
├── tools/
│   ├── validate_profiles.py              # 零依赖配置 schema、规则覆盖、配方约束与文档断链校验器
│   ├── prepare_image.sh / push_image.sh / closure.py / scan_rootfs_align.py
│   ├── gen_poly_header.py                # 编译期多态种子生成器（Gradle + CMake 同源）
│   ├── check_align.sh / redline_scan.sh / verify_prerelease.sh / verify_prerelease.allow
│   ├── build_third_party_gpu.sh / build_gvisor.sh / archive_symbols.sh / symbolize_crash.py
│   ├── ppk_check.sh / make_media_vectors.sh
│   ├── ac/                               # ac01~ac08、ac_common.sh、gsh.sh
│   └── qa/                               # common.sh、verify_ac02.sh、verify_ac08.sh、replay_h01/h02.sh、run_matrix.sh
├── docs/                                 # Phase 1~5 PRD / ARCH / DEV-A 报告、USER_GUIDE、DEV_B_C_BASELINE
└── skills/android-userspace-vm-architect/ # 主控 Skill 与 9 份深度参考手册
```

## 快速构建、校验与回归

构建工具链：JDK **21**（源码/字节码目标为 **Java 17**）、Gradle `9.5.0`、AGP `9.3.3`、NDK `30.0.16248370`、CMake `3.31.6`、`compileSdk = 36`、`minSdk = 34`、`arm64-v8a`。

```bash
export JAVA_HOME=/path/to/jdk21
export ANDROID_HOME=/path/to/android-sdk

# 1. 默认构建（pc.gvisor=false，39 ELF，零宿主 ptrace）
./gradlew :app:assembleQa :app:assembleRelease

# 可选：显式打包 gVisor systrap 后端（40 ELF）或指定编译期多态种子
./gradlew :app:assembleRelease -Ppc.gvisor=true
./gradlew :app:assembleQa -Ppc.polySeed=my-repro-seed

# 2. 静态门禁与配置/文档校验
python3 tools/validate_profiles.py --check-docs --self-test
bash tools/check_align.sh app/build/outputs/apk/qa/app-qa.apk
bash tools/redline_scan.sh
bash tools/verify_prerelease.sh

# 3. 统一三机回归编排（自动脱敏，零序列号、零宿主机绝对路径）
bash tools/qa/run_matrix.sh --device-tag DEV-A --mode quick --out ~/phantomcore-qa/matrix_dev_a
# 全量回归（含 1800s pc_soak 与 20 轮冷启）：
bash tools/qa/run_matrix.sh --device-tag DEV-A --mode full --out ~/phantomcore-qa/matrix_dev_a_full
```

> 说明：`syncGuestAssets` 在构建时会将最新编译的 Guest 程序写入 `app/src/main/assets/`；提交前请按工作流还原/清理未跟踪的同步产物，避免把构建产物混入代码提交。

详细安装、配方镜像准备、操作与排查见 [docs/USER_GUIDE.md](docs/USER_GUIDE.md)。

## 参考机型与基线实况

依据 [docs/devices/DEV_B_C_BASELINE.md](docs/devices/DEV_B_C_BASELINE.md) W0 只读真机采集与 `DEV-A` 实测：

| 档位 | 机型 | 系统 / 内核 / SoC / GPU | 页大小 | 推荐内存档位 | 当前状态 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `DEV-A` 基准机 | iQOO Z6（`V2220A`） | Android 14（SDK 34）/ `5.4.281` / `SM7325` / Adreno 642L | `4096` | `balanced_8g` | Phase 1–4 闭环；Phase 5 `M5-0`~`M5-2` 已过 |
| `DEV-B` 旗舰机 | 荣耀 Magic7 Pro（`PTP-AN10`） | Android 17（SDK 37）/ `6.6.118` / `sun`（8 Elite）/ Adreno 830 | 运行 `4096`（`pagesize.max=16384`） | `flagship_12g` | 基线已采；运行时验收 **`BLOCKED`** |
| `DEV-C` 老机下限 | OPPO R11（`R11`） | PixelOS 17（SDK 37）/ `4.19.325` / `sdm660` / Adreno 512 | `4096` | `low_6g` | 基线已采；运行时验收 **`BLOCKED`** |

## 五阶段路线图

| 阶段 | 核心内容 | 状态 |
| :--- | :--- | :--- |
| Phase 1 — Seed MVP | ULX 加载器、最小 Seccomp-BPF + SIGSYS、纯 C17 `binderd`、虚拟 PID 表、基础 GPU 上屏与命令行基线 | 已签收并合入 `main` |
| Phase 2 — 多机硬件对齐 | 16KB 对齐、BTI/PAC、`pc_shm` 回落、`:gpu_probe` + gfxstream Vulkan / GLES AHB 零拷贝、Codec2 / AAudio / 传感器 / 触控 | `DEV-A` 已闭环（[报告](docs/PHASE2_DEV_A_REPORT.md)） |
| Phase 3 — 夹层 KSU & 虚拟工作台 | 能力探针、多后端矩阵、用户态 OverlayFS、协议级 KernelSU、Zygisk v4 harness、WAL/DB 虚拟分区与 Recovery v3、脱敏崩溃排错 | `DEV-A` 已闭环（[报告](docs/PHASE3_DEV_A_REPORT.md)） |
| Phase 4 — 双模式与隐身真后台 | `OffscreenSink`、空闲 `SIGSTOP`/`SIGCONT` 冻结、融合会话（`displayId=0`）、独立多任务卡片与快捷方式、中文 IME 与通知/Intent 桥接 | `DEV-A` 已闭环（[报告](docs/PHASE4_DEV_A_REPORT.md)） |
| Phase 5 — 全栈一致性、多态与社区化 | `/proc` / `uname` 净化、`SO_PEERCRED` / `NETLINK_ROUTE`、编译期多态、免费 16KB GSI CI、默认 `pc.gvisor=false`、`120Hz` 零丢帧优化、配置解耦与 `run_matrix.sh` | `M5-0`~`M5-2` 已合入 `dev`；`M5-3a` 推进中 |

## 文档导航

| 文档 | 内容 |
| :--- | :--- |
| [AGENTS.md](AGENTS.md) | Agent 必读入口、当前阶段与硬约束 |
| [docs/USER_GUIDE.md](docs/USER_GUIDE.md) | 安装、配方镜像准备、构建开关、验收与排查指南 |
| [docs/PHASE5_PRD.md](docs/PHASE5_PRD.md) / [docs/PHASE5_ARCH.md](docs/PHASE5_ARCH.md) | Phase 5 需求、架构与 `AC-501` ~ `AC-508` |
| [docs/PHASE4_PRD.md](docs/PHASE4_PRD.md) / [docs/PHASE4_ARCH.md](docs/PHASE4_ARCH.md) / [docs/PHASE4_DEV_A_REPORT.md](docs/PHASE4_DEV_A_REPORT.md) | Phase 4 需求、架构与 `DEV-A` 验收报告 |
| [docs/PHASE3_PRD.md](docs/PHASE3_PRD.md) / [docs/PHASE3_ARCH.md](docs/PHASE3_ARCH.md) / [docs/PHASE3_DEV_A_REPORT.md](docs/PHASE3_DEV_A_REPORT.md) | Phase 3 需求、架构与 `DEV-A` 验收报告 |
| [docs/PHASE2_PRD.md](docs/PHASE2_PRD.md) / [docs/PHASE2_ARCH.md](docs/PHASE2_ARCH.md) / [docs/PHASE2_DEV_A_REPORT.md](docs/PHASE2_DEV_A_REPORT.md) | Phase 2 需求、架构与 `DEV-A` 验收报告 |
| [docs/PHASE1_PRD.md](docs/PHASE1_PRD.md) / [docs/PHASE1_ARCH.md](docs/PHASE1_ARCH.md) / [docs/PHASE1_HANDOVER.md](docs/PHASE1_HANDOVER.md) | Phase 1 历史归档与交接 |
| [docs/devices/DEV_B_C_BASELINE.md](docs/devices/DEV_B_C_BASELINE.md) | `DEV-B` / `DEV-C` W0 只读基线采集 |
| [third_party/README.md](third_party/README.md) | 第三方上游提交、裁剪补丁与可复现构建说明 |
| [skills/android-userspace-vm-architect/SKILL.md](skills/android-userspace-vm-architect/SKILL.md) | 主控 Skill 与参考手册索引 |

## 仓库隔离与开源合规

- `wts112/phantomcore-vault` 为人类专用仓库，任何 Agent 严禁访问、读取或修改。
- 未经 Owner 明确授权，禁止推送 `wts112/phantomcore-public`。
- 严禁在源码、文档、APK、CI 产物或证据包中写入本机绝对路径、设备序列号、密钥/凭据或厂商闭源资产。
- 自研代码遵循 [MIT + NO CLAUDE License (MITNC-1.0)](LICENSE)；第三方组件遵循 [NOTICE](NOTICE) 所列上游许可证；GPLv2 工具（如 `e2fsprogs`/`debugfs`）仅作为独立 CLI 子进程经进程边界调用。
