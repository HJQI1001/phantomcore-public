# PhantomCore Phase 3（双引擎底座、软件夹层 KSU/Magisk 与虚拟分区工作台）需求清单

| 项 | 内容 |
| :--- | :--- |
| 项目 | PhantomCore —— 免 Root 内核穿透安卓虚拟机 |
| 阶段 | Phase 3：双引擎底座、软件夹层 KSU/Magisk 与虚拟分区工作台（对应 Phase 1 PRD 范围外事项 N-04 / N-05，并叠加多后端与高刷基础） |
| 版本 | `v1.0` |
| 状态 | **v1.0 草案（待 Owner / Muse 审阅）**：Owner 已于 2026-12-26 锁定 `q1 = A`、`q2 = A`、`MITNC-1.0` 协议及 Phase 3 纳入/排除项，详见第 8 节 |
| 日期 | 2026-12-26（UTC+8） |
| 目标机 | `DEV-A` iQOO Z6（4KB，主验证与防退化基准）、`DEV-B` 荣耀 Magic7 Pro（16KB，远端待接入 `BLOCKED`）、`DEV-C` OPPO R11（4KB 老核下限，远端待接入 `BLOCKED`） |
| 编写 | 项目经理 shtouq（立项 / 需求） |
| 交接对象 | 「架构 shtouq」（技术方案 `docs/PHASE3_ARCH.md`）、「测试 shtouq」（独立验收基准） |
| 依据 | `docs/PHASE2_PRD.md`、`docs/PHASE2_ARCH.md`、`docs/PHASE2_DEV_A_REPORT.md`、`LICENSE`（`MITNC-1.0`）、`NOTICE`、`skills/android-userspace-vm-architect/SKILL.md`、`references/03_boot_init_properties_storage.md`、`references/08_root_ksu_zygisk_overlayfs.md` |
| 上游基线 | `dev` `08adb1ba9edaf965c1ed6477f62e8430d0df5db8`（PR #7 ~ PR #15 已合入，Phase 2 DEV-A 闭环并完成 `MITNC-1.0` 切换）；`main` `de3f8b00be219dc915cdd0240270862d340de520`（按 `q1 = A` 暂保持 Phase 1 签收基线）。QA APK 基线 `app-qa.apk`：`9,204,613` 字节，SHA-256 `2453c660160f9581ef1c68efe3ac346b8be89454e360c51565e241ac7cd8b8e7` |

> 路径约定：本文档只使用仓库相对路径与 `~/phantomcore-dev/`、`~/phantomcore-qa/`，不含任何本机绝对路径或设备序列号（G4 零泄密）。

---

## 1. 目标与定位

### 1.1 要解决的核心问题

Phase 2 已在 `DEV-A` 跑通 16KB 对齐、隔离 `:gpu_probe`、`:gpu_slot`（gfxstream Vulkan AHB 零拷贝 + GLES 兜底）、Codec2 硬解代理、AAudio / 传感器 / 触控及 1800s 耐久回归。Phase 3 在保持既有能力不退化的前提下，解决三大工程问题：

1. **多机型能力适配、双引擎与高刷基础（`M3-0`）**：引入统一的跨机型能力探针与声明式怪癖表，建立多后端抽象虚表——保留极轻低延迟的自研 C17 ULX 引擎，同时引入开源 Apache-2.0 `google/gvisor`（`systrap`）作为完整桌面高兼容后端并设立 **5 工作日 G0 可行性闸门**，两者共用 `:gpu_slot` 与 `:hw_bridge`；补齐按宿主 `Display.Mode` 上限动态适配的 30 / 60 / 90 / 120 / 144 / 185 Hz 呈现节拍器。
2. **软件夹层 KernelSU / Magisk 与用户态 OverlayFS（`M3-1`）**：在无宿主 Root、无内核模块、无 `mount()` 的物理边界内，以纯用户态多层 OverlayFS（含 Whiteout、`getdents64()` 合并去重、按 UID 视图隔离）、双协议 KernelSU（新版 `reboot` Supercall + 可选旧版 `prctl`）、宿主机无痕 KSU 控制台、标准模块 `.zip` 生命周期与无 `ptrace` Zygisk API v4 夹层，支撑 Magisk / KernelSU 生态。
3. **双态虚拟分区、Recovery v3、PhoneInjection、克隆本机系统与开源排错闭环（`M3-2`）**：用原生目录 + Sidecar 元数据 DB 实现高性能双态存储与 `_a`/`_b` 槽位；用原子 journal + 快照 + 一键安全模式杜绝刷机变砖；支持 PhoneInjection 定向分析封存与免 Root 只读克隆本机系统（达标则组装，受 SELinux 阻断则如实报告拒绝）；上线 100% 纯 GitHub Actions 崩溃符号化闭环与宿主机硬安全加固。

