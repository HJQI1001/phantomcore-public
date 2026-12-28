# PhantomCore Phase 5（全栈一致性、编译期多态、16KB CI 镜像与社区化）需求清单

| 项 | 内容 |
| :--- | :--- |
| 项目 | PhantomCore —— 免 Root 内核穿透安卓虚拟机 |
| 阶段 | Phase 5：全量 `/proc` 与 `uname` 净化、`SO_PEERCRED` / `NETLINK_ROUTE` 规范化、编译期多态（`pc_build_poly.h`）、免费 GitHub Actions 16KB 基础镜像流水线、社区配置解耦与三机回归编排、Issue #33 遗留收口 |
| 版本 | `v1.0` |
| 状态 | **v1.0 草案（预采推荐项 `q5-1 = A`、`q5-2 = A`、`q5-3 = A`，待 Owner 与 Muse 审阅拍板）**，详见第 8 节 |
| 日期 | 2026-12-28（UTC+8） |
| 目标机 | `DEV-A` iQOO Z6（4KB，主验收与防退化基准）、`DEV-B` 荣耀 Magic7 Pro（16KB，远端待接入 `BLOCKED`）、`DEV-C` OPPO R11（4KB 老核下限，远端待接入 `BLOCKED`） |
| 依据 | `docs/PHASE4_PRD.md`、`docs/PHASE4_ARCH.md`、`docs/PHASE4_DEV_A_REPORT.md`、`skills/android-userspace-vm-architect/references/07_security_selinux_seccomp_net.md`、`references/09_consistency_oss_governance.md`、`LICENSE`（`MITNC-1.0`）、`NOTICE` |
| 上游基线 | `dev` `5247be19a65095e19d855bb7af274a9041f231e2`（PR #34 ~ PR #42 已合入，Phase 4 `DEV-A` 正式闭环）；`main` `de3f8b00be219dc915cdd0240270862d340de520`（Phase 1 签收基线）。脱敏公开仓快照 `wts112/phantomcore-public@6f5a0d9c33ce5ab50a4dc0fa0d4582e37ff22867`。QA APK 基线 `app-qa.apk`：`12,930,543` 字节，SHA-256 `a37978791912aa2da0fd226e61223d0ae484149cff4ca5769613da08fee64e30`；Release 未签名 APK 基线：`11,433,449` 字节，SHA-256 `308cbbdf2c471a8b7b2b9897a9452d8b451f558519b7d1f3fe8b5e94b71864e2` |

> 路径约定：本文档仅使用仓库相对路径与 `~/phantomcore-dev/`、`~/phantomcore-qa/`，不含任何本机绝对路径或设备序列号（G4 零泄密）。

---

## 1. 目标与定位

### 1.1 要解决的核心问题

Phase 1 ~ Phase 4 已在 `DEV-A` 跑通 ULX 加载器、Seccomp-BPF/SIGSYS、`binderd`、虚拟 PID 表、Vulkan/GLES 零拷贝、`OffscreenSink`、空闲 `SIGSTOP`/`SIGCONT` 冻结、融合多任务卡片/快捷方式与中文输入法/通知/受控 Intent 桥接，并完成 `1800s` `pc_soak` + `20` 次真实前后台切换全量回归。

Phase 5 聚焦**全栈一致性、抗静态特征固化、可复现 16KB 镜像 CI 与开源社区协作收口**，解决四大问题：

