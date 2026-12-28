# PhantomCore Phase 5（全栈一致性、编译期多态、16KB CI 镜像与社区化）技术方案

| 项 | 内容 |
| :--- | :--- |
| 版本 | `v1.0`（待架构复核与 Muse 审阅，第 6 节含 `q5-1` ~ `q5-4` 待 Owner 确认项） |
| 日期 | 2026-12-28（UTC+8） |
| 需求基线 | `docs/PHASE5_PRD.md` v1.0（PR #43，SHA-256 `472bf97fa4186745a1052de34b0b64ac0f04c2b514a520b526c877314bcda3dc`） |
| 代码基线 | `dev` `5247be19a65095e19d855bb7af274a9041f231e2`（PR #34 ~ PR #42 已合入；`MITNC-1.0` 已生效） |
| 读者 | 开发 shtouq（按第 3 节分期 PR 落地）、测试 shtouq（按第 5 节独立核验） |

> 路径约定：本文档仅使用仓库相对路径与 `~/phantomcore-dev/`、`~/phantomcore-qa/`；文中 `/proc`、`/dev`、`/system` 均指 Android 设备或 Guest 路径。

---

## 0. 开工前必读：现有代码核查结论（F-1 ~ F-7）

以下结论均直接核查自基线 `5247be19` 源码：

| 编号 | 事实（已核实） | 源码位置 | 对 Phase 5 方案的影响 |
| :--- | :--- | :--- | :--- |
| F-1 | 虚拟 procfs 已通过 `memfd` 合成 `/stat`、`/status`、`/cmdline` 与 OverlayFS `/maps` | `native/engine/procfs.c` | `M5-0a` 直接扩展 `synth_proc_file()` 与 `pc_proc_open()`，新增只读 `mounts`/`mountinfo`、通用 `/maps` 净化、`/proc/net/{unix,arp}` `EACCES` 与 `/proc/version` |
| F-2 | Seccomp-BPF 已拦截 `openat`、`ioctl('b'/'K')`、`prctl(0xDEADBEEF)`、`mmap`、`clone`、`close/dup/dup3/fcntl`、`bind/connect` 等，但尚未拦截 `uname`、`getsockopt`、`recvmsg`/`recvfrom` | `native/engine/seccomp_filter.c`、`native/engine/dispatch.c` | `M5-0b` 仅新增条件过滤（`SOL_SOCKET` / `AF_NETLINK` / `PC_NR_uname`）与 Guest `bind` 端口拒绝，常规读写与 TCP/UDP 直通 |
| F-3 | 运行时 IPC 魔数（`PC_CTL_MAGIC`、`PC_GPU_MAGIC`、`PC_HW_MAGIC`、`PC_RING_MAGIC`、`PC_VPID_MAGIC`、`PC_BW_MAGIC`、`PC_FB_MAGIC`）与磁盘持久化魔数（`PC_META_WAL_MAGIC`、`PC_META_DB_MAGIC`、`PC_SPARSE_MAGIC`、`PC_EROFS_MAGIC`）分处各头文件；`fdcloak.c` 使用 `PC_CLOAK_DYNAMIC = 8` | `native/include/pc/*.h`、`native/engine/fdcloak.c` | `M5-1a` 严格区分「可多态化运行时标识符」与「冻结持久化/UAPI 常量」，零破坏跨构建 WAL/DB 兼容性 |
| F-4 | 镜像脚本已支持 `URL`、`SHA`、`EXPECT_SDK`、`PAGESIZE_AGNOSTIC` 与 `tools/closure.py`；离线 16KB 检查器已就绪 | `tools/prepare_image.sh`、`tools/scan_rootfs_align.py` | `M5-2a` 的 `build-rootfs-16k.yml` 直接复用这两个脚本并增加 4KB ELF 负例守卫，不另造轮子 |
| F-5 | `gradle.properties` 当前默认 `pc.gvisor=true` | `gradle.properties` | `M5-2b` 按 `q5-3 = A` 将默认值改为 `false`，确保默认 Release APK 零 `libphantom_gvisor.so` 与零 `ptrace` |
| F-6 | `:gpu_slot` 三槽 AHB 池由 `slot_jni.c` 与 `slot_ahb.c` 驱动；Phase 3 `120Hz` 丢帧 `182`（`2.5%`），Phase 4 `1800s` soak + `20` 次切换丢帧 `209`（`0.40%`） | `native/gpu/slot_jni.c`、`native/gpu/slot_ahb.c` | `M5-2b` 增加分阶段耗时采样（`acquire`/`render`/`fence`/`send`），定向消除 `120Hz` 回收尖峰 |
| F-7 | `tools/verify_prerelease.sh:149` 拦截未立项子目录，而 `profiles/`、`recipes/`、`tools/qa/`、`.github/workflows/` 均在合规目录集合内；`README.md` 仍停在 Phase 1（`91e844ac`）快照 | `tools/verify_prerelease.sh:149`、`README.md` | 无需放宽目录白名单；`M5-3a` 同步更新 `README.md`、`AGENTS.md` 与 `docs/USER_GUIDE.md` |