### 1.2 退出判据

同时满足以下条件，Phase 3 才可提交 Owner 签收：

1. 第 5 节 `AC-301` ~ `AC-312` 在 `DEV-A`（及构建机）全部实测通过并附可核验原始证据。
2. `gVisor systrap` G0 闸门（`AC-302`）按 4 项硬判据完成真实判定；若不通过，须带实测证据回报 Owner 拍板（不阻塞 `M3-1` / `M3-2` 在既有 ULX 上独立交付）。
3. `DEV-A` Phase 1/2 全量防退化回归（`AC-311`）无退化。
4. `DEV-B` / `DEV-C` 若仍未接入远端真机，必须诚实记为 `BLOCKED`，不得以模拟器替代签收。
5. G1–G8 闸门（第 4.2 节）全过；每个 PR 经 Muse 审阅通过后再合入 `dev`。

---

## 2. 使用者与使用场景

| 角色 | 使用场景 |
| :--- | :--- |
| 项目所有者（shtouq） | 审阅 `PHASE3_PRD` / `PHASE3_ARCH`，拍板架构待定项与 G0 闸门去留，核验 `DEV-A` 证据并统筹后续 `DEV-B` / `DEV-C` 远端验收。 |
| 开发 / 架构 Agent | 按 `docs/PHASE3_ARCH.md` 分期 PR 落地 `M3-0` → `M3-1` → `M3-2`，每个 PR 均跑通 `DEV-A` 冒烟。 |
| 测试 Agent | 以第 5 节 `AC-301` ~ `AC-312` 独立核验并保留双轨记录（脚本结论 vs 人工复核）。 |
| 开源社区贡献者 / 最终使用者 | 通过免 Root 宿主机 App 控制台管理授权/模块/回滚；遇到崩溃可一键导出脱敏包或预填 GitHub Issue，由 Actions 自动符号化定位。 |

---

## 3. 目标硬件测试矩阵

| 编号 | 档位 | 机型 | 系统 / SoC / GPU | 页大小 | Phase 3 状态 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `DEV-A` | 基准与防退化 | iQOO Z6（`V2220A` / `PD2220`） | Android 14（SDK 34）/ 内核 `5.4.281` / `SM7325` / Adreno 642L | `4096` | **已接入并完成 Phase 2 闭环**；Phase 3 主验收机 |
| `DEV-B` | 旗舰 16KB | 荣耀 Magic7 Pro | Android 17（待实测）/ Snapdragon 8 Elite / Adreno 830 | `16384`（待实测） | **远端未接入（`BLOCKED`）** |
| `DEV-C` | 老机下限 | OPPO R11 | PixelOS 17（待实测）/ Snapdragon 660 / Adreno 512 | `4096`（待实测） | **远端未接入（`BLOCKED`）** |

---

## 4. Phase 3 功能范围（In Scope，`q2 = A`）

### M3-0：跨机型能力探针、双引擎虚表、`gVisor systrap` G0 闸门与高刷节拍

