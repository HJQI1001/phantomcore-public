# PhantomCore

**PhantomCore** 是一个免 Root、开源的安卓虚拟机项目：Guest 进程直接运行在宿主机 Android 内核上，通过纯 C17 用户态「内核穿透」拦截层（interposer）完成系统调用拦截、用户态 Binder（`binderd`）、虚拟 PID、用户态 ELF 加载（ULX）、VFS 覆盖等能力，不依赖宿主 Root、KVM / Gunyah、`mount()` 或命名空间。

## 当前状态（2026-12-26，UTC+8）

**Phase 1（Seed MVP）已由 Owner 拍板签收（2026-12-26），并经 [PR #2](https://github.com/wts112/PhantomCore/pull/2) 将 `dev` 合入 `main`。脚本证据的缺口与口径差异见 [docs/PHASE1_HANDOVER.md](docs/PHASE1_HANDOVER.md) §2。**

| 项 | 值 | 核验 |
| :--- | :--- | :--- |
| 仓库 | `wts112/PhantomCore`（Private，默认分支 `main`） | GitHub 实测 |
| PR #2 | `release(phase1): merge Phase 1 Seed MVP (dev -> main)`，已合入，合入时间 2026-12-26 12:54:25（UTC+8） | GitHub 实测 |
| `main` HEAD | `91e844ac2a58cb6473cd33a9e962f6cc4174e287`（父提交 `30b89d84` 与 `1e76e522`） | GitHub 实测 |
| `dev` HEAD | `1e76e52227d26b2fc2c5ab065bad1a9ba15a2d23` | GitHub 实测 |
| 受控文件数 | `main` 与 `dev` 均为 138 个，且两边文件内容逐个一致 | GitHub 实测 |
| 终验 QA APK | `app-qa.apk`，5,730,288 字节，SHA-256 `232831996268e429940c39c517e2ca780703fa4b200015c01affce0d4fe15e75` | box 与主人 Mac 两处副本均实测一致 |
| 16KB 对齐 | APK 内 13 个自研 ELF（4 个 `lib/arm64-v8a/*.so` + 9 个 `assets/` Guest 程序）全部 `LOAD Align == 0x4000` | box 实测 `tools/check_align.sh`：`ALIGN PASS: 13 ELF` |
| 真机验收 | 基准机 iQOO Z6（`V2220A` / `PD2220` / `SM7325`，Android 14 / SDK 34，4KB 页）三轮独立验收 | 主人 Mac 证据目录已读取；脚本 `verdict.txt` 与「三轮全通过」的口径差异见交接文档第 2 节 |

Phase 1 交付基线是 **Guest 命令行基线**：`guest_init`（虚拟 PID 1）+ 镜像自带 `servicemanager` + `sh` / `service` / `dumpsys` + 独立 Binder 协议测试程序 + `pc_gfxdemo` 动态画面。`system_server` 与最小 Launcher 不在 Phase 1 验收门槛内。

> 注意：box 上的 `<repo-root>` 没有配置 git remote，本地 `HEAD` 仍是初始提交 `abf1898`，`git status` 显示大量未跟踪文件；但工作区 138 个文件的内容与远端 `dev`/`main` 逐个 blob 比对完全一致。详见 [docs/PHASE1_HANDOVER.md](docs/PHASE1_HANDOVER.md)。

## 仓库结构

以下按 `main` `91e844ac` 的实际文件树列出（138 个受控文件）：

```text
PhantomCore/
├── AGENTS.md                                  # Agent 入口：先读 SKILL.md，按需读 references
├── README.md                                  # 本文件
├── LICENSE                                    # MIT + NO CLAUDE License (MITNC-1.0)
├── NOTICE                                     # 第三方开源组件许可证声明
├── .gitignore
├── settings.gradle.kts                        # 工程设置，include(":app")
├── build.gradle.kts                           # AGP 9.3.3
├── gradle.properties
├── gradlew / gradlew.bat                      # Gradle Wrapper（Gradle 9.5.0）
├── gradle/wrapper/                            # gradle-wrapper.jar / .properties
├── app/
│   ├── build.gradle.kts                       # applicationId、qa 变体（debuggable）、CMake 接入、Guest 程序同步到 assets
│   └── src/main/
│       ├── AndroidManifest.xml                # MainActivity（Launcher）+ GuestService（前台服务 specialUse）
│       ├── java/io/github/shtouq/phantomcore/
│       │   ├── MainActivity.kt                # Start / Stop / Status、PPK 横幅、Guest 画面、Guest 命令输入与输出
│       │   ├── GuestService.kt                # 前台服务；启动 nativeLibraryDir/libphantom_init.so 监督进程
│       │   ├── RootfsInstaller.kt             # 校验 files/guest/rootfs 清单；部署 assets 内 9 个 Guest 程序
│       │   ├── PpkDetector.kt                 # PPK 双态判定（ppk_check.sh 回写 / App 40×90s 探测）
│       │   ├── CtlClient.kt                   # 经 libphantom_jni 访问监督进程 ctl.sock
│       │   └── GuestSurfaceView.kt            # Surface 回调，native 渲染线程取 fb memfd 上屏
│       ├── assets/                            # 9 个 Guest 程序：guest_init pc_gfxdemo pc_testservice pc_bindertest
│       │                                      #   t_exec t_exec_static t_syscall t_vpid pc_soak
│       └── res/values/strings.xml             # app_name = PhantomCore
├── native/
│   ├── CMakeLists.txt                         # 统一 -Wl,-z,max-page-size=16384
│   ├── cmake/exe_as_lib.cmake                 # 可执行文件以 lib*.so 命名输出
│   ├── include/pc/                            # pc_base / pc_sc / pc_vpid / pc_vpid_ops / pc_ulx / pc_binder_wire / pc_gfx / pc_ctl / pc_rootwalk
│   ├── common/                                # 页大小、日志、ctl 协议、memfd
│   ├── boot/                                  # 监督进程 phantom_init：探针、rlimit、ctl_server、属性、日志、诊断
│   ├── ulx/                                   # ARM64 用户态 ELF 加载器 phantom_ulx（含 trampoline、shebang）
│   ├── engine/                                # Seccomp-BPF、SIGSYS、fd 隐藏、路径、procfs、虚拟 selinuxfs、vpid、binder 客户端
│   ├── binderd/                               # 纯 C17 用户态 binderd
│   ├── guest/                                 # guest_init 与 Guest 测试程序源码
│   ├── jni/                                   # libphantom_jni（ctl 与 gfx）
│   └── host_tests/                            # 宿主机单测：filter / vpid / fb / binderd / rootwalk / props
├── tools/
│   ├── check_align.sh                         # 检查 APK 内自研 ELF 的 LOAD Align 是否为 0x4000
│   ├── redline_scan.sh                        # 红线静态扫描（硬编码页大小、io_uring、USER_NOTIF、mount、命名空间等）
│   ├── ppk_check.sh                           # 经 adb 判定 PPK 并回写 files/diag/ppk.json
│   ├── prepare_image.sh                       # 下载并裁剪 Android 14 ARM64 GSI，产出 rootfs.tar.zst
│   ├── push_image.sh                          # 经 run-as 把 rootfs 推入 App 私有目录
│   ├── closure.py                             # 镜像动态依赖闭包检查
│   └── ac/                                    # 开发侧验收脚本 ac01~ac08、ac_common.sh、gsh.sh（Guest 命令入口）
├── docs/
│   ├── PHASE1_PRD.md                          # Phase 1 需求清单 / 验收基准
│   ├── PHASE1_ARCH.md                         # Phase 1 技术方案
│   ├── USER_GUIDE.md                          # 使用说明（本次收尾新增，需经 PR 合入）
│   └── PHASE1_HANDOVER.md                     # Phase 1 收尾与交接（本次收尾新增，需经 PR 合入）
└── skills/
    └── android-userspace-vm-architect/
        ├── SKILL.md                           # 主控 Skill：硬件矩阵、红线、架构、分阶段顺序、编码规则 + 第 10 节手册索引
        └── references/
            ├── 01_arm64_abi_paging_kernel.md  # 模块 1：ARM64 ABI、内核代际、4KB/16KB 页
            ├── 02_bionic_linker64_apex_ulx.md # 模块 2：Bionic / linker64 / APEX / ULX
            ├── 03_boot_init_properties_storage.md # 模块 3：启动链、init、属性共享内存、分区存储
            ├── 04_binder_ipc_protocol.md      # 模块 4：Binder IPC 全协议栈（Android 13–17）
            ├── 05_art_zygote_system_services.md # 模块 5：ART / Zygote / AMS / WMS / DMS / PMS
            ├── 06_graphics_ahb_codec2_audio.md # 模块 6：图形、AHB 零拷贝、Codec2、音频
            ├── 07_security_selinux_seccomp_net.md # 模块 7：SELinux / Seccomp / 网络 / 硬件安全边界
            ├── 08_root_ksu_zygisk_overlayfs.md # 模块 8：KernelSU / Zygisk / 用户态 OverlayFS
            └── 09_consistency_oss_governance.md # 模块 9：环境一致性清单与开源治理
```

`USER_GUIDE.md` 与 `PHASE1_HANDOVER.md` 在本次收尾时写入 box 工作区，尚未提交到 GitHub。

## 已交付核心能力（Phase 1）

| 模块 | 能力 | 对应代码 |
| :--- | :--- | :--- |
| M1 宿主引导与环境探针 | 从 `nativeLibraryDir` 的 `libphantom_init.so` 启动监督进程；记录页大小、内核、memfd、Seccomp 等探针；PPK 双态检测与横幅提示 | `app/.../GuestService.kt`、`PpkDetector.kt`、`native/boot/`、`tools/ppk_check.sh` |
| M2 ARM64 ULX 加载器 | 在匿名内存加载动态 / 静态 ELF 与 `#!` 脚本，处理 `FD_CLOEXEC` 与引擎隐藏 fd | `native/ulx/`、`native/engine/fdcloak.c`、Guest 测试 `t_exec` / `t_exec_static` |
| M3 最小 Seccomp-BPF + SIGSYS | `SECCOMP_RET_TRAP` 拦截，SIGSYS 接管 libc 与内联 `svc` 两条路径 | `native/engine/seccomp_filter.c`、`sigsys.c`、`dispatch.c`、Guest 测试 `t_syscall` |
| M4 用户态 `binderd` | 同步事务、`BINDER_TYPE_FD`、oneway、嵌套回调、死亡通知 | `native/binderd/`、`native/engine/binder_client.c`、Guest `pc_testservice` / `pc_bindertest` |
| M5 虚拟 PID 表 | `vpid <-> host_pid` 双向翻译，`guest_init` 为虚拟 PID 1 | `native/engine/vpid.c`、Guest 测试 `t_vpid` |
| M6 基础 GPU Surface 上屏 | `pc_gfxdemo` 帧经共享帧缓冲由宿主 `SurfaceView` 渲染线程上屏，帧记录写入 `files/diag/frames.csv` | `native/guest/pc_gfxdemo.c`、`native/jni/jni_gfx.c`、`app/.../GuestSurfaceView.kt` |
| M7 命令行基线 | 受控 AOSP rootfs 内经 `guest_init` 启动 `servicemanager` 与 `sh`，App 内可输入 Guest 命令 | `native/guest/guest_init.c`、`native/boot/ctl_server.c`、`tools/prepare_image.sh`、`tools/push_image.sh` |
| 横切 | 运行时页大小、16KB 链接对齐、红线扫描、稳定性负载 `pc_soak` | `native/common/page.c`、`tools/check_align.sh`、`tools/redline_scan.sh`、`native/guest/pc_soak.c` |

## 快速构建、预发布校验与真机安装

以下命令均在仓库根目录执行。构建工具链版本以 `app/build.gradle.kts` 为准：AGP 9.3.3、Gradle 9.5.0、NDK `30.0.16248370`、CMake `3.31.6`、`compileSdk = 36`、`minSdk = 34`。box 上的 SDK 位于 `~/android-sdk/sdk`，JDK 17 位于 `~/android-sdk/jdk17`。

```bash
# 1. 构建验收用 qa 变体（debuggable=true，debug 签名）
export JAVA_HOME=~/android-sdk/jdk17
export ANDROID_HOME=~/android-sdk/sdk
./gradlew :app:assembleQa
# 产物：app/build/outputs/apk/qa/app-qa.apk
# 注意：重新构建会覆盖现有终验 APK，且产物哈希不保证与终验包一致；需要保留终验包时先复制出来。

# 2. 静态校验
bash tools/check_align.sh app/build/outputs/apk/qa/app-qa.apk   # 期望：ALIGN PASS: 13 ELF, all LOAD Align=0x4000
bash tools/redline_scan.sh                                     # 期望：REDLINE PASS
sha256sum app/build/outputs/apk/qa/app-qa.apk

# 3. 准备并推送受控 rootfs（prepare 在电脑上运行，不在手机上跑）
bash tools/prepare_image.sh image-work
bash tools/push_image.sh image-work        # 需先安装 APK，且设备已连接 adb

# 4. 安装与启动
adb install -r app/build/outputs/apk/qa/app-qa.apk
adb shell am start -n io.github.shtouq.phantomcore/.MainActivity
```

发布前 5 项检查脚本 `verify_prerelease.sh` 不在本仓库内，位于测试侧目录 `<external-qa-dir>/verify_prerelease.sh`（主人 Mac：`~/phantomcore-qa/qa-phantomcore/`）。该脚本的「检查 2」会对 3 处既定非缺陷命中报 FAIL，说明见交接文档。

详细安装、操作、验收命令与排查见 [docs/USER_GUIDE.md](docs/USER_GUIDE.md)。

## 文档导航

| 文档 | 内容 |
| :--- | :--- |
| [AGENTS.md](AGENTS.md) | Agent 入口与硬约束摘要 |
| [docs/PHASE1_PRD.md](docs/PHASE1_PRD.md) | Phase 1 需求、范围外事项 N-01~N-09、AC-01~AC-08 |
| [docs/PHASE1_ARCH.md](docs/PHASE1_ARCH.md) | Phase 1 技术方案、模块、验收对照表 |
| [docs/USER_GUIDE.md](docs/USER_GUIDE.md) | 使用说明：安装、启动、操作、验收命令、排查、卸载与回滚 |
| [docs/PHASE1_HANDOVER.md](docs/PHASE1_HANDOVER.md) | Phase 1 收尾与 Phase 2 交接：基线、做了什么、没做什么、坑与硬约束、回滚、下一步 |
| [skills/android-userspace-vm-architect/SKILL.md](skills/android-userspace-vm-architect/SKILL.md) | 主控 Skill |

## 如何挂载 Skill

Skill 遵循通用 Agent Skill（`SKILL.md`）规范，目录为 `android-userspace-vm-architect/`，内含 `SKILL.md` 与 `references/`。

| 工具 | 挂载方式 |
| :--- | :--- |
| **Claude Code** | 复制到项目级 `.claude/skills/android-userspace-vm-architect/`，或用户级 `~/.claude/skills/android-userspace-vm-architect/`。 |
| **Codex** | 复制到项目级 `.agents/skills/android-userspace-vm-architect/`，或用户级 `~/.agents/skills/android-userspace-vm-architect/`；同时保留仓库根目录的 `AGENTS.md`。 |
| **Cursor** | 复制到项目级 `.cursor/skills/android-userspace-vm-architect/`；也可以在 `.cursor/rules/` 中引用 `skills/android-userspace-vm-architect/SKILL.md`，并加一句：「严格遵守这份 Skill 里的红线和分阶段顺序，当前只做 Phase 1 Seed MVP（iQOO Z6 4KB 目标）」。 |
| **其他 Agent / 对话模型** | 把 `SKILL.md` 作为 `AGENTS.md` / `CLAUDE.md` 内容引用，需要写具体模块时再附上对应的 `references/0X_*.md`。 |

各工具的 Skill 目录约定可能随版本变化，以对应工具当前文档为准。无论哪种方式，都建议**只按需加载**用到的 `references/*.md`，避免单文件过长占满上下文。

可单独分发的 Skill 压缩包：`android-userspace-vm-architect.zip`（包含 `android-userspace-vm-architect/SKILL.md` 与 `android-userspace-vm-architect/references/01..09.md`）。

## 参考机型

| 档位 | 机型 | 系统 / SoC / GPU | 页大小 | 阶段 |
| :--- | :--- | :--- | :--- | :--- |
| 基准（Seed MVP） | iQOO Z6 | Android 14 / Snapdragon 778G / Adreno 642L | 4 KB | **Phase 1 唯一目标机（已验收）** |
| 旗舰 | 荣耀 Magic7 Pro | Android 17 / Snapdragon 8 Elite / Adreno 830 | 16 KB | Phase 2（未实测） |
| 老机下限 | OPPO R11 | PixelOS 17 / Snapdragon 660 / Adreno 512 | 4 KB | Phase 2（未实测） |

## 五阶段路线图

| 阶段 | 内容 | 状态 |
| :--- | :--- | :--- |
| **Phase 1 — 种子验证（Seed MVP）** | 盯死一台 4KB 基准机（iQOO Z6 Android 14）：ULX 加载器 + 最小 Seccomp-BPF + 纯 C17 `binderd` + 虚拟 PID 表 + 基础 GPU 上屏 + 点亮受控 AOSP 命令行基线。 | Owner 拍板签收（2026-12-26），脚本证据缺口与口径差异见 `docs/PHASE1_HANDOVER.md` §2 |
| Phase 2 — 多机硬件对齐 | 全面 16KB 动态页对齐（荣耀 Magic7 Pro）、`:gpu_probe` + gfxstream Vulkan AHB + GLES 兜底（OPPO R11）、Codec2 代理与外设 HAL。 | 未开始；进入前需项目所有者明确宣布 |
| Phase 3 — 夹层 KSU & 虚拟工作台 | 双协议 Supercall、宿主机控制台、用户态 OverlayFS + Whiteout + Zygisk 夹层、双态分区与虚拟 Fastboot/Recovery。 | 未开始 |
| Phase 4 — 双模式与隐身真后台 | 受控 DMS DisplayId 0 欺骗、多任务卡片与桌面快捷方式、OffscreenSink 热切换、空闲 SIGSTOP 冻结、宿主中文输入法（ComposingText）与通知/Intent 桥接。 | 未开始 |
| Phase 5 — 全栈一致性与社区化 | `/proc` & `NETLINK_ROUTE` 完整净化、编译期多态、GitHub Actions 自动化编译 16KB 对齐基础 AOSP 镜像与三机回归测试。 | 未开始 |

## 协作流程

1. 立项 / 需求：项目经理 shtouq —— 产出 [docs/PHASE1_PRD.md](docs/PHASE1_PRD.md)。
2. 技术方案设计：架构 shtouq —— 以需求清单为输入。
3. 独立验收：测试 shtouq —— 以需求清单第 5 节 AC-01 ~ AC-08 为基准。
4. 跨阶段 / 停工交接：文档 shtouq。

## 仓库与安全红线

- `wts112/phantomcore-vault` 为人类专用仓库，任何 Agent 严禁访问、读取或修改。
- 未经项目所有者明确要求，不得把未脱敏内容推送到 `wts112/phantomcore-public`。
- 不依赖宿主 Root、KVM / Gunyah、`mount()`、Linux 命名空间、加载 `.ko` / KPM。
- 仓库内严禁提交任何厂商提取的闭源 `.so`、固件或 GMS 资产；严禁提交密钥、keystore、`.env` 等秘密文件。
- `AGENTS.md` 仍写「当前阶段：只做 Phase 1」，进入 Phase 2 前需项目所有者明确宣布，本次未修改该文件。

## 开源合规

- 本项目自研核心引擎、宿主机 App 与文档采用 [MIT + NO CLAUDE License (MITNC-1.0)](LICENSE)（`LicenseRef-MITNC-1.0`，Source-Available 定制协议，非 OSI 标准开源协议；由 Owner 于 2026-12-26 拍板自 Apache-2.0 切换，Phase 1/2 历史归档文档保留当时基线记录）。
- 第三方组件（`gfxstream` Apache-2.0、`rutabaga_gfx` BSD-3-Clause、`Mesa`/`libdrm` MIT、Gradle Wrapper Apache-2.0）继续沿用各自原始上游许可证，详见 [NOTICE](NOTICE) 与 [third_party/README.md](third_party/README.md)。
- GPLv2 工具（如处理 ext4 镜像的 e2fsprogs）必须编译为独立 CLI 子进程，经进程边界调用。`tools/prepare_image.sh` 调用系统 `debugfs`，不链接进引擎。
- 仓库内严禁提交任何厂商提取的闭源 `.so`、固件或 GMS 资产。