---

## 1. 范围边界、依赖与红线（G1–G8）

- **范围锁定**：仅落地 `M5-0` ~ `M5-3`（见 `docs/PHASE5_PRD.md` 第 4 节）；不引入完整 `system_server` / `zygote64` / Launcher。
- **合规边界（`q5-1 = A`）**：`NETLINK_ROUTE` 仅做结构校验、长度守卫与内部虚拟化残留净化，**严禁隐藏宿主真实 VPN（`tun0`）**；禁止 Guest 绑定 `127.0.0.1:5037/5555`。
- **免费 CI（`q5-2 = A`）**：16KB 基础镜像流水线基于免费 GitHub Actions Runner + 官方 GSI 裁剪，全部 Action 固定 commit SHA。
- **零新增外部运行时依赖**：维持 `c4_gradle_deps=0` 与 `MITNC-1.0`。
- **仓库隔离**：严禁访问 `wts112/phantomcore-vault`；未经 Owner 明确授权不推送 `wts112/phantomcore-public`。

---

## 2. 总体架构与分层数据流

```text
构建期代码生成（CMake + Gradle）
 └── tools/gen_poly_header.py (PC_POLY_SEED 或随机种子)
        ├── build/.../pc_build_poly.h  (仅运行时 IPC 魔数 / Socket 名 / Cloaked FD 偏移 / 内部 env)
        └── Kotlin BuildConfig 字段    (与 native 严格同源，磁盘持久化魔数保持冻结)

Guest 进程拦截层（native/engine/）
 ├── seccomp_filter.c + dispatch.c
 │    ├── PC_NR_uname              → proc_sanitize.c（脱敏 sysname/release/version）
 │    ├── getsockopt(SO_PEERCRED)  → net_filter.c（host pid/uid/gid → vpid/vuid/vgid）
 │    ├── bind(127.0.0.1:5037/5555)→ -EACCES（禁 Guest 内 adbd）
 │    └── recvmsg/recvfrom(NL)     → net_filter.c（nlmsghdr/ifinfomsg/rtattr 校验与净化）
 └── procfs.c + proc_sanitize.c
      ├── /proc/self/mounts|mountinfo  → memfd 只读合成 + 虚拟 st_dev 一致
      ├── /proc/self/maps              → 通用过滤宿主包路径与引擎 .so + 既有 OverlayFS 规则
      ├── /proc/net/unix|arp           → -EACCES（还原 Android 10+ Enforcing 行为）
      └── /proc/cmdline|version        → 剥离异常关键字（保持 Seccomp: 2 / TracerPid: 0）

GPU 槽与发行流水线
 ├── native/gpu/slot_jni.c + slot_ahb.c  （120Hz 三槽回收与 fence 尖峰采样优化）
 ├── gradle.properties                   （默认 pc.gvisor=false，保留 -Ppc.gvisor=true）
 ├── .github/workflows/build-rootfs-16k.yml（官方 16KB GSI 裁剪 + scan_rootfs_align.py + 4KB 负例）
 └── profiles/{mem_tier,gpu_quirks}/ + recipes/ + tools/qa/run_matrix.sh
```