| 子项 | 能力要求 | 关键边界 |
| :--- | :--- | :--- |
| **M3-0a** 统一能力探针与怪癖表 | 扩充既有隔离 `:gpu_probe` 进程（配轻量空初始化组件工厂降低探测冷启内存），单次耗时 `< 150ms` 探测宿主 SDK、页大小、内核版本、SoC、内存/Swap、`memfd`/`ashmem`/`tmpfile`、`pidfd`、关键系统调用的嵌套 Seccomp 四态结果（`ALLOW` / `TRAP_OK` / `EPERM` / `KILL`）及 GPU 能力；引入声明式 `profiles/device-quirks.json`（MIT），命中断言规则时自动安全降级并记录原因码 | 不得在主 UI 进程执行危险探测；规则文件独立于引擎源码，不引入私有后台拉取 |
| **M3-0b** 多后端抽象虚表与 `gVisor systrap` G0 闸门 | 抽象统一 `pc_backend_ops_t` 虚表（`init` / `start` / `pause` / `resume` / `stop` / `destroy`），接入既有纯 C17 ULX 后端与新增开源 Apache-2.0 `google/gvisor`（`systrap`）后端接口，两者共用 `:gpu_slot`（gfxstream/kumquat/AHB 或 GLES）与 `:hw_bridge`；设立限时 **5 工作日 G0 可行性闸门**，验证 Go 交叉编译体积、16KB 对齐、免 Root 启动与共享 `:gpu_slot` 冒烟 | G0 未过前不得宣称双引擎可用；G0 不通过时按方案回报 Owner，ULX 主线不受影响 |
| **M3-0c** 高刷呈现节拍器 | 查询宿主当前 `Display.Mode` 支持的刷新率集合，支持 `30 / 60 / 90 / 120 / 144 / 185 Hz` 目标档位（自动钳制到宿主屏实际物理上限，禁止虚报），联动 `Surface.setFrameRate`、`Choreographer` 与单调时钟呈现节拍，保持零拷贝与无撕裂 | 不通过空帧灌水虚增 `frames.csv` 帧率；`frames.csv` 维持严格递增与 CRC 抽样 |

### M3-1：用户态 OverlayFS、协议级 KernelSU / Magisk 模块与干净 Zygisk 夹层

| 子项 | 能力要求 | 关键边界 |
| :--- | :--- | :--- |
| **M3-1a** 纯用户态多层 OverlayFS | 维护 `[模块 N ... 模块 1] → [用户增量层] → [只读基础层]` 优先级栈；支持 `.wh.<name>` 与 `0:0` 语义 Whiteout（终止下探并返回 `-ENOENT`）；`getdents64()` 跨层合并去重并维护稳定 `d_off` 游标；维护 `dirfd` 规范化路径映射防 `../` 逃逸；按虚拟 UID `umount_modules` 开关实时跳过模块层并过滤 `/proc/self/maps`，实现无竞态视图隔离 | 严禁调用宿主 `mount()` 或命名空间；保留既有高槽位 cloaked FD（`32704+`）策略 |
| **M3-1b** 协议级 KernelSU 与宿主机无痕控制台 | 拦截新版 **`reboot` Supercall → 匿名 `[ksu_driver]` FD → `ioctl`**（`GET_INFO` / `GRANT_ROOT` / `GET_APP_PROFILE` / `SET_APP_PROFILE` / `UID_GRANTED` / `UID_SHOULD_UMNT`），并提供默认关闭、可选开启的旧版 **`prctl`** 兼容（未授权 UID 恒定时间返回 `-EINVAL`）；授权提权直接复用引擎虚拟凭据表原地置 `0`，Guest 磁盘零 `su` 二进制、默认零管理器 APK；授权/策略/模块启停全由宿主机 App 控制台经 `ctl.sock`（`SO_PEERCRED` 校验）管理 | 不做内核 `.ko` / KPM；不改变宿主真实 `uid`（全程非 Root） |
| **M3-1c** Magisk / KSU 模块生态与无 `ptrace` Zygisk 夹层 | 解析标准 `.zip`（`module.prop`、`system/`、`vendor/`、`post-fs-data.sh`、`service.sh`、`zygisk/arm64-v8a.so`），导入期执行 Zip Slip、条目数与解压总字节防炸弹校验；内置虚拟 `resetprop`（经监督进程原子更新共享属性区）与虚拟 `mount --bind` 垫片（经 IPC 注册动态绑定规则）；实现无 `ptrace` 的标准 **Zygisk API v4** 回调表（`pre`/`postAppSpecialize`、`pre`/`postServerSpecialize`、`DLCLOSE`、`FORCE_DENYLIST_UNMOUNT`） | Phase 3 命令行基线阶段以原生验证夹具（harness）实测 Zygisk ABI 回调与 `maps` 过滤，不提前引入完整 `zygote64`/`system_server` |