1. **底层可观测面一致性与网络/凭据隔离（`M5-0`）**：补齐 `/proc`（`mounts`、`mountinfo`、`maps`、`net/unix`、`net/arp`、`cmdline`、`version`）与 `uname()` 净化，修正 `SO_PEERCRED` 凭据翻译，建立 `NETLINK_ROUTE` 结构校验与规范化过滤器并禁止 Guest 监听 `127.0.0.1:5037/5555`（按 `q5-1 = A` 严守 `X-405` 红线，不隐藏宿主真实 VPN `tun0`）。
2. **编译期多态化（`M5-1`）**：通过构建期生成头文件 `pc_build_poly.h` 参数化运行时 IPC 魔数、Socket 文件名、Cloaked FD 偏移与内部环境变量，消除固定二进制特征，同时严格锁定磁盘持久化格式魔数以保障跨构建升级兼容。
3. **免费 16KB 基础镜像 CI 与 Issue #33 遗留收口（`M5-2`）**：新增免费 GitHub Actions 流水线 `build-rootfs-16k.yml`（拉取官方 Android 15+ ARM64 16KB GSI → 裁剪 → `scan_rootfs_align.py` 16KB 门禁 → 闭包与 `SHA256SUMS` 归档，附 4KB 负例守卫）；同步落实 `q5-3 = A`，将 Release 默认 `pc.gvisor` 改为 `false`（保留 `-Ppc.gvisor=true` 可选开关）、优化 `:gpu_slot` `120Hz` 与 soak 丢帧率并清理 `QaActionHook.kt:65` 弃用提示。
4. **社区化配置解耦与三机回归编排（`M5-3`）**：落地 `profiles/mem_tier/`、`profiles/gpu_quirks/`、`recipes/` 解耦目录与统一三机回归编排脚本 `tools/qa/run_matrix.sh`；更新滞后的 `README.md`、`AGENTS.md` 与 `docs/USER_GUIDE.md` 至 Phase 1 ~ 5 实况，完成 `DEV-A` 全量防退化闭环。

### 1.2 退出判据

同时满足以下条件，Phase 5 才可提交 Owner 签收：

1. 第 5 节 `AC-501` ~ `AC-508` 在构建机、GitHub Actions 与 `DEV-A` 全部实测通过并附可核验原始证据。
2. 双随机种子构建均通过对齐与 `DEV-A` 冒烟，且跨种子磁盘 WAL/DB 状态可兼容读取。
3. `build-rootfs-16k.yml` 正例绿、4KB ELF 负例红（均附真实 Actions 运行链接）。
4. `DEV-A` Phase 1 ~ 5 全量防退化回归（`AC-507`，含 `1800s` `pc_soak` + `20` 次 `OffscreenSink` 切换）无退化。
5. `DEV-B` / `DEV-C` 若仍未接入远端真机，必须诚实记为 `BLOCKED`，不得以模拟器替代签收。
6. G1–G8 闸门（第 4.2 节）全过；每个 PR 经 Muse 审阅通过后再合入 `dev`。

---

## 2. 使用者与使用场景

| 角色 | 使用场景 |
| :--- | :--- |
| 项目所有者（shtouq） | 拍板 `q5-1` ~ `q5-3` 与构建策略，审阅 `DEV-A` 闭环报告并统筹远端 `DEV-B`/`DEV-C` 补验。 |
| 合作者 / 社区贡献者 | 直接使用 `build-rootfs-16k.yml` 与 `recipes/`、`profiles/` 适配新机型/GSI，并通过 `tools/qa/run_matrix.sh` 产出脱敏对比证据包。 |
| 开发 / 架构 Agent | 按 `docs/PHASE5_ARCH.md` 分期 PR 顺序推进 `M5-0` → `M5-1` → `M5-2` → `M5-3`。 |
| 测试 Agent | 按第 5 节 `AC-501` ~ `AC-508` 独立核验并维护双轨记录。 |

---

## 3. 目标硬件测试矩阵

| 编号 | 档位 | 机型 | 系统 / SoC / GPU | 页大小 | Phase 5 状态 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `DEV-A` | 基准与防退化 | iQOO Z6（`V2220A` / `PD2220`） | Android 14（SDK 34）/ 内核 `5.4.281` / `SM7325` / Adreno 642L | `4096` | **已接入并完成 Phase 4 闭环**；Phase 5 主验收机 |
| `DEV-B` | 旗舰 16KB | 荣耀 Magic7 Pro | Android 17（待实测）/ Snapdragon 8 Elite / Adreno 830 | `16384`（待实测） | **远端未接入（`BLOCKED`）** |
| `DEV-C` | 老机下限 | OPPO R11 | PixelOS 17（待实测）/ Snapdragon 660 / Adreno 512 | `4096`（待实测） | **远端未接入（`BLOCKED`）** |

---

## 4. Phase 5 功能范围（In Scope）