---

## 3. 分期 PR 规划与文件落点

每个子阶段独立分支、独立 PR 指向 `dev`、经 Muse 审阅后合入：

| 子阶段 | 分支名 | 核心改动文件 | 对应验收 |
| :--- | :--- | :--- | :--- |
| **`P5-0a`** | `feat/m5-0a-proc-uname-sanitize` | `native/include/pc/pc_proc_sanitize.h`、`native/engine/proc_sanitize.c`、`native/engine/procfs.c`、`native/engine/seccomp_filter.c`、`native/engine/dispatch.c`、`native/host_tests/proc_sanitize_test.c`、`native/guest/pc_proc_test.c` | `AC-501` |
| **`P5-0b`** | `feat/m5-0b-peercred-netlink` | `native/include/pc/pc_net_filter.h`、`native/engine/net_filter.c`、`native/engine/seccomp_filter.c`、`native/engine/dispatch.c`、`native/engine/path.c`、`native/host_tests/net_cred_test.c`、`native/guest/pc_net_test.c` | `AC-502` |
| **`P5-1a`** | `feat/m5-1a-build-polymorphism` | `tools/gen_poly_header.py`、`native/CMakeLists.txt`、`app/build.gradle.kts`、`native/include/pc/{pc_ctl,pc_gpu,pc_hw,pc_vpid,pc_binder_wire,pc_gfx}.h`、`native/engine/fdcloak.c`、对应 Kotlin 常量接入、`native/host_tests/poly_test.c` | `AC-503` |
| **`P5-2a`** | `feat/m5-2a-ci-rootfs-16k` | `.github/workflows/build-rootfs-16k.yml`、`recipes/android15_16k_gsi.json`、`tools/prepare_image.sh`、`tools/scan_rootfs_align.py` | `AC-504` |
| **`P5-2b`** | `feat/m5-2b-gvisor-default-gpu120` | `gradle.properties`、`native/gpu/slot_jni.c`、`native/gpu/slot_ahb.c`、`app/src/debug/.../QaActionHook.kt` | `AC-505` |
| **`P5-3a`** | `feat/m5-3a-profiles-matrix-docs` | `profiles/mem_tier/*.json`、`profiles/gpu_quirks/*.json`、`recipes/*.json`、`tools/validate_profiles.py`、`tools/qa/run_matrix.sh`、`README.md`、`AGENTS.md`、`docs/USER_GUIDE.md` | `AC-506` |
| **`P5-3b`** | `docs/phase5-dev-a-closure` | `docs/PHASE5_DEV_A_REPORT.md`（`DEV-A` 全量防退化回归，含 `1800s` `pc_soak` + `20` 次前后台切换） | `AC-507`、`AC-508` |

---

## 4. 关键模块设计与自然对齐 C17 ABI（禁用 `packed`）

### 4.1 `M5-0a` `/proc` 与 `uname()` 净化

新增 `native/include/pc/pc_proc_sanitize.h`：

```c
#define PC_PROC_MOUNT_FLAG_RO 1u /* 强制只读挂载视图 */

typedef struct pc_proc_mount_desc {
    uint32_t dev_major;      /* 与 stat().st_dev 对齐的虚拟主设备号 */
    uint32_t dev_minor;      /* 与 stat().st_dev 对齐的虚拟次设备号 */
    uint32_t flags;          /* PC_PROC_MOUNT_FLAG_* */
    uint32_t reserved;       /* 显式对齐填充 */
    char     guest_root[64]; /* Guest 挂载点（如 /system, /vendor, /data） */
    char     fstype[16];     /* 虚拟文件系统类型（如 erofs, ext4, tmpfs） */
} pc_proc_mount_desc_t;

_Static_assert(sizeof(pc_proc_mount_desc_t) == 96, "pc_proc_mount_desc_t abi");
```