### M3-2：双态虚拟分区、Recovery v3、PhoneInjection、克隆本机系统与纯 GitHub 排错闭环

| 子项 | 能力要求 | 关键边界 |
| :--- | :--- | :--- |
| **M3-2a** 双态虚拟分区与 Sidecar 元数据 DB | 运行态采用宿主原生目录吃满 F2FS Page Cache，配套内存哈希 + WAL 持久化 Sidecar 元数据 DB，维护虚拟 `uid`/`gid`、POSIX 模式位（含 `setuid`/`setgid`）、符号链接、`rdev` 与 `security.selinux`；维护 `_a` / `_b` 虚拟槽位描述符；提供离线只读格式工具（Android Sparse 展开、EROFS 只读提取，可选独立 CLI） | 不调用宿主 `mount()`；GPLv2 文件系统工具严格保持独立 CLI 进程外调用 |
| **M3-2b** 事务级 Recovery v3 与防变砖安全模式 | 统一管理声明式补丁与 Magisk/KSU 模块 `.zip` 安装事务，状态机 `STAGING → VERIFYING → APPLYING → COMMITTED / ROLLED_BACK / FAILED`；临时文件 + `fsync` + 原子重命名写入 journal；应用前自动生成回滚快照；支持用户置顶（`pinnedByUser`），否则满足 **`> 7 天` 且 `成功冷启 >= 3 次` 且 `最近一次启动成功`** 时在停机阶段自动清理；提供一键安全模式 `disableAllPatchesAndRoot`，跳过全部补丁/模块/Root 并完整保留 `userdata` | 中途异常终止重启后须自动识别未提交事务并回滚至基线 |
| **M3-2c** PhoneInjection 定向分析与封存 | 对导入的系统包/APK 实施 ZIP 预算、CRC 与 `resources.arsc` 防炸弹检验，识别含 `res/xml/telephony_injection.xml` 与 `android.uid.phone` 的注入组件，生成 `phone_injection_plan.json`；启动前在 VFS Overlay 层经 Whiteout 可逆封存目标路径，安全模式下自动解除封存 | 只做定向识别与可逆封存，不改写原始镜像字节，不引入伪造基带行为 |
| **M3-2d** 克隆本机系统（只读体检与组装） | 提供免 Root 只读扫描流程，逐分区枚举宿主可读路径、明确列出 SELinux 拒读条目，同时执行 16KB 对齐检查与 `DT_NEEDED` 依赖闭包校验；闭包齐全且关键可执行文件可读时可组装为只读实例 rootfs；存在缺失或拒读闭环缺口时**必须明确拒绝并输出缺口报告**，绝不尝试提权、绝不拿残缺镜像冒充克隆成功 | 不依赖 Root，不绕过宿主 SELinux 或文件权限 |
| **M3-2e** 纯 GitHub 崩溃符号化闭环与宿主硬安全加固 | 构建期注入 `gitCommitSha`，Release 流程归档剥离符号包 `phantomcore-symbols-<sha>.tar.zst`；新增 `.github/workflows/crash-symbolize.yml` 监听 Issue 自动调用 `llvm-symbolizer` 还原堆栈、查重打标（零私有服务端、零客户端写入令牌）；宿主 App 提供「一键预填脱敏 Issue / 仅导出脱敏包」双按钮；同步显式加固 `network_security_config.xml`（禁明文 HTTP、保留标准 TLS 校验）、最小化 `FileProvider`（仅 `diag_exports/` / `share_staging/`，禁 `root-path`）、不导出停止广播接收器（校验随机令牌与 `instanceId`） | 脱敏包严禁含本机绝对路径、序列号、账号信息或密钥 |

