# PhantomCore Phase 4（融合模式、隐身真后台与宿主系统桥接）需求清单

| 项 | 内容 |
| :--- | :--- |
| 项目 | PhantomCore —— 免 Root 内核穿透安卓虚拟机 |
| 阶段 | Phase 4：离屏渲染槽（`OffscreenSink`）、按应用隐身真后台与空闲冻结、融合模式多任务卡片/快捷方式、宿主中文输入法/通知/受控 Intent 桥接 |
| 版本 | `v1.0` |
| 状态 | **v1.0 草案（待 Owner / Muse 审阅）**：Owner 已于 2026-12-28 锁定 `q1 = B`、`q2 = A`、`q3 = A`，详见第 8 节 |
| 日期 | 2026-12-28（UTC+8） |
| 目标机 | `DEV-A` iQOO Z6（4KB，主验收与防退化基准）、`DEV-B` 荣耀 Magic7 Pro（16KB，远端待接入 `BLOCKED`）、`DEV-C` OPPO R11（4KB 老核下限，远端待接入 `BLOCKED`） |
| 依据 | `docs/PHASE3_PRD.md`、`docs/PHASE3_ARCH.md`、`docs/PHASE3_DEV_A_REPORT.md`、`LICENSE`（`MITNC-1.0`）、`NOTICE` |
| 上游基线 | `dev` `a27f3f913e6b9f310a498b261894145b57746399`（PR #16 ~ PR #32 已合入，Phase 3 `DEV-A` 正式闭环签收）；`main` `de3f8b00be219dc915cdd0240270862d340de520`（Phase 1 签收基线）。脱敏公开仓快照 `wts112/phantomcore-public@d39d222530697b174fb2c9f58ca6e909f2bb76b9`。QA APK 基线 `app-qa.apk`：`15,335,572` 字节，SHA-256 `9d656352d8bb81032bf6f7673afaab87a29990a6f7425d7c6ae47fd9037ca5d4` |

> 路径约定：本文档仅使用仓库相对路径与 `~/phantomcore-dev/`、`~/phantomcore-qa/`，不含任何本机绝对路径或设备序列号（G4 零泄密）。

---

## 1. 目标与定位

### 1.1 要解决的核心问题

Phase 3 已在 `DEV-A` 跑通能力探针、双引擎虚表（ULX + `gVisor systrap` 条件通过）、高刷呈现节拍器、纯用户态 OverlayFS、协议级 KernelSU、Magisk/KSU 模块与 Zygisk API v4 夹具、WAL Sidecar DB、Recovery v3、PhoneInjection 封存、本机系统只读体检与纯 GitHub 崩溃符号化闭环，并通过 1800s `pc_soak` 全量防退化回归。

按 Owner 拍板 `q3 = A`，Phase 4 **沿用现有受控免 Root 基线（不提前引入完整 `system_server` / Launcher）**，在引擎与宿主侧打通三大用户可见体验能力：

1. **离屏渲染槽与按应用隐身真后台 / 空闲冻结（`M4-0`）**：引入 `OffscreenSink` 在 Surface 销毁或退后台时无缝接管并节流排空帧流，防止渲染中断与错误；建立按应用粒度的隐身真后台与空闲 `SIGSTOP` / `SIGCONT` 状态机，在保证核心守护不被冻结且防 PID 复用的前提下压降后台能耗。
2. **融合模式：独立多任务卡片、桌面快捷方式与虚拟 `displayId=0` 视图（`M4-1`）**：在免 Root 宿主侧为每个 Guest 融合会话提供独立任务卡片、可配置隐身（`excludeFromRecents`）与桌面快捷方式入口，统一共享 `:gpu_slot` / `OffscreenSink` 渲染槽且无双主抢占冲突。
3. **宿主中文输入法、通知与受控 Intent 桥接（`M4-2`）**：经现有 `:hw_bridge` 补齐宿主中文输入法组合态/提交态/删词/光标同步、限流通知代理（点击唤醒对应会话）与严格白名单的受控 Intent 共享出口，并完成 `DEV-A` 全量防退化回归。

### 1.2 退出判据

同时满足以下条件，Phase 4 才可提交 Owner 签收：

1. 第 5 节 `AC-401` ~ `AC-408` 在 `DEV-A`（及构建机）全部实测通过并附可核验原始证据。
2. 融合模式、隐身后台、`OffscreenSink`、输入法、通知与 Intent 桥接均以真实逻辑与宿主 Demo / 原生夹具闭环实测，零假 UI / 假成功。
3. `DEV-A` Phase 1 ~ 3 全量防退化回归（`AC-407`，含 1800s `pc_soak` 与 20 次前后台槽位切换）无退化。
4. `DEV-B` / `DEV-C` 若仍未接入远端真机，必须诚实记为 `BLOCKED`，不得以模拟器替代签收。
5. G1–G8 闸门（第 4.2 节）全过；每个 PR 经 Muse 审阅通过后再合入 `dev`。