- `/proc/self/mounts` 与 `/proc/self/mountinfo` 全部基于静态描述符表经 `memfd` 合成，隐去宿主私有路径（`/data/user/0/<host_pkg>` 等），并与 `newfstatat`/`fstat`/`statx` 出的虚拟 `st_dev` 一致。
- `/proc/self/maps`（含 `/proc/<vpid>/maps`）在现有 OverlayFS 过滤基础上追加宿主包名与 `libphantom_*.so` 路径隐匿规则；`readlink` / `open` 失败路径严格返回标准错误码。
- `/proc/net/unix` 与 `/proc/net/arp` 模拟 Android 10+ Enforcing 返回 `-EACCES`。
- `/proc/self/status` 锁死真实 `Seccomp: 2`（严禁改写为 `0`）与 `TracerPid: 0`；`uname()` 与 `/proc/version`、`/proc/cmdline` 剥离异常调试标识。

### 4.2 `M5-0b` `SO_PEERCRED` 凭据翻译与 `NETLINK_ROUTE` 规范化

新增 `native/include/pc/pc_net_filter.h`：

```c
#define PC_NETLINK_FLAG_STRIP_INTERNAL 1u /* 剥离内部虚拟化接口残留（不隐藏宿主 tun0） */
#define PC_NETLINK_FLAG_STRICT_LEN     2u /* 严控 nlmsghdr/rtattr 边界与溢出 */

typedef struct pc_netlink_policy {
    uint32_t version;        /* 策略版本 = 1 */
    uint32_t flags;          /* PC_NETLINK_FLAG_* */
    uint16_t blocked_port_a; /* Guest 禁绑端口 1（默认 5037） */
    uint16_t blocked_port_b; /* Guest 禁绑端口 2（默认 5555） */
    uint32_t max_msg_bytes;  /* 单次 Netlink 规范化上限（默认 65536） */
} pc_netlink_policy_t;

_Static_assert(sizeof(pc_netlink_policy_t) == 16, "pc_netlink_policy_t abi");
```

- **低开销 BPF 过滤**：
  - `getsockopt` 仅在 `level == SOL_SOCKET && optname == SO_PEERCRED` 时陷入，查 `vpid` 表翻译为 `vpid/vuid/vgid`（表外对端保持受限或 `-ENOENT` 兜底，不泄露宿主真实 PID）。
  - `bind` 复用既有拦截点，若目标为 `AF_INET`/`AF_INET6` 且端口等于 `5037` 或 `5555` 则返回 `-EACCES`。
  - `recvmsg`/`recvfrom` 仅在追踪表登记的 `AF_NETLINK` `NETLINK_ROUTE` FD 上解析 `nlmsghdr` / `ifinfomsg` / `rtattr` 链并校验边界防整数回绕，按 `q5-1 = A` 仅清理内部虚拟化残留并保留真实网络/VPN 语义。

### 4.3 `M5-1a` 编译期多态化（`pc_build_poly.h`）

新增 `tools/gen_poly_header.py`，在 CMake 配置期与 Gradle 构建期共享同一 `PC_POLY_SEED`（未显式传入时按 `q5-4` 策略派生），生成构建目录内的 `pc_build_poly.h`（**不入库**）与对应 Kotlin `BuildConfig` 常量：

| 类别 | 标识符示例 | 是否随种子多态 | 说明 |
| :--- | :--- | :--- | :--- |
| 运行时 IPC 魔数 | `PC_CTL_MAGIC`、`PC_GPU_MAGIC`、`PC_HW_MAGIC`、`PC_RING_MAGIC`、`PC_VPID_MAGIC`、`PC_BW_MAGIC`、`PC_FB_MAGIC` | **是** | 进程间瞬态协议，native 与 Kotlin 同源生成 |
| 运行时 Socket 文件名 | `ctl.sock`、`binderd.sock`、`gpu.sock`、`hw.sock` 等基名 | **是** | 仍位于 App 私有 `files/run/`（`0600`） |
| Cloaked FD 动态偏移 | `PC_CLOAK_DYNAMIC`（范围 `[8, 128]`） | **是** | 保持在 `[cloak_base, nofile)` 高槽位区间 |
| 内部环境变量名 | `PC_ENV_*` 内部引导键 | **是** | 仅内部进程间传递，不改公开 CLI 参数 |
| **磁盘持久化格式魔数** | `PC_META_WAL_MAGIC`、`PC_META_DB_MAGIC`、`PC_SPARSE_MAGIC`、`PC_EROFS_MAGIC` | **否（冻结）** | 确保跨构建升级后既有数据 100% 可读 |
| **标准 UAPI / 协议常量** | `PC_KSU_SUPER_MAGIC1/2`、`PC_KSU_IOCTL_MAGIC`、`0xDEADBEEF` | **否（冻结）** | 外部标准 ABI 契约不可改变 |