### 4.1 明确不做什么（Out of Scope / 永久排除）

| 编号 | 排除项 | 归属 / 原因 |
| :--- | :--- | :--- |
| `X-301` | 融合模式（桌面独立图标、多任务卡片、`displayId=0` 欺骗）、按应用隐身真后台、`OffscreenSink`、空闲 `SIGSTOP` 冻结、宿主中文输入法/通知/Intent 桥接 | Phase 4 |
| `X-302` | 全量 `/proc` 与 `NETLINK_ROUTE` 净化、编译期多态、GitHub Actions 自动编译 16KB AOSP 基础镜像、三机自动化回归 | Phase 5 |
| `X-303` | 商业私有后台（ROM 市场服务端、账号/VIP、广告/公告 API、私有 DoH 域名） | **永久排除** |
| `X-304` | 安全反面教材（`HostnameVerifier` 恒 `true`、全局明文 HTTP、`FileProvider` 暴露 `root-path`、过宽权限面、任意命令字符串执行） | **永久排除**（反向加固） |
| `X-305` | 高合规风险设备对抗/伪装（改写 IMEI、导入外部 KeyMint 证明链、强隐宿主 VPN 或抹除虚拟定位标记） | **永久排除** |
| `X-306` | 运行期或导入期二进制改写 Guest `libc.so` 注入新节区 | **永久排除**（破坏 16KB 对齐、RELRO、PAC/BTI 且跨 OEM 维护成本失控） |
| `X-307` | 宿主 Root、KVM / Gunyah、`mount()`、Linux 命名空间、`.ko` / KPM、`io_uring`、`SECCOMP_RET_USER_NOTIF`、`execmod` | **永不**（物理与红线约束） |

### 4.2 闸门与仓库隔离红线（G1–G8）

| 闸门 | Phase 3 要求 |
| :--- | :--- |
| G1 16KB / ABI | 全量运行时 `sysconf(_SC_PAGESIZE)`；全部自研与自编第三方产物（含 `gVisor` 若过 G0）`LOAD Align == 0x4000`；自然对齐 IPC 结构体 + `_Static_assert`（禁用 `packed`） |
| G2 老核免 Root | 零 Root/KVM/`mount()`/命名空间/`.ko`/`execmod`；不在可写目录 `execve()`；保持共享内存回落链 |
| G3 并发 / FD | 禁用 `io_uring` 与 `SECCOMP_RET_USER_NOTIF`；保留 `32704+` 高槽位隐藏 FD（不写死低号区间）；无 `EMFILE` |
| G4 零泄密 | 源码、文档、APK `strings`、PR 与 Issue 脱敏包零本机绝对路径、零序列号、零密钥/令牌、零闭源资产 |
| G5 范围 | 只做 `M3-0` ~ `M3-2`；不提前做 Phase 4–5；新增需求回项目经理立项 |
| G6 许可证 | 本项目自研代码严格遵守根目录 **`MITNC-1.0`（`LicenseRef-MITNC-1.0`，Source-Available）**；新增第三方依赖（如 `google/gvisor` Apache-2.0、`device-quirks.json` MIT）必须在 `NOTICE` 中保留各自原始上游协议且不重授权；GPLv2 工具仅进程外 CLI 调用 |
| G7 真实验收 | 每项通过均附可核验原始证据；脚本结论与人工复核有差异时双轨记录；未接入真机记 `BLOCKED` |
| G8 工程卫生 | 每个提交带 `Agent-Role:` / `Task-ID:` trailer；PR 统一指向 `dev` 并交 Muse 审阅后合入；禁止访问 `wts112/phantomcore-vault`；严禁向 `wts112/phantomcore-public` 推送（仅在 Owner 显式另行授权时方可例外） |