---

## 2. 使用者与使用场景

| 角色 | 使用场景 |
| :--- | :--- |
| 项目所有者（shtouq） | 审阅 `PHASE4_PRD` / `PHASE4_ARCH`，拍板架构待定项，核验 `DEV-A` 证据并统筹后续 `DEV-B` / `DEV-C` 远端补验。 |
| 开发 / 架构 Agent | 按 `docs/PHASE4_ARCH.md` 分期 PR 落地 `M4-0` → `M4-1` → `M4-2`，每 PR 均附 `DEV-A` 冒烟与门禁输出。 |
| 测试 Agent | 按第 5 节 `AC-401` ~ `AC-408` 独立核验并保留双轨记录（脚本结论 vs 人工复核）。 |
| 最终使用者 / 开源社区 | 从桌面快捷方式或多任务卡片直接切换 Guest 会话；退后台不崩不断流、空闲低耗；可顺畅使用宿主中文输入法、点击通知回唤并安全分享脱敏或受控文件。 |

---

## 3. 目标硬件测试矩阵

| 编号 | 档位 | 机型 | 系统 / SoC / GPU | 页大小 | Phase 4 状态 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `DEV-A` | 基准与防退化 | iQOO Z6（`V2220A` / `PD2220`） | Android 14（SDK 34）/ 内核 `5.4.281` / `SM7325` / Adreno 642L | `4096` | **已接入并完成 Phase 3 闭环**；Phase 4 主验收机 |
| `DEV-B` | 旗舰 16KB | 荣耀 Magic7 Pro | Android 17（待实测）/ Snapdragon 8 Elite / Adreno 830 | `16384`（待实测） | **远端未接入（`BLOCKED`）** |
| `DEV-C` | 老机下限 | OPPO R11 | PixelOS 17（待实测）/ Snapdragon 660 / Adreno 512 | `4096`（待实测） | **远端未接入（`BLOCKED`）** |

---

## 4. Phase 4 功能范围（In Scope，`q3 = A`）

### M4-0：`OffscreenSink`、按应用隐身真后台与空闲 `SIGSTOP` 冻结

| 子项 | 能力要求 | 关键边界 |
| :--- | :--- | :--- |
| **M4-0a** `OffscreenSink` 离屏渲染槽 | 当宿主 Surface 被销毁或会话切入后台时，`:gpu_slot` 自动从 `DISPLAY` 切换至 `OFFSCREEN` 模式并接管排空帧流（按低频节流上限推进），Guest 侧不返回 `EGL_BAD_SURFACE`、不阻塞渲染线程、`frames.csv` `seq` 严格递增；回到前台时自动切回 `DISPLAY` | 零 CPU 大图回拷（保留 AHB 槽位机制）；不通过丢弃错误掩盖崩溃 |
| **M4-0b** 按应用隐身真后台与空闲 `SIGSTOP` 冻结 | 基于 `vpid` 表项与 `/proc/<host_pid>/stat` 第 22 字段 `host_starttime` 双重校验后才允许发送 `SIGSTOP` / `SIGCONT`（防宿主 PID 复用误杀/误冻）；维护核心守护豁免清单（`guest_init`、`servicemanager`、`pc_testservice`、`pc_codecd`、`binderd`、当前交互 `sh`）；后台空闲超时后自动冻结并将 CPU 占用压降至接近 `0%`；切回前台或通知点击触发 `SIGCONT` 瞬时恢复；停止虚拟机前必须先全量 `SIGCONT` 再终止以防冻结态残留 | 不依赖 Root 或 cgroup freezer；禁止对宿主自身进程或豁免核心进程发送 `SIGSTOP` |

### M4-1：融合模式（独立任务卡片、桌面快捷方式与虚拟 `displayId=0` 视图）