### 4.4 `M5-2a` 免费 GitHub Actions 16KB 基础镜像流水线

新增 `.github/workflows/build-rootfs-16k.yml`（全部第三方 Action 固定 40 位 commit SHA）：
1. **`build-16k-rootfs`（正例作业）**：读取 `recipes/android15_16k_gsi.json`（官方 Android 15+ ARM64 16KB GSI URL、预期 `SHA-256`、`EXPECT_SDK`、`PAGESIZE_AGNOSTIC=1`），调用 `tools/prepare_image.sh` 裁剪，再调用 `tools/scan_rootfs_align.py` 强制核验全部必需 ELF `PT_LOAD Align >= 0x4000`（`0` 违规），输出 `rootfs.profile`、`rootfs.required`、`rootfs.files.sha256` 与 `rootfs.tar.zst.sha256`（是否上传压缩镜像按单文件体量与免费额度阈值控制）。
2. **`verify-4k-reject-guard`（负例作业）**：构造含 4KB 对齐假 ELF 的最小临时 rootfs 目录，断言 `scan_rootfs_align.py` 显式非零退出且报告违规项，防止门禁退化为假绿。

### 4.5 `M5-2b` `pc.gvisor` 默认开关与 `:gpu_slot` `120Hz` 丢帧优化

- `gradle.properties`：`pc.gvisor=false`（默认 Release APK 完全剔除 `libphantom_gvisor.so` 与初始化期 `ptrace`；开发与专项测试可传 `-Ppc.gvisor=true`）。
- `:gpu_slot` 诊断与优化（`native/gpu/slot_jni.c`、`slot_ahb.c`）：在 `gpu_slot_stats.json` 增加 `max_acquire_wait_us`、`max_render_us`、`max_fence_wait_us`、`max_send_us` 四项分位指标，优化 release fence 等待策略与三槽周转避免偶发连续丢帧；保持 `crc_bad == 0`、`zero_copy == true`、`cpu_copy_bytes == 0`。
- 顺手清理 `app/src/debug/java/io/github/shtouq/phantomcore/QaActionHook.kt:65` 在高版本 SDK 的弃用告警。

### 4.6 `M5-3a` 社区配置解耦与三机回归编排

- 新增 `profiles/mem_tier/{low_6g,balanced_8g,flagship_12g}.json`、`profiles/gpu_quirks/*.json`（兼容既有 `profiles/device-quirks.json`）、`recipes/*.json` 与零依赖校验脚本 `tools/validate_profiles.py`。
- 新增 `tools/qa/run_matrix.sh`：接收 `--device-tag DEV-A|DEV-B|DEV-C` 与 `--out <dir>`，自动串联 `AC-01` ~ `AC-08`、图形与桥接抽检及 `AC-501` ~ `AC-508`，输出脱敏 `meta.txt`、`verdict.tsv` 与 `SHA256SUMS`（零序列号、零宿主机绝对路径）。
- 更新 `README.md`、`AGENTS.md` 与 `docs/USER_GUIDE.md`，同步 Phase 1 ~ Phase 5 真实架构、构建开关、目录树与 `MITNC-1.0` 声明。

---

## 5. 量化阈值拍定与 `AC-501` ~ `AC-508` 核验矩阵