---

## 5. 可量化验收标准（`AC-301` ~ `AC-312`）

以下标注「待架构确认」的阈值由 `docs/PHASE3_ARCH.md` 拍定，最终以 Owner 审阅锁定为准。

| 编号 | 模块 | 目标机 | 前置条件 | 量化通过门槛 | 实测取证方式 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `AC-301` | M3-0a 统一能力探针与怪癖表 | `DEV-A`（`DEV-B/C` 远端） | M3-0a 合入 | 探针在独立进程完成，单次耗时 `< 150ms`；准确产出内核/页大小/Seccomp 四态/`shm_backend`/`pidfd`/GPU 能力 JSON；人工注入模拟怪癖规则命中后正确执行安全降级且主 UI 零崩溃 | 探针 JSON、耗时日志、规则命中前后对照与 `ps -A` |
| `AC-302` | M3-0b 双引擎虚表与 `gVisor systrap` G0 闸门 | 构建机 + `DEV-A` | M3-0b / G0 分支 | ① 虚表切换 ULX 零退化；② `gVisor systrap` 4 项 G0 硬判据：arm64 产物 `LOAD Align == 0x4000` 且体积 `<= 35 MiB`（`PHASE3_ARCH.md` §7.1 已拍定）、免 Root 在 `DEV-A` 成功拉起最小 ELF 并输出预期字节、无 `io_uring`/Root/KVM 依赖且通过红线扫描、能经同一 Unix socket 连上 `:gpu_slot` 或 `:hw_bridge` 完成一次握手。未全过须诚实判 G0 不通过并交 Owner 拍板 | `check_align.sh`、`redline_scan.sh`、体积记录、`DEV-A` 启动与握手日志 |
| `AC-303` | M3-0c 高刷呈现节拍器 | `DEV-A`（支持高刷真机复测） | M3-0c 合入 | 正确读取宿主 `Display.Mode` 物理刷新率上限并钳制目标档位；在 `DEV-A` 上分别实测 `30Hz` 与宿主最高档（如 `60/90/120Hz`）各 `60s`，`avg_fps` 达到目标档位的 `>= 90%`（`PHASE3_ARCH.md` §7.1 已拍定），`crc_bad == 0`，`seq` 严格递增且无撕裂；请求超出物理上限时被钳制并写明原因 | `frames.csv`、`dumpsys display`、截图 SHA-256、节拍诊断日志 |
| `AC-304` | M3-1a 用户态多层 OverlayFS | 构建机 + `DEV-A` | M3-1a 合入 | 宿主机单测与 `DEV-A` 真机均通过：3 层覆盖优先级正确、Whiteout 准确掩盖底层返回 `-ENOENT`、`getdents64()` 无重复无漏项且游标分页稳定、`../` 与跨层符号链接越界 100% 被拒；`umount_modules=true` UID 视角下看不到任何模块文件及 `maps` 痕迹；高槽位隐藏 FD 无冲突 | `overlay_test`、`pc_overlay_test` 原始输出、双 UID 对比日志 |
| `AC-305` | M3-1b 协议级 KernelSU 与无痕控制台 | `DEV-A` | M3-1b 合入 | 新版 `reboot` Supercall 获取匿名 `[ksu_driver]` FD 并跑通 `GET_INFO` / `GRANT_ROOT` / `GET_APP_PROFILE` / `SET_APP_PROFILE` / `UID_GRANTED` / `UID_SHOULD_UMNT`；未授权 UID 调用 `reboot` 或可选 `prctl` 均返回标准 `-EINVAL`；授权 UID 原地虚拟 `euid==0`，宿主真实 `Uid != 0`；Guest 目录扫描零 `su` 二进制、零管理器 APK；宿主控制台切权限实时生效 | `pc_ksu_test` 输出、宿主 `/proc/<pid>/status`、Guest 目录扫描、控制台操作录屏/日志 |
| `AC-306` | M3-1c Magisk/KSU 模块与 Zygisk 夹层 | `DEV-A` | M3-1c 合入 | 合法示例模块完成安装/启用/停用/卸载全链路；Zip Slip 与超限解压测试包 100% 被拒且零残留；虚拟 `resetprop` 改写测试属性后跨进程可见；虚拟 `mount --bind` 垫片生效；Zygisk 夹具完成 `pre`/`postAppSpecialize`、`DLCLOSE`、`FORCE_DENYLIST_UNMOUNT` 回调且 `maps` 无模块泄露 | 单测 + `DEV-A` `pc_zygisk_harness` 输出、恶包拒收日志、`maps` 核验 |
| `AC-307` | M3-2a 双态虚拟分区与 Sidecar 元数据 DB | 构建机 + `DEV-A` | M3-2a 合入 | 元数据 DB 完整保存并读回 `uid`/`gid`/`04755`/符号链接/`rdev`/`security.selinux`；进程强杀重启后 WAL 恢复零丢失；`_a`/`_b` 槽位切换与回退一致；Sparse 展开与 EROFS 只读提取单测哈希一致 | `meta_test`、强杀前后 `stat`/xattr 对比、离线工具校验输出 |
| `AC-308` | M3-2b 事务级 Recovery v3 与安全模式 | `DEV-A` | M3-2b 合入 | 正常安装事务 `COMMITTED`；在 `APPLYING` 阶段注入异常中断后重启自动 `ROLLED_BACK` 且基线文件哈希不变；构造 `>7 天` 与 `>=3 次` 成功冷启记录后停机自动清理未置顶旧备份、保留 `pinnedByUser=true` 备份；一键安全模式跳过全部补丁/模块/Root 并完整保留 `userdata` 测试文件 | journal 快照、回滚前后 SHA-256、安全模式验证日志 |
| `AC-309` | M3-2c PhoneInjection 定向分析与封存 | 构建机 + `DEV-A` | M3-2c 合入 | 含 `telephony_injection.xml` 与 `android.uid.phone` 的合规样本包准确输出 `phone_injection_plan.json` 并在 VFS 层经 Whiteout 封存；超限 ZIP/畸形 `resources.arsc` 样本被拒；安全模式自动解除封存且原样本字节未改 | 分析器单测、计划 JSON、Overlay 层前后读取对比 |
| `AC-310` | M3-2d 克隆本机系统（只读体检） | `DEV-A` | M3-2d 合入 | 在免 Root 下输出完整可读/SELinux 拒读清单、16KB 对齐表与 `DT_NEEDED` 闭包报告；若缺口导致无法构成完整闭包，明确拒绝组装并列出精确缺失项，严禁提权或用残缺镜像判成功 | 克隆体检报告 JSON、日志与退出码 |
| `AC-311` | `DEV-A` Phase 1/2 全量防退化回归 | `DEV-A` | 全部 Phase 3 功能合入 | 重跑 `AC-01` ~ `AC-08`（含 1800s `pc_soak`）、`AC-206`（Vulkan AHB）、`AC-207`（GLES）、`AC-208`（Codec2）、`AC-209`（音频/传感器/触控）全部通过且性能无明显退化 | 证据包、`verdict.tsv`、`SHA256SUMS` |
| `AC-312` | M3-2e 纯 GitHub 排错闭环、宿主安全加固与红线零泄密 | 构建机 + `DEV-A` | M3-2e 合入 | `crash-symbolize.yml` 用构造崩溃堆栈样本经 `llvm-symbolizer` 成功还原函数/行号；脱敏诊断包零本机路径/序列号/密钥；`network_security_config.xml` 禁明文、`FileProvider` 仅最小子目录、停止广播 `exported="false"` 且错误令牌被拒；`check_align.sh` / `redline_scan.sh` / `verify_prerelease.sh` `FAIL=0 BLOCKED=0`；`NOTICE` 完整列出新增第三方协议 | Actions 运行结果、脱敏包 grep、Manifest 检查、门禁输出原文 |