### M5-0：全量 `/proc` / `uname` 净化、`SO_PEERCRED` 与 `NETLINK_ROUTE` 规范化

| 子项 | 能力要求 | 关键边界 |
| :--- | :--- | :--- |
| **M5-0a** `/proc` 与 `uname()` 一致性净化 | 100% 内存 `memfd` 合成只读 `/proc/self/mounts` 与 `/proc/self/mountinfo`（隐去宿主私有目录，保持 `st_dev` 与 `stat()` 一致）；通用 `/proc/self/maps` 过滤宿主包路径与引擎自身共享库；对 `/proc/net/unix` 与 `/proc/net/arp` 模拟 Android 10+ SELinux `EACCES` 拒绝；净化 `uname()`、`/proc/version` 与 `/proc/cmdline`（剥离异常关键字，维持 `Seccomp: 2` 与 `TracerPid: 0`） | 仅针对受控 Guest 进程生效；严禁把 `Seccomp` 伪造成 `0`；不得破坏现有 OverlayFS `maps` 过滤语义 |
| **M5-0b** `SO_PEERCRED` 凭据翻译与 `NETLINK_ROUTE` 规范化 | 拦截 `getsockopt(SOL_SOCKET, SO_PEERCRED)`，将对端真实宿主 PID/UID/GID 翻译为虚拟 `vpid`/`vuid`/`vgid`；对 `AF_NETLINK` + `NETLINK_ROUTE` 响应建立严格的 `nlmsghdr` / `ifinfomsg` / `rtattr` 边界解析与长度校验，剥离虚拟化内部接口残留；拦截 Guest `bind(127.0.0.1:5037/5555)` 返回 `-EACCES` 并强制 `adb_enabled=0` | 按 **`q5-1 = A`** 严守 `X-405` 永久排除红线，**不隐藏宿主真实 VPN（`tun0`）**；普通 TCP/UDP socket 零热路径开销 |

### M5-1：编译期多态化（`pc_build_poly.h`）

| 子项 | 能力要求 | 关键边界 |
| :--- | :--- | :--- |
| **M5-1a** 构建期随机种子代码生成 | 新增构建期生成器（支持显式 `PC_POLY_SEED` 或构建期随机种子），生成 `pc_build_poly.h` 与对应 Kotlin 构建配置常量，参数化运行时 IPC 魔数、Socket 文件名、Cloaked FD 区间偏移与内部环境变量名 | 仅多态化**进程间运行时标识符**；**严禁**变更磁盘持久化魔数（WAL / DB / Sparse / EROFS / KSU 策略格式）与 Linux/Android UAPI 常量，保障升级兼容 |

### M5-2：免费 GitHub Actions 16KB 镜像流水线与 Issue #33 遗留收口

| 子项 | 能力要求 | 关键边界 |
| :--- | :--- | :--- |
| **M5-2a** 16KB 基础镜像自动化 CI | 新增 `.github/workflows/build-rootfs-16k.yml`（全部 Action 固定 commit SHA），按 **`q5-2 = A`** 基于免费 Runner 自动拉取官方 Android 15+ ARM64 16KB GSI → 裁剪 → `tools/scan_rootfs_align.py` 16KB 门禁 → 动态闭包清单与 `SHA256SUMS` 归档，并包含 4KB ELF 负例守卫作业 | 严禁把厂商闭源镜像或大体积二进制提交进 Git 仓库；仅上传脱敏构建产物与校验清单 |
| **M5-2b** Issue #33 遗留收口（`q5-3 = A`） | 将 `gradle.properties` 中 Release 默认 `pc.gvisor` 切换为 `false`（正式默认包彻底移除 `libphantom_gvisor.so` 与初始化期 `ptrace` 例外；保留 `-Ppc.gvisor=true` 开关）；定位并优化 `:gpu_slot` `120Hz` 与长稳 soak 期间的丢帧尖峰，目标 `120Hz` 丢帧率 `< 1.0%`；清理 `app/src/debug/.../QaActionHook.kt:65` 弃用提示 | 真实厂商 `PhoneInjection` 样本与 `DEV-B`/`DEV-C` 补验继续待样本与真机到位后单跟，不造假结项 |