| 子项 | 能力要求 | 关键边界 |
| :--- | :--- | :--- |
| **M4-1a** 融合会话注册表与虚拟 `displayId=0` 视图契约 | 监督进程维护融合会话状态表（会话 ID、虚拟 UID、宿主任务 ID、内部虚拟显示 ID、对外统一上报 `displayId=0`、隐身标志、快捷方式标志与运行状态），通过 `ctl.sock` 严格鉴权管理 | 不提前引入完整 `system_server` / Launcher；多会话并发通过单一前台显示租约互斥，非前台会话自动落回 `OffscreenSink` |
| **M4-1b** 宿主多任务独立卡片与桌面快捷方式 | 基于原生 Android SDK 提供 `FusionAppActivity`（`documentLaunchMode="intoExisting"`），每个融合会话呈现在独立多任务卡片中，并支持按应用动态开关 `excludeFromRecents`（隐身真后台）；支持通过 `ShortcutManager.requestPinShortcut` 创建桌面独立快捷方式并直达对应会话 | 严禁引入 `androidx.*` 运行时依赖（维持 `c4_gradle_deps=0`）；快捷方式仅携带受控会话 ID，严禁携带任意命令字符串或敏感路径 |

### M4-2：宿主中文输入法、通知与受控 Intent 桥接

| 子项 | 能力要求 | 关键边界 |
| :--- | :--- | :--- |
| **M4-2a** 宿主中文输入法桥接 | 在宿主渲染视图集成 `BaseInputConnection`，经 `:hw_bridge` 新通道双向传递组合态（`COMPOSING`）、提交态（`COMMIT`）、删除（`DELETE`）、光标选区（`SELECTION`）与回车动作（`ACTION`），完整支持 UTF-8 中文拼音组合与 Emoji，单次负载上限 `<= 4096 B`（`PC_ALLOW`），校验合法 UTF-8 并拒绝 NUL 字节 | 不记录或落盘用户明文输入历史；不请求无关系统全局无障碍权限 |
| **M4-2b** 宿主通知代理与受控 Intent 桥接 | 代理 Guest 通知至宿主对应会话的 `NotificationChannel`（带速率与活跃数量上限防刷屏），点击通知通过 `PendingIntent`（`FLAG_IMMUTABLE`）唤醒（`SIGCONT`）并拉起对应融合会话；受控 Intent 导出严格限定白名单 Scheme（`https:`、`mailto:`、`geo:`），文件分享仅限经脱敏拷贝进 `ScopedFileProvider` `share_staging/` 的普通文件并显式附 `FLAG_GRANT_READ_URI_PERMISSION` | 严拒 `file://`、`http://`（明文）、`intent://`、显式外部 `ComponentName` 注入与路径穿越 |
| **M4-2c** 全量防退化回归与门禁收口 | 在 `DEV-A` 复测 `AC-01` ~ `AC-08`（含 `1800s` `pc_soak` 及前后台 `OffscreenSink` 切换）、`AC-206` ~ `AC-209` 与 Phase 3 核心抽检，并过齐对齐、红线、发布前与 G4 门禁 | 证据包零序列号、零本机绝对路径；`DEV-B`/`DEV-C` 未接入仍诚实标 `BLOCKED` |

### 4.1 明确不做什么（Out of Scope / 永久排除）

| 编号 | 排除项 | 归属 / 原因 |
| :--- | :--- | :--- |
| `X-401` | 全量 `/proc` 与 `NETLINK_ROUTE` 净化、编译期多态、GitHub Actions 自动构建 16KB AOSP 基础镜像、三机自动化回归 | Phase 5 |
| `X-402` | 完整 `system_server`、`zygote64`、完整 AOSP Launcher 启动链路 | **Phase 4 排除**（Owner 拍板 `q3 = A`） |
| `X-403` | 商业私有后台（ROM 市场、账号/VIP、广告/公告 API、私有 DoH） | **永久排除** |
| `X-404` | 安全反面教材（任意 Intent 转发、`file://` / 明文 `http://` 放行、`HostnameVerifier` 恒 `true`、`FileProvider` 暴露 `root-path`、任意命令字符串执行） | **永久排除** |
| `X-405` | 高合规风险设备对抗/伪装（改写 IMEI、外部 KeyMint 证明链、隐匿宿主 VPN / 抹除模拟定位标记） | **永久排除** |
| `X-406` | 宿主 Root、KVM / Gunyah、`mount()`、Linux 命名空间、`.ko` / KPM、`io_uring`、`SECCOMP_RET_USER_NOTIF`、`execmod`、自研代码新增 `ptrace(` | **永不**（物理与红线约束） |

### 4.2 闸门与仓库隔离红线（G1–G8）