---

## 6. 前置依赖、风险与可逆退路（免费优先）

全部路线严格采用免费开源工具链（NDK r30、Go 免费官方工具链、GitHub Actions 免费档、上游开源 `google/gvisor` Apache-2.0），无需付费服务或绑卡。

| 编号 | 风险 | 影响 | 可逆退路 |
| :--- | :--- | :--- | :--- |
| `R3-01` | `google/gvisor`（`systrap`）在免 Root Android App 沙箱（Seccomp 嵌套、W^X、16KB 页）下无法启动或体积超预算 | 双引擎目标受阻 | 5 工作日 G0 闸门限时探测；Gradle 开关 `pc.gvisor=false` 可一键剔除；失败则停留在成熟 C17 ULX 引擎并带证据交 Owner 拍板 |
| `R3-02` | OverlayFS `getdents64` 与 `dirfd` 边缘路径在复杂模块下出现漏项或逃逸 | 兼容性与安全风险 | 宿主机穷举单测先行 + 严格词法规范化 + 安全模式一键绕过全部模块层 |
| `R3-03` | 宿主 SELinux 阻断 `DEV-A` 非特权读 `/system` 导致本机克隆无法闭环 | 克隆功能无法产出可开机镜像 | 如实输出拒读/缺口体检报告并拒绝组装；保留既有官方 GSI 导入路径为主 |
| `R3-04` | `DEV-B` / `DEV-C` 远端链路持续未接通 | 跨机验收滞后 | 诚实记为 `BLOCKED`，先在 `DEV-A` 闭环，等远端接入后按同一 QA APK 补验 |