### M5-3：社区配置解耦、三机回归编排与文档收口

| 子项 | 能力要求 | 关键边界 |
| :--- | :--- | :--- |
| **M5-3a** 配置解耦与三机回归脚本 | 落地 `profiles/mem_tier/`、`profiles/gpu_quirks/` 与 `recipes/` 标准 JSON 配置目录及校验测试；新增 `tools/qa/run_matrix.sh` 统一调度单机/多机验收、导出脱敏 `meta.txt`/`verdict.tsv`/`SHA256SUMS`；同步更新 `README.md`、`AGENTS.md`、`docs/USER_GUIDE.md` 至 Phase 1 ~ 5 实际状态 | 不改变既有 `profiles/device-quirks.json` 兼容行为；零新增外部运行时依赖 |
| **M5-3b** `DEV-A` 全量防退化闭环 | 在 `DEV-A` 复跑 `AC-01` ~ `AC-08`（含 `1800s` `pc_soak` + `20` 次 `OffscreenSink` 切换）、`AC-206` ~ `AC-209` 与 Phase 3/4/5 关键抽检，产出 `docs/PHASE5_DEV_A_REPORT.md` | 证据包零序列号、零宿主机绝对路径；`DEV-B`/`DEV-C` 未接入仍诚实标 `BLOCKED` |

### 4.1 明确不做什么（Out of Scope / 永久排除）

| 编号 | 排除项 | 原因 / 归属 |
| :--- | :--- | :--- |
| `X-501` | 完整 `system_server`、`zygote64`、完整 AOSP Launcher 启动链路 | 沿用 Phase 4 `q3 = A` 边界，后续若需单独立项评估 |
| `X-502` | 商业私有后台（ROM 市场、账号/VIP、广告/公告 API、私有 DoH） | **永久排除** |
| `X-503` | 安全反面教材（任意 Intent 转发、`file://` / 明文 `http://` 放行、`HostnameVerifier` 恒 `true`、`FileProvider` 暴露 `root-path`） | **永久排除** |
| `X-504` | 高合规风险伪装（改写 IMEI、外部 KeyMint 证明链、抹除模拟定位标记，以及 `q5-1 = A` 下隐藏宿主真实 VPN `tun0`） | **永久排除** |
| `X-505` | 宿主 Root、KVM / Gunyah、`mount()`、Linux 命名空间、`.ko` / KPM、`io_uring`、`SECCOMP_RET_USER_NOTIF`、`execmod`、自研代码新增 `ptrace(` | **永不**（物理与红线约束） |
| `X-506` | 自购大磁盘 Runner 从 AOSP 源码全量编译 16KB 镜像 | `q5-2 = A` 下采用官方 GSI 自动裁剪方案 |

### 4.2 闸门与仓库隔离红线（G1–G8）

| 闸门 | Phase 5 要求 |
| :--- | :--- |
| G1 16KB / ABI | 运行时 `sysconf(_SC_PAGESIZE)`；全部自研 ELF `LOAD Align == 0x4000`；新增 IPC 结构体自然对齐 + `_Static_assert`（禁用 `packed`）；16KB GSI rootfs 门禁 `0` 违规 |
| G2 老核免 Root | 零 Root/KVM/`mount()`/命名空间/`.ko`/`execmod`/新增 `ptrace(`；`pc.gvisor=false` 默认 Release 包零 `ptrace` |
| G3 并发 / FD | 禁用 `io_uring` 与 `SECCOMP_RET_USER_NOTIF`；保持 Cloaked FD（偏移支持多态化）；零 `EMFILE` 与零 FD 泄漏 |
| G4 零泄密 | 源码、文档、APK `strings`、PR、CI 产物与证据包零本机绝对路径、零序列号、零凭据/令牌、零闭源资产 |
| G5 范围 | 只做 `M5-0` ~ `M5-3`；同步核对 `tools/verify_prerelease.sh` 目录检查与关键字基线（维持检查 5 关键字命中 `10`） |
| G6 许可证 | 严守根目录 **`MITNC-1.0`**；零 `androidx.*` 运行时依赖（`c4_gradle_deps=0`）；新增第三方必录 `NOTICE` 且不重授权 |
| G7 真实验收 | 全部通过声明必附可核验原始证据与 CI 运行链接；双轨记录差异；未接入设备记 `BLOCKED` |
| G8 工程卫生 | 每文件中文注释齐全、无禁用占位词与不安全 C 调用、每提交带 `Agent-Role:` / `Task-ID:` trailer；PR 指向 `dev` 经 Muse 审阅后再合入；严禁访问 `wts112/phantomcore-vault`，未经 Owner 明确授权不推送 `wts112/phantomcore-public` |