| 闸门 | Phase 4 要求 |
| :--- | :--- |
| G1 16KB / ABI | 全量运行时 `sysconf(_SC_PAGESIZE)`；全部 ELF `LOAD Align == 0x4000`；新增 IPC 结构体自然对齐 + `_Static_assert`（禁用 `packed`） |
| G2 老核免 Root | 零 Root/KVM/`mount()`/命名空间/`.ko`/`execmod`/新增 `ptrace(`；`SIGSTOP`/`SIGCONT` 仅限自身子进程且必验 `host_starttime` |
| G3 并发 / FD | 禁用 `io_uring` 与 `SECCOMP_RET_USER_NOTIF`；保持高槽位 cloaked FD 机制；零 `EMFILE` 与零 FD 泄漏 |
| G4 零泄密 | 源码、文档、APK `strings`、PR 与证据包零本机绝对路径、零序列号、零凭据/令牌、零闭源资产 |
| G5 范围 | 只做 `M4-0` ~ `M4-2`；同步维护 `tools/verify_prerelease.sh` 检查 2 目录白名单（仅放行本阶段已立项的 `fusion`/`bridge` 等子目录） |
| G6 许可证 | 严守根目录 **`MITNC-1.0`**；零 `androidx.*` 运行时依赖（`c4_gradle_deps=0`）；新增第三方必录 `NOTICE` 且不重授权 |
| G7 真实验收 | 全部通过声明必附可核验原始证据；双轨记录差异；未接入设备记 `BLOCKED` |
| G8 工程卫生 | 每文件中文注释齐全、无禁用占位词与不安全 C 调用、每提交带 `Agent-Role:` / `Task-ID:` trailer；PR 指向 `dev` 经 Muse 审阅后再合入；严禁访问 `wts112/phantomcore-vault`，未经 Owner 明确授权不推送 `wts112/phantomcore-public` |

---

## 5. 可量化验收标准（`AC-401` ~ `AC-408`）

以下标注具体阈值的指标由 `docs/PHASE4_ARCH.md` 最终拍定，经 Owner 审阅后锁定。

| 编号 | 模块 | 目标机 | 前置条件 | 量化通过门槛 | 实测取证方式 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `AC-401` | M4-0a `OffscreenSink` 离屏渲染槽 | `DEV-A` | M4-0a 合入 | 连续 `20` 次前后台 Surface 销毁/重建：`seq` 严格递增不断流、零 `EGL_BAD_SURFACE` / 崩溃、后台帧率节流至 `<= 1Hz`、切回前台恢复 `DISPLAY` 耗时 `<= 50ms`、`crc_bad == 0` | `pc_sink_test` 日志、`frames.csv`、前后台状态时间戳 |
| `AC-402` | M4-0b 按应用隐身真后台与空闲 `SIGSTOP` 冻结 | `DEV-A` | M4-0b 合入 | 核心守护豁免清单 `100%` 拒冻；错误 `host_starttime` 伪造请求 `100%` 被拒；非豁免测试进程后台空闲超阈值后进入 `T (stopped)` 态且 CPU `<= 0.5%`；切回前台/触发唤醒 `<= 100ms` 恢复 `R/S` 态；停机时先 `SIGCONT` 后退出零僵死进程 | `pc_freeze_test`、`/proc/<pid>/stat` 状态与 CPU 采样、停机后 `ps -A` |
| `AC-403` | M4-1a 融合会话注册表与虚拟 `displayId=0` | 构建机 + `DEV-A` | M4-1a 合入 | 宿主机单测与真机均通过：多会话注册/查询/切换/销毁状态一致、并发上限越界与非法 `vuid` 被拒、对外统一上报 `displayId=0`、非前台会话自动挂载 `OffscreenSink` 且无双主抢占 | `fusion_test`、`pc_fusion_test`、会话状态 JSON |
| `AC-404` | M4-1b 多任务独立卡片与桌面快捷方式 | `DEV-A` | M4-1b 合入 | 两个测试会话生成独立多任务卡片；开启隐身后 `excludeFromRecents` 生效且进程保持后台受控；桌面快捷方式请求/直达会话成功；重启或切换无双主崩溃 | `dumpsys activity recents`、截图/UI dump、快捷方式验证日志 |
| `AC-405` | M4-2a 宿主中文输入法桥接 | 构建机 + `DEV-A` | M4-2a 合入 | UTF-8 中文组合态/提交态、Emoji、退格删词、选区移动与回车动作往返零乱码；超 `4096 B`、非法 UTF-8 序列与含 NUL 字节负载 `100%` 被拒；`:hw_bridge` 稳态 FD 差值为 `0` | `ime_test`、`pc_ime_test`、输入输出对照 JSON |
| `AC-406` | M4-2b 通知代理与受控 Intent 桥接 | 构建机 + `DEV-A` | M4-2b 合入 | 合法通知成功投递且点击可 `SIGCONT` 并拉起对应融合会话；超速率（`> 5/s`）与超活跃上限（`> 16`）被限流；`https:`/`mailto:`/`geo:` 与 `share_staging/` 只读分享通过；`file://`/`http://`/`intent://`/显式外部 `ComponentName`/穿越路径 `100%` 被拒 | `bridge_test`、`pc_bridge_test`、`dumpsys notification`、负例拒收日志 |
| `AC-407` | M4-2c `DEV-A` 全量防退化回归 | `DEV-A` | 全部 Phase 4 功能合入 | 重跑 `AC-01` ~ `AC-08`（含 `1800s` `pc_soak` 与期间 `20` 次前后台 `OffscreenSink` 切换）、`AC-206` ~ `AC-209` 及 Phase 3 关键抽检全过，无显著退化、零崩溃/EMFILE/LMKD 查杀 | 证据包、`verdict.tsv`、`SHA256SUMS` |
| `AC-408` | 安全、依赖与红线零泄密 | 构建机 + `DEV-A` | 全部 Phase 4 功能合入 | QA & Release `check_align.sh` 全 `0x4000`；`redline_scan.sh` `REDLINE PASS`；`verify_prerelease.sh` `FAIL=0 BLOCKED=0` 且 `c4_gradle_deps=0`；Release DEX 零 QA 调试入口；APK 与仓库 G4 扫描 `0` 命中 | 门禁输出原文、DEX 审计、G4 扫描日志 |