| 编号 | 目标机 / 环境 | 核验动作 | 锁定量化阈值 | 原始证据 |
| :--- | :--- | :--- | :--- | :--- |
| `AC-501` | 构建机 + `DEV-A` | `/proc` 与 `uname()` 专项测试 | `mounts`/`mountinfo` `st_dev` 一致、零宿主路径/异常串泄露、`/proc/net/{unix,arp}` `EACCES`、`Seccomp: 2`、`TracerPid: 0` | `proc_sanitize_test`、`pc_proc_test` |
| `AC-502` | 构建机 + `DEV-A` | `SO_PEERCRED`、`NETLINK_ROUTE` 畸形负例、禁绑端口 | 凭据为 `vpid/vuid/vgid`、畸形报文 `100%` 安全拒收、零 FD 泄漏、保留 VPN 语义、`5037/5555` 返回 `-EACCES` | `net_cred_test`、`pc_net_test` |
| `AC-503` | 构建机 + `DEV-A` | 双种子 `PC_POLY_SEED=A/B` 构建、冒烟与跨种子读 DB | 两包 `0x4000` 全过、运行时魔数/Socket/FD 偏移互异、`DEV-A` 冒烟全过、WAL/DB 跨种子可读 | `poly_test`、双包对比 JSON、冒烟日志 |
| `AC-504` | GitHub Actions | `build-rootfs-16k.yml` `workflow_dispatch` | 正例 `0` 非 16KB ELF + `SHA256SUMS` 归档；4KB 负例作业预期变红 | Actions 运行链接与校验产物 |
| `AC-505` | 构建机 + `DEV-A` | Release 默认包核验 + `120Hz × 60s` 实测 | 默认 Release 零 `libphantom_gvisor.so`/`ptrace`；`-Ppc.gvisor=true` 编译通过；`avg_fps >= 114`、`frames_dropped < 1.0%`、`crc_bad == 0` | `unzip -l`、`gpu_slot_stats.json`、`frames.csv` |
| `AC-506` | 构建机 + `DEV-A` | 配置校验、`run_matrix.sh` 实跑与文档断链检查 | schema 校验全过、`run_matrix.sh` 产出脱敏证据包、文档 `0` 断链 | 校验日志、证据包目录 |
| `AC-507` | `DEV-A` | Phase 1 ~ 5 全量防退化回归 | `AC-01` ~ `AC-08`（`1800s` soak + `20` 次切换）、`AC-206` ~ `AC-209` 与核心抽检全过，零崩/EMFILE/LMKD | `verdict.tsv`、`SHA256SUMS` |
| `AC-508` | 构建机 + `DEV-A` | 对齐、红线、发布前、DEX、G4 扫描 | `0x4000` 全过、`REDLINE PASS`、`FAIL=0 BLOCKED=0`、`c4_gradle_deps=0`、检查 5 关键字命中 `10`、DEX QA 动作 `0`、G4 `0` 命中 | 门禁输出原文 |

---

## 6. 待 Owner 拍板确认项（最晚拍板点）

| 编号 | 问题 | 选项（推荐项标首） | 预采默认值 | 最晚拍板点 |
| :--- | :--- | :--- | :--- | :--- |
| **`q5-1`** | `NETLINK_ROUTE` 过滤边界 | **A（推荐）**：严守 `X-405`，不隐藏宿主真实 VPN `tun0` / **B**：放宽并按策略剥离 `tun0`/`ppp0` | **A** | `P5-0b` 开工前 |
| **`q5-2`** | 16KB 基础镜像 CI 构建方式 | **A（推荐）**：免费 Actions 拉取官方 Android 15+ ARM64 16KB GSI 裁剪 + 门禁 / **B**：自购 Runner 全量编 AOSP | **A** | `P5-2a` 开工前 |
| **`q5-3`** | Issue #33 遗留项并入范围 | **A（推荐）**：并入 Release 默认 `pc.gvisor=false`、`120Hz` 丢帧优化与文档同步 / **B**：继续留 Issue 单跟 | **A** | `P5-2b` 开工前 |
| **`q5-4`** | `PC_POLY_SEED` 在 CI 中的默认策略 | **A（推荐）**：CI 默认按 `git commit` / tag 派生确定性种子（兼顾多态与崩溃符号化可复现），本地发布包允许随机种子 / **B**：每次 CI 构建均使用纯随机种子 | **A** | `P5-1a` 开工前 |