---

## 5. 可量化验收标准（`AC-501` ~ `AC-508`）

| 编号 | 模块 | 目标机 / 环境 | 量化通过门槛 | 实测取证方式 |
| :--- | :--- | :--- | :--- | :--- |
| `AC-501` | M5-0a `/proc` 与 `uname()` 净化 | 构建机 + `DEV-A` | `mounts`/`mountinfo` 只读 `memfd` 且与 `stat().st_dev` 一致；`maps` 零宿主私有包路径与引擎 `.so` 泄露；`/proc/net/unix` 与 `/proc/net/arp` 返回 `EACCES`；`uname()`/`cmdline`/`version` 无异常关键字；`Seccomp: 2` 与 `TracerPid: 0` 保持 | `proc_sanitize_test`、Guest `pc_proc_test` 原始输出 |
| `AC-502` | M5-0b `SO_PEERCRED`、`NETLINK_ROUTE` 与端口禁令 | 构建机 + `DEV-A` | `SO_PEERCRED` 返回虚拟 `vpid`/`vuid`/`vgid`；`NETLINK_ROUTE` 畸形/截断报文负例 `100%` 安全拒收且零内存越界/FD 泄漏，按 `q5-1 = A` 保留真实 VPN 语义；Guest `bind(127.0.0.1:5037/5555)` 返回 `-EACCES`；`adb_enabled=0` | `net_cred_test`、Guest `pc_net_test` 日志 |
| `AC-503` | M5-1a 编译期多态化 | 构建机 + `DEV-A` | 双种子（`PC_POLY_SEED=A` 与 `B`）构建均通过 `check_align.sh`（`0x4000`）；运行时 IPC 魔数、Socket 名与 Cloaked FD 偏移在两包间互异；两包在 `DEV-A` 冒烟（冷启/Binder/GPU/HW）全过；跨种子 WAL/DB 持久化数据可读 | 双包对比 JSON、`DEV-A` 冒烟与跨种子读取日志 |
| `AC-504` | M5-2a 16KB 基础镜像 CI | GitHub Actions | `build-rootfs-16k.yml` `workflow_dispatch` 实跑：正例 16KB GSI 裁剪 + `scan_rootfs_align.py` `0` 非 16KB ELF + 生成 `SHA256SUMS` 产物；4KB ELF 负例作业预期变红 | Actions 运行链接、产物清单与负例日志 |
| `AC-505` | M5-2b `pc.gvisor` 默认关闭与 `120Hz` 优化 | 构建机 + `DEV-A` | 默认 Release APK 不含 `libphantom_gvisor.so` 且无 `ptrace` 引用，`-Ppc.gvisor=true` 仍可正常编译；`DEV-A` `120Hz × 60s` `avg_fps >= 114`（`>= 95%`）、`frames_dropped < 1.0%`（较 Phase 3 `2.5%` 显着下降）、`crc_bad == 0` | Release `unzip -l`、`:gpu_slot` 统计 JSON、`frames.csv` |
| `AC-506` | M5-3a 配置解耦、三机编排与文档 | 构建机 + `DEV-A` | `profiles/mem_tier/`、`profiles/gpu_quirks/`、`recipes/` 校验全过；`tools/qa/run_matrix.sh` 在 `DEV-A` 跑通并生成脱敏证据包；`README.md`/`AGENTS.md`/`USER_GUIDE.md` 更新无断链 | 校验日志、`run_matrix.sh` 输出、链接检查 |
| `AC-507` | M5-3b `DEV-A` 全量防退化回归 | `DEV-A` | `AC-01` ~ `AC-08`（含 `1800s` `pc_soak` + `20` 次 `OffscreenSink` 切换）、`AC-206` ~ `AC-209` 与 Phase 3/4/5 关键抽检全过，零崩溃/EMFILE/LMKD 查杀 | `~/phantomcore-qa/phase5_DEV-A_*/`、`verdict.tsv`、`SHA256SUMS` |
| `AC-508` | 安全、依赖与 G4 零泄密门禁 | 构建机 + `DEV-A` | QA/Release `check_align.sh` 全 `0x4000`、`REDLINE PASS`、`verify_prerelease.sh` `FAIL=0 BLOCKED=0`（`c4_gradle_deps=0`、检查 5 关键字命中 `10`）、Release DEX 验收动作 `0`、APK/仓库/证据 G4 `0` 命中 | 门禁输出原文、DEX 审计、G4 扫描日志 |