---

## 7. 下游交接约定

| 角色 | 输入 | 输出 |
| :--- | :--- | :--- |
| 架构 shtouq | 本文档 `v1.0` + 现有 `dev`（`08adb1b`）代码 | `docs/PHASE3_ARCH.md`（模块设计、ABI 结构体、G0 闸门细则、阈值拍定与分期 PR 清单） |
| 开发 shtouq | 已审阅合入的 PRD / ARCH | 按分期 PR 顺序推进，每 PR 附 `DEV-A` 冒烟与门禁输出 |
| 测试 shtouq | 本文档第 5 节 `AC-301` ~ `AC-312` | `DEV-A` 独立验收与双轨证据包 |
| PR 审阅（Muse） | 每个 Phase 3 PR（指向 `dev`） | 按 G1–G8 审阅通过后再合入 |

---

## 8. Owner 拍板结论（2026-12-26 已锁定）

| 编号 | 决策项 | 已锁定结论 |
| :--- | :--- | :--- |
| `q1` | 分支基线 | **A**：`main` 暂维持 Phase 1 签收基线，基于 `dev`（`08adb1b`）立项推进 Phase 3 |
| `q2` | 启动方式与范围 | **A**：先提交 `docs/PHASE3_PRD.md` 与 `docs/PHASE3_ARCH.md`（PR #16 / #17），分 `M3-0` / `M3-1` / `M3-2` 推进；融合模式与隐身真后台留 Phase 4 |
| 双引擎架构 | 完整桌面演进 | **A**：保留自研 C17 ULX + 引入开源 Apache-2.0 `google/gvisor`（`systrap`，过 G0 闸门），共用 `:gpu_slot` 与 `:hw_bridge` |
| 许可证 | 主协议 | **`MITNC-1.0`**（`LicenseRef-MITNC-1.0`，PR #15 已合入 `dev`）；第三方组件保留各自上游协议（见 `NOTICE`） |
| 明确纳入 | 扩展能力 | Magisk / KernelSU 刷入、PhoneInjection 注入、克隆本机系统 |
| 永久排除 | 商业与安全红线 | 商业私有后台、安全反面教材、高合规风险伪装对抗项、运行期二进制改写 Guest `libc.so` |