---

## 6. 风险与可逆退路（免费优先）

| 编号 | 风险 | 影响 | 可逆退路 |
| :--- | :--- | :--- | :--- |
| `R4-01` | 不同 OEM（OriginOS / MagicOS / PixelOS）后台策略限制 `SIGSTOP` 后进程保活或通知唤醒 | 冻结后被系统整进程查杀 | 通过 `profiles/device-quirks.json` 提供按机型关闭自动冻结开关（回落仅 `OffscreenSink` 节流） |
| `R4-02` | `SIGSTOP` 冻结持有锁或处于 Binder 事务中的 Guest 线程导致跨进程死锁 | 关联服务短暂卡顿 | 核心守护永久豁免；仅在确认事务静默且空闲超时后冻结，并设唤醒超时保护与一键解冻 |
| `R4-03` | 宿主桌面屏蔽程序化 `requestPinShortcut` 弹窗或无用户确认时静默忽略 | 快捷方式创建受阻 | 同步保留 App 内多任务卡片直达入口，快捷方式失败时如实返回状态码而不假成功 |
| `R4-04` | `DEV-B` / `DEV-C` 远端真机未接入 | 跨机验证滞后 | 诚实记为 `BLOCKED`，先在 `DEV-A` 闭环签收并同步脱敏基线供远端补验 |

---

## 7. 下游交接约定

| 角色 | 输入 | 输出 |
| :--- | :--- | :--- |
| 架构 shtouq | 本文档 `v1.0` + 现有 `dev`（`a27f3f9`）代码 | `docs/PHASE4_ARCH.md`（模块设计、自然对齐 ABI、分期 PR 顺序与阈值拍定） |
| 开发 shtouq | 已审阅合入的 PRD / ARCH | 按分期 PR 顺序推进，每 PR 附 `DEV-A` 冒烟与门禁输出 |
| 测试 shtouq | 本文档第 5 节 `AC-401` ~ `AC-408` | `DEV-A` 独立验收与双轨证据包 |
| PR 审阅（Muse） | 每个 Phase 4 PR（指向 `dev`） | 按 G1–G8 审阅通过后再合入 |

---

## 8. Owner 拍板结论（2026-12-28 已锁定）

| 编号 | 决策项 | 已锁定结论 |
| :--- | :--- | :--- |
| `q1` | 下一步主线与公开仓同步 | **B**：先将 `dev`（`a27f3f9`）脱敏同步至 `wts112/phantomcore-public` `main`（已于 `d39d222` 完成），再立项推进 Phase 4 文档 PR |
| `q2` | PR #32 P2 遗留跟踪 | **A**：在私仓新建汇总跟踪 Issue（`#33`）追踪 Release `pc.gvisor` 开关、真实厂商 `PhoneInjection` 样本、`120Hz` 丢帧优化与 `DEV-B`/`DEV-C` 补验清单 |
| `q3` | Phase 4 落地口径 | **A**：沿用受控免 Root 基线（不提前引入完整 `system_server` / Launcher），在引擎与宿主侧做实 `OffscreenSink`、隐身真后台与空闲冻结、融合卡片/快捷方式及输入法/通知/受控 Intent 桥接 |