---

## 6. 风险与可逆退路（免费优先）

| 编号 | 风险 | 影响 | 可逆退路 |
| :--- | :--- | :--- | :--- |
| `R5-01` | Seccomp-BPF 新增 `getsockopt`/`recvmsg` 条件规则增加规则数或引入微延迟 | 超过部分旧内核性能预期 | 严格按 `SOL_SOCKET`/`AF_NETLINK` 做快路径条件过滤；普通读写与 TCP/UDP `SECCOMP_RET_ALLOW` 直通 |
| `R5-02` | 随机种子多态导致崩溃符号化与排查难以复现 | 调试成本上升 | CI 按 commit/tag 传固定 `PC_POLY_SEED` 保证可复现（见 ARCH `q5-4`）；本地发布可按需开启随机种子 |
| `R5-03` | 官方 16KB GSI 下载地址变更或临时不可达 | `build-rootfs-16k.yml` 拉取失败 | `recipes/` 记录镜像 SHA-256 与版本元数据，CI 失败显式报错不静默回落 4KB 镜像 |
| `R5-04` | `DEV-B` / `DEV-C` 远端真机未接入 | 跨机验证滞后 | 通过 `run_matrix.sh` 固化标准脱敏包，暂诚实标 `BLOCKED` |

---

## 7. 下游交接约定

| 角色 | 输入 | 输出 |
| :--- | :--- | :--- |
| 架构 shtouq | 本文档 `v1.0` + `dev` `5247be19` | `docs/PHASE5_ARCH.md`（模块设计、自然对齐 ABI、分期 PR 与待拍板项） |
| 开发 shtouq | 已审阅合入的 PRD / ARCH | 按分期 PR 推进，每 PR 附 `DEV-A` 实测与门禁输出 |
| 测试 shtouq | 第 5 节 `AC-501` ~ `AC-508` | `DEV-A` 与 CI 独立验收及双轨证据包 |
| PR 审阅（Muse） | 每个 Phase 5 PR（指向 `dev`） | 按 G1–G8 审阅通过后再合入 |

---

## 8. 待 Owner 拍板确认项（预采推荐项，审阅时确认）

| 编号 | 决策项 | 选项（推荐项标首） | 预采默认值 |
| :--- | :--- | :--- | :--- |
| **`q5-1`** | `NETLINK_ROUTE` 过滤边界 | **A（推荐）**：严守 `X-405`——仅结构校验、隐藏虚拟化痕迹与禁 `5037`/`5555`，不隐藏宿主真实 VPN `tun0` / **B**：放宽 `X-405` 按策略剥离 `tun0`/`ppp0` | **A** |
| **`q5-2`** | 16KB 基础镜像 CI 构建方式 | **A（推荐）**：免费 Actions 拉取官方 Android 15+ ARM64 16KB GSI → 裁剪 → 16KB 门禁与校验归档 / **B**：自购大磁盘 Runner 全量编译 AOSP | **A** |
| **`q5-3`** | Issue #33 遗留项并入 Phase 5 | **A（推荐）**：并入 Release 默认 `pc.gvisor=false`、`:gpu_slot` `120Hz` 丢帧优化与 `README.md`/文档同步；真实样本与远端机继续单跟 / **B**：全部继续留 Issue 单跟 | **A** |
