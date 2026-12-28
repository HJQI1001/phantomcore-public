# PhantomCore Phase 3（双引擎底座、软件夹层 KSU/Magisk 与虚拟分区工作台）技术方案

| 项 | 内容 |
| :--- | :--- |
| 版本 | `v1.0`（待架构复核与 Muse 审阅，第 9 节含 2 项待 Owner 拍板预案） |
| 日期 | 2026-12-26（UTC+8） |
| 需求基线 | `docs/PHASE3_PRD.md` v1.0（SHA-256 `d964ccde8d0efdbc97452c91b72870ffad26abb8ca0e2d082067ac9392ebda4e`） |
| 代码基线 | `dev` `08adb1ba9edaf965c1ed6477f62e8430d0df5db8`（PR #7 ~ PR #15 已合入；`MITNC-1.0` 已生效） |
| 读者 | 开发 shtouq（按第 3 节分期 PR 落地）、测试 shtouq（按第 7 节独立核验） |

> 路径约定：本文档仅使用仓库相对路径与 `~/phantomcore-dev/`、`~/phantomcore-qa/`；文中 `/proc`、`/dev`、`/system`、`/vendor` 均指 Android 设备或 Guest 路径。

---

## 0. 开工前必读：现有代码核查结论（F-1 ~ F-6）

以下结论均直接核查自基线 `08adb1b` 源码：

| 编号 | 事实（已核实） | 源码位置 | 对 Phase 3 方案的影响 |
| :--- | :--- | :--- | :--- |
| F-1 | 虚拟凭据表已存在：`g_pc.{ruid,euid,suid,fsuid,rgid,egid,sgid,fsgid,ngroups}` 与 `sync_slot()` 同步写入 `vpid` 表，从不调用宿主 `set*id` | `native/engine/cred.c` | `M3-1b` 协议级 KSU 免 `su` 提权直接复用既有凭据表与 `sync_slot()`，不另起平行状态 |
| F-2 | 监督进程控制总线已统一为 `files/run/ctl.sock`（`SOCK_SEQPACKET`、`0600`、`SO_PEERCRED` 校验），已有 `PC_CTL_START` ~ `PC_CTL_FDMAP_DUMP` | `native/include/pc/pc_ctl.h` | 宿主机 KSU 控制台与模块动态管理沿用 `ctl.sock` 新增 `PC_CTL_KSU_*` / `PC_CTL_OVL_*` 命令，不新开无鉴权监听端口 |
| F-3 | GPU 协议严格采用 AArch64 自然对齐结构体 + `_Static_assert`（无 `packed`），三槽 AHB 池 `PC_GPU_SLOTS=3` | `native/include/pc/pc_gpu.h` | `M3-0c` 高刷节拍扩展与全部新增 IPC 头文件一律延续自然对齐 + 显式填充 + `_Static_assert` |
| F-4 | `:gpu_probe` 隔离探测库与进程已落地，含 `JNI_OnLoad` 初始化 `pc_common_page_init()` 及调用驱动前写 `stage` 文件 | `native/gpu/probe_jni.c`、`app/.../GpuProbeService.kt` | `M3-0a` 直接扩充 `:gpu_probe` 并补轻量空初始化组件工厂，无需重复发明第二个探测进程 |
| F-5 | `/dev/__properties__` 已由监督进程以 `MAP_SHARED` 可写映射持有（文件 `0444`，Guest 只读），且 `PA_SIZE` / `PA_SIZE_SMALL` 已加 `16384` 对齐 `_Static_assert` | `native/boot/props.c` | `M3-1c` 虚拟 `resetprop` 经私有通道通知监督进程按既有原子 `serial` + `futex` 规则原地更新，避免 Guest 直接写共享区 |
| F-6 | 高槽位隐藏 FD 区间 `[cloak_base, nofile)` 已在 `DEV-A` 实测通过（`32704+`，`close`/`dup`/`fcntl` 对 Guest 均返 `-EBADF`） | `native/engine/fdcloak.c` | `M3-1a` OverlayFS 与元数据 DB 的内部 FD 必须继续走 `pc_cloak_fd()`，**严禁改写为固定的 `[960, 1023]` 低区间** |

---

## 1. 选型、许可证与依赖清单（G6：`MITNC-1.0` + 第三方隔离）

### 1.1 明确拒绝的路线

1. **拒绝导入期/运行期二进制修补 Guest `libc.so`**：向不同 OEM / Android 版本 `libc.so` 插入新节区做入口跳板，会破坏 `16KB` 对齐、RELRO、PAC/BTI 且跨厂商维护成本失控；继续保持现有 Seccomp-BPF + `SIGSYS` 兜底（ULX）与 `gVisor systrap` 双后端路线。
2. **拒绝跨进程 IPC 结构体使用 `__attribute__((packed))`**：ARM64 上存在非对齐访问与 ABI 漂移风险；统一自然对齐 + `_Static_assert`。
3. **拒绝引入商业后台、高敏伪装与 GPL 链接依赖**：详见 `docs/PHASE3_PRD.md` §4.1。

### 1.2 依赖与许可证清单

| 组件 | 固定点 / 版本策略 | 许可证 | APK 增量预算 | 隔离边界 |
| :--- | :--- | :--- | :--- | :--- |
| PhantomCore 自研代码与文档 | 本仓 | **`MITNC-1.0`**（`LicenseRef-MITNC-1.0`） | — | 见根目录 `LICENSE` |
| `google/gfxstream`、`rutabaga_gfx`、`Mesa`/`libdrm` | 沿用 Phase 2 `third_party/README.md` | Apache-2.0 / BSD-3-Clause / MIT | 已计入 `7.85 MiB` | 已列入 `NOTICE` |
| `google/gvisor`（`systrap` 平台） | `go` 分支固定提交 `07529b78c8cbbf55439a6362d2fa3863cce2a241`（仅裁剪 `systrap` 平台） | **Apache-2.0** | **`<= 35 MiB`**（超限需回报） | 以独立 `libphantom_gvisor.so` 放入 `nativeLibraryDir`，经 Gradle 开关 `pc.gvisor=false` 可完全剔除；不重授权，补录 `NOTICE` |
| `profiles/device-quirks.json` | 随仓维护 | **MIT** | `< 32 KiB` | 声明式 JSON 规则，不执行任何动态脚本 |
| 离线 `e2fsprogs` / `erofs-utils`（开发机可选） | 发行版工具 | GPLv2（仅 CLI） | `0`（不进 APK） | 严格进程外独立 CLI 调用 |

---

## 2. 范围边界与红线（G1–G8）

- 只实现 `docs/PHASE3_PRD.md` 第 4 节 `M3-0` ~ `M3-2`；融合模式与隐身真后台留 Phase 4；全量 `/proc` & `NETLINK_ROUTE` 净化与 CI 编 16KB 镜像留 Phase 5。
- 零 Root、零 KVM/Gunyah、零 `mount()`、零 Linux 命名空间、零 `.ko`/KPM、零 `io_uring`、零 `SECCOMP_RET_USER_NOTIF`、零 `execmod`。
- 仓库隔离：严禁访问 `wts112/phantomcore-vault`；未经授权不推送 `wts112/phantomcore-public`。

---

## 3. 仓库增量目录、模块划分与分期 PR 顺序

### 3.1 增量目录规划

```text
native/
  include/pc/
    pc_probe.h           统一能力探针结构体（自然对齐 + _Static_assert）    [M3-0a]
    pc_backend.h         多后端抽象虚表 pc_backend_ops_t                    [M3-0b]
    pc_overlay.h         用户态多层 OverlayFS 与 Whiteout 协议               [M3-1a]
    pc_ksu.h             双协议 KSU（reboot Supercall + 可选 prctl）         [M3-1b]
    pc_zygisk.h          无 ptrace Zygisk API v4 回调表定义                  [M3-1c]
    pc_meta.h            双态分区 Sidecar 元数据 DB 记录与 WAL 协议          [M3-2a]
  engine/
    overlay.c            多层路径解析、Whiteout、getdents64 合并、dirfd 表   [M3-1a]
    ksu_trap.c           reboot/prctl 拦截、匿名 [ksu_driver] FD 与 ioctl    [M3-1b]
    meta_hook.c          stat/chmod/chown/xattr/mknod 伴随元数据挂载         [M3-2a]
  ksu/                   宿主侧 KSU 策略仓、App Profile 校验                 [M3-1b]
  workbench/             sparse 展开、EROFS 只读提取、WAL 元数据 DB 实现     [M3-2a]
  guest/
    pc_overlay_test.c    OverlayFS 与双 UID 视图隔离真机测试                 [M3-1a]
    pc_ksu_test.c        KSU 双协议与零 su 校验真机测试                      [M3-1b]
    pc_resetprop.c       虚拟 resetprop CLI（走监督进程私有通道）            [M3-1c]
    pc_vmount.c          虚拟 mount --bind CLI 垫片                          [M3-1c]
    pc_zygisk_harness.c  Zygisk API v4 回调与 maps 过滤原生验证夹具          [M3-1c]
  host_tests/
    overlay_test.c ksu_test.c meta_test.c backend_test.c quirks_test.c
app/src/main/java/io/github/shtouq/phantomcore/
  probe/                 PhantomAppComponentFactory、QuirksMatcher.kt        [M3-0a]
  ksu/                   KsuConsoleActivity.kt、KsuRepository.kt、ModuleInstaller.kt
  recovery/              RecoveryJournalV3.kt、RollbackRetention.kt、SafeMode.kt
                         PhoneInjectionAnalyzer.kt
  clone/                 HostSystemCloner.kt
  diag/                  CrashReportBundle.kt、GuestStopReceiver.kt
app/src/main/res/xml/
  network_security_config.xml    禁明文 HTTP、保留标准 TLS 校验              [M3-2e]
  pc_file_paths.xml              最小化 diag_exports/ 与 share_staging/      [M3-2e]
profiles/
  device-quirks.json     MIT 声明式机型怪癖与降级规则表                      [M3-0a]
tools/
  build_gvisor.sh        gVisor systrap arm64 可复现裁剪构建与对齐审计       [G0/M3-0b]
.github/workflows/
  ci-symbols.yml         构建注入 gitCommitSha 并归档剥离符号包              [M3-2e]
  crash-symbolize.yml    Issue 触发 llvm-symbolizer 还原与去重打标           [M3-2e]
```

### 3.2 分期 PR 顺序（均指向 `dev`）

每个功能 PR 合入前必过 `check_align.sh`、`redline_scan.sh`、`verify_prerelease.sh`（`FAIL=0 BLOCKED=0`）与 `DEV-A` 冒烟（`AC-01` ~ `AC-07`）。

| 步 | PR 分支 | 内容 | 退出判据 |
| :--- | :--- | :--- | :--- |
| `P3-0a` | `feat/m3-0a-probe-quirks` | `:gpu_probe` 扩展为统一能力探针 + 空初始化组件工厂 + `device-quirks.json` | 满足 `AC-301` |
| `G0` | `spike/m3-gvisor-g0`（限时 5 工作日验证分支） | `gVisor systrap` 交叉编译、16KB 对齐、免 Root 启动及共享 socket 握手 | 4 项硬判据全过才开 `P3-0b` gVisor 接入 |
| `P3-0b` | `feat/m3-0b-backend-vtable` | `pc_backend_ops_t` 虚表（ULX 适配 + gVisor 接入，若 G0 通过） | 满足 `AC-302` |
| `P3-0c` | `feat/m3-0c-refresh-pacer` | 高刷呈现节拍器（`Display.Mode` + `setFrameRate` + `PC_GPU_SET_PACE`） | 满足 `AC-303` |
| `P3-1a` | `feat/m3-1a-overlayfs` | 纯用户态多层 OverlayFS + Whiteout + `getdents64` + 按 UID 隔离 | 满足 `AC-304` |
| `P3-1b` | `feat/m3-1b-ksu-core` | 双协议 KSU（`reboot` Supercall + 可选 `prctl`）+ 宿主机无痕控制台 | 满足 `AC-305` |
| `P3-1c` | `feat/m3-1c-modules-zygisk` | 模块 `.zip` 防炸弹安装、虚拟 `resetprop`/`mount`、Zygisk v4 夹具 | 满足 `AC-306` |
| `P3-2a` | `feat/m3-2a-dual-partitions` | 双态虚拟分区 + WAL Sidecar DB + `_a`/`_b` 槽位 + Sparse/EROFS 工具 | 满足 `AC-307` |
| `P3-2b` | `feat/m3-2b-recovery-v3` | 事务级 Recovery v3 + 自动清理规则 + 一键安全模式 | 满足 `AC-308` |
| `P3-2c` | `feat/m3-2c-phone-injection` | `PhoneInjectionAnalyzer` + VFS Whiteout 可逆封存 | 满足 `AC-309` |
| `P3-2d` | `feat/m3-2d-host-clone` | `HostSystemCloner` 只读体检与闭包门禁 | 满足 `AC-310` |
| `P3-2e` | `feat/m3-2e-diag-hardening` | 纯 GitHub 崩溃符号化 + 宿主硬安全配置加固 + 全量回归 | 满足 `AC-311`、`AC-312` |

---

## 4. M3-0 技术设计：探针、双引擎与高刷节拍

### 4.1 统一能力探针（`pc_probe.h`）与怪癖规则表

扩充现有 `native/gpu/probe_jni.c`（保留调用前写 `stage` 文件机制），并新增 `PhantomAppComponentFactory` 为 `:gpu_probe` 进程返回轻量空 `Application`，将探测冷启耗时压至 `< 150ms`。

```c
typedef enum {
    PC_SC_PROBE_ALLOW   = 0,
    PC_SC_PROBE_TRAP_OK = 1,
    PC_SC_PROBE_EPERM   = 2,
    PC_SC_PROBE_KILL    = 3
} pc_sc_probe_res_e;

typedef struct pc_host_caps {
    uint32_t host_api_level;
    uint32_t host_page_size;
    uint32_t kernel_major;
    uint32_t kernel_minor;
    uint32_t kernel_patch;
    uint32_t cpu_core_count;
    uint64_t total_ram_bytes;
    uint64_t total_swap_bytes;
    uint32_t shm_backend;              /* 0:memfd 1:O_TMPFILE 2:unlink_tmp */
    uint32_t has_pidfd_open;
    uint32_t seccomp_reboot_res;       /* 仅在 fork 子进程内探测，防污染探测进程 */
    uint32_t seccomp_mount_res;
    uint32_t seccomp_prctl_res;
    uint32_t seccomp_setresuid_res;
    uint32_t recommended_gpu_path;     /* 0:vk 1:gles 2:shm */
    uint32_t vk_api_version;
    uint32_t vk_has_ahb_ext;
    uint32_t vk_has_sync_fd;
    uint32_t quirk_blocked_aggressive; /* 命中高危规则时置 1 */
    uint32_t reserved;
    char     kernel_release[128];
    char     soc_model[64];
    char     host_gl_renderer[128];
    char     quirk_reason_code[64];
} pc_host_caps_t;

_Static_assert(sizeof(pc_host_caps_t) == 472, "pc_host_caps_t abi");
```

- 嵌套 Seccomp 探测**必须**在 `fork()` 子进程内执行并由父进程 `waitpid` 解读退出信号（`SIGSYS`/`SIGKILL`），确保即使宿主内核直接 `KILL_PROCESS` 也不会中断主探针回写 JSON。
- `profiles/device-quirks.json` schema：`{"schema": "pc-device-quirks-v1", "rules": [{"rule_id", "match_kernel_prefix", "match_soc_regex", "match_gl_renderer_regex", "action", "user_notice_key"}]}`。支持的 `action` 枚举：`FORCE_SAFE_BACKEND`、`FORCE_GLES_TRANSLATE`、`DISABLE_HIGH_REFRESH`。

### 4.2 多后端抽象虚表（`pc_backend.h`）与 `gVisor systrap` G0 闸门

```c
typedef enum {
    PC_BACKEND_ULX_C17        = 0,  /* 默认主线：纯 C17 ULX + Seccomp-BPF + binderd */
    PC_BACKEND_GVISOR_SYSTRAP = 1   /* 双引擎高兼容后端：Apache-2.0 gVisor systrap */
} pc_backend_kind_e;

typedef struct pc_backend_ctx pc_backend_ctx_t;

typedef struct pc_backend_ops {
    pc_backend_kind_e kind;
    int  (*init)(pc_backend_ctx_t **out, const char *instance_dir, const pc_host_caps_t *caps);
    int  (*start_guest)(pc_backend_ctx_t *ctx, int boot_mode);
    int  (*pause_guest)(pc_backend_ctx_t *ctx);
    int  (*resume_guest)(pc_backend_ctx_t *ctx);
    int  (*stop_guest)(pc_backend_ctx_t *ctx, uint32_t timeout_ms);
    void (*destroy)(pc_backend_ctx_t *ctx);
} pc_backend_ops_t;
```

- **共享服务契约**：无论运行在 `ULX_C17` 还是 `GVISOR_SYSTRAP`，Guest 侧均经同一 `files/run/gs/` 私有域套接字目录接入 `:gpu_slot`（`pc_gpu` / `kumquat-gpu-0`）与 `:hw_bridge`（`pc_hw`）。
- **`gVisor systrap` G0 限时 5 工作日可行性闸门（4 项硬判据，全过才合入）**：
  1. **体积与对齐**：`GOOS=linux GOARCH=arm64` + 裁剪仅保留 `systrap` 平台后，产物 `libphantom_gvisor.so` 经 `check_align.sh` 全部 `LOAD Align == 0x4000`，压缩前单文件 `<= 35 MiB`；
  2. **免 Root 真机启动**：在 `DEV-A`（`untrusted_app` 沙箱，无 Root/KVM/`mount()`/命名空间）下由 `nativeLibraryDir` 启动，成功运行最小静态 ELF 并打印预期校验字节后正常退出（退出码 `0`）；
  3. **红线洁净**：热路径零 `ptrace`（仅允许 gVisor stub 初始化期短时 `ptrace` 并立即 `PTRACE_DETACH`，且须提供 `pc.gvisor` 开关一键剔除）；禁用 `io_uring`、`SECCOMP_RET_USER_NOTIF`、Root、KVM、`mount()`、命名空间，通过 `redline_scan.sh` 与本机路径泄露扫描（`0` 命中）；
  4. **共享总线握手**：沙箱内进程经 Unix 域套接字完成一次 `:gpu_slot` 或 `:hw_bridge` `HELLO` 握手并正确收回响应。

- **G0 闸门实测结论（2026-12-26，Owner 拍板条件通过）**：`libphantom_gvisor.so` 体积 `7.44 MiB <= 35 MiB`、`3/3 LOAD Align=0x4000`、`DEV-A` 真实 `u:r:untrusted_app:s0` 沙箱 `EXIT_CODE=0`、`svc #0` 拦截与 `:gpu_slot` `pc_gpu` 握手通过、零 `avc: denied`。鉴于 gVisor arm64 上游仅支持 `4KB`/`64KB` 页，默认主线仍锁定 `ULX_C17`；非 4KB 宿主（如 16KB `DEV-B`）、命中高危怪癖或 `pc.gvisor=false` 时一律自动回落 `ULX_C17`。

### 4.3 高刷呈现节拍器（扩展 `pc_gpu.h`）

在 `native/include/pc/pc_gpu.h` 新增消息 `PC_GPU_SET_PACE = 8`，并保持向后兼容：

```c
typedef struct pc_gpu_pace {
    uint32_t target_hz;   /* 请求档位：30 / 60 / 90 / 120 / 144 / 185 */
    uint32_t clamped_hz;  /* 经宿主 Display.Mode 物理上限钳制后的实际档位 */
    uint64_t interval_ns; /* 1000000000ULL / clamped_hz */
} pc_gpu_pace_t;

_Static_assert(sizeof(pc_gpu_pace_t) == 16, "pc_gpu_pace_t abi");
```

- 宿主 `GuestSurfaceView` 在 `surfaceCreated` / `displayChanged` 读取 `Display.supportedModes`，将请求档位钳制到 `<= max_supported_hz` 并调用 `Surface.setFrameRate(clampedHz, FRAME_RATE_COMPATIBILITY_FIXED_SOURCE)`；
- `pc_gfxdemo` 按 `clamped_hz` 计算 `CLOCK_MONOTONIC` 绝对截止时间（替代固定周期睡眠），避免漂移与空帧灌水；`frames.csv` 记录真实 `host_mono_ns` 与抽样 CRC。

---

## 5. M3-1 技术设计：OverlayFS、协议级 KSU 与无 `ptrace` Zygisk

### 5.1 纯用户态多层 OverlayFS（`native/engine/overlay.c`）

- **优先级栈**：`[模块 N ... 模块 1] → [用户增量层] → [只读基础层]`。所有层均为宿主私有目录，零 `mount()`。
- **Whiteout 与负缓存**：支持字符设备 `0:0`（若源自只读解包且元数据 DB 标记）及约定 `.wh.<name>` 标记文件；命中即终止向下穿透并返回 `-ENOENT`。
- **`getdents64()` 合并与稳定游标**：打开目录时按层构建规范化条目快照（去重保留最高优先级，剔除被 Whiteout 掩盖项与 `.wh.*` 自身），存入经 `pc_cloak_fd()` 保护的高槽位会话对象，确保多次 `getdents64` / `lseek` 分页稳定无漏无重。
- **`dirfd` 规范化与防逃逸**：维护 `fd -> canonical_guest_path` 表，拦截 `*at(dirfd, pathname, ...)` 时先拼接再执行词法规范化与符号链接逐跳边界校验，越界 `../` 止于虚拟根或拒访。
- **按 UID 视图隔离**：检查当前进程 `vuid` 的 `umount_modules` 标志；置位时直接绕过全部模块层仅访问基础层，并在 `/proc/self/maps` 合成过滤中剔除模块路径与内部库痕迹。
- **边界与限制（M3-1a 实装口径）**：下层目录 `rename` 遵循 `redirect_dir=off` 语义返回 `-EXDEV`，下层符号链接 `rename` 在 `upper` 层重建；扩展属性（xattr）持久化留待 `M3-2a` Sidecar 元数据 DB；固定容量上限为 `PC_OVL_MAX_MODULES=16`、`PC_OVL_DIRFD_SLOTS=64`、`PC_OVL_SNAP_CAP=128 KiB`、`PC_OVL_NAMES_CAP=64 KiB`。

### 5.2 协议级 KernelSU 与宿主机无痕控制台（`native/engine/ksu_trap.c`）

```c
#define PC_KSU_SUPER_MAGIC1 0xFEE1DEADu
#define PC_KSU_SUPER_MAGIC2 0x28121969u
#define PC_KSU_PRCTL_OPT    0xDEADBEEFu

#define PC_KSU_FLAG_ALLOW_SU       1u
#define PC_KSU_FLAG_UMOUNT_MODULES 2u

typedef struct pc_ksu_profile {
    uint32_t uid;
    uint32_t flags;             /* PC_KSU_FLAG_* */
    uint32_t target_uid;        /* 默认 0 */
    uint32_t target_gid;        /* 默认 0 */
    uint64_t cap_effective;
    char     package_name[128];
    char     selinux_domain[64];
} pc_ksu_profile_t;

_Static_assert(sizeof(pc_ksu_profile_t) == 216, "pc_ksu_profile_t abi");
```

- **新版主协议**：在 `seccomp_filter` 拦截 `__NR_reboot`（`magic1 == 0xFEE1DEAD && magic2 == 0x28121969`）校验调用者 `vuid`；授权方获得由 `pc_cloak_fd()` 管理的虚拟匿名 `[ksu_driver]` FD，后续 `ioctl` 覆盖 `GET_INFO`、`GRANT_ROOT`、`GET_APP_PROFILE`、`SET_APP_PROFILE`、`UID_GRANTED`、`UID_SHOULD_UMNT`。
- **可选旧版兼容**：`legacy_prctl_compat` 默认关闭；开启后仅授权 UID 响应 `prctl(0xDEADBEEF, ...)`，非授权 UID 恒定时间快速返回 `-EINVAL`。
- **免 `su` 原地提权**：`GRANT_ROOT` 复用 `native/engine/cred.c` 的虚拟凭据结构，将 `euid/suid/fsuid` 设为 `target_uid`（默认 `0`）并调用 `sync_slot()`；磁盘零 `su` 二进制。
- **控制面**：在 `native/include/pc/pc_ctl.h` 末尾追加 `PC_CTL_KSU_SYNC`、`PC_CTL_KSU_STATUS`、`PC_CTL_OVL_RELOAD`（维持 `SOCK_SEQPACKET` + `0600` + `SO_PEERCRED` 校验），由宿主 `KsuConsoleActivity` 读写本地加密/私有数据库后统一下发。Guest 侧 `ioctl(PC_KSU_IOCTL_SET_APP_PROFILE)` 恒返回 `-EPERM`，防止已授权 UID 越权修改他人策略。

### 5.3 模块生命周期、垫片与无 `ptrace` Zygisk API v4

- **模块安装防炸弹校验**（`ModuleInstaller.kt`）：规范化 ZIP 条目名拒收绝对路径与 `../`（Zip Slip）；限制最大条目数 `<= 4096`、单文件 `<= 64 MiB`、解压总字节 `<= 512 MiB`、压缩比 `<= 50x`；校验 `module.prop` 必填字段与安全字符集。
- **脚本垫片**：
  - `pc_resetprop`：通过 `ctl.sock` 请求监督进程 `native/boot/props.c` 按原子 `serial` + `futex` 机制原地更新共享属性区，支持只读属性修改与查询；
  - `pc_vmount`：将 `mount --bind <src> <dst>` 解析为白名单参数发往 OverlayFS 动态绑定表，绝不调用宿主 `mount()`。
- **无 `ptrace` Zygisk API v4（`pc_zygisk.h`）**：定义标准 `ApiTable` 函数指针布局，支持 `zygisk_module_entry`、`pre`/`postAppSpecialize`、`pre`/`postServerSpecialize`、`ZYGISK_OPTION_DLCLOSE_MODULE_LIBRARY` 与 `ZYGISK_OPTION_FORCE_DENYLIST_UNMOUNT`；Phase 3 以 `pc_zygisk_harness` 原生夹具验证完整 ABI 生命周期与 `maps` 过滤。

---

## 6. M3-2 技术设计：双态分区、Recovery v3、注入封存、克隆与排错闭环

### 6.1 双态虚拟分区与 Sidecar 元数据 DB（`pc_meta.h`）

```c
typedef struct pc_meta_entry {
    uint64_t path_hash;        /* 规范化 Guest 路径的 64 位哈希（配合键校验表） */
    uint64_t rdev;
    uint32_t uid;
    uint32_t gid;
    uint32_t mode;             /* 含 04755 / 02755 等特殊位 */
    uint32_t flags;            /* bit0: has_selinux, bit1: whiteout, bit2: deleted */
    char     selinux_ctx[128];
} pc_meta_entry_t;

_Static_assert(sizeof(pc_meta_entry_t) == 160, "pc_meta_entry_t abi");
```

- **WAL 原子持久化与压缩阈值**：变更先追加写入 `meta.wal` 并 `fdatasync()`；单文件 `meta.wal` 达到 **`PC_META_WAL_COMPACT_BYTES = 65536`（64 KiB）** 时触发 `fcntl(F_SETLKW)` 互斥压缩（`meta.db.tmp` → `fsync()` → `rename()` 原子替换快照，再以空 `meta.wal.new` → `fsync()` → `rename()` 截断旧日志）。运行态引擎内存表上限为 **`PC_META_MAX_ITEMS = 2048`**，单路径键上限 **`PC_META_KEY_MAX = 512`**。进程强杀重启时重放未归档 WAL 记录；若末尾存在掉电半写或 CRC 校验失败记录，安全截断停止且保留全部已提交记录。
- **`_a` / `_b` 槽位与离线工具**：实例 `slots.json` 维护活跃槽位与只读镜像哈希；`native/workbench/` 实现 Android Sparse（`0xED26FF3A`：RAW/FILL/DONT_CARE/CRC32）流式展开与 EROFS（`0xE0F5E1E2`）只读清单/文件提取。

### 6.2 事务级 Recovery v3 与一键安全模式

- **状态机**：`STAGING → VERIFYING → APPLYING → COMMITTED`（任意异常经 `ROLLED_BACK` 恢复基线快照并记录 `FAILED` 与 `recovery-install.log`）。
- **原子落盘**：所有 `journal.json`、`retention.json` 一律采用 `临时文件 → fsync → ATOMIC_MOVE`。
- **回滚清理策略**：`pinnedByUser == true` 永不自动删除；其余快照须同时满足 **`age > 7 天` && `successfulColdBoots >= 3` && `lastBootSucceeded == true`**，且仅在实例停机阶段执行清理。
- **一键安全模式**：`SafeMode.disableAllPatchesAndRoot(instanceId)` 置位 `safe_mode.flag`，下次启动跳过所有模块 Overlay 层、Zygisk 与 KSU 提权，解除 PhoneInjection 封存，完整保留 `userdata`。

### 6.3 PhoneInjection 定向分析与封存

- `PhoneInjectionAnalyzer.kt` 对候选 APK/包实施 ZIP 条目数/总字节/CRC/`resources.arsc` 防炸弹预算校验，定位同时具备 `res/xml/telephony_injection.xml` 与 `android.uid.phone` 的注入组件，生成 `phone_injection_plan.json`（目标路径、原因、SHA-256）。
- 启用时在 VFS Overlay 层写入对应 Whiteout 条目实现可逆封存；原始系统镜像字节保持只读不变。

### 6.4 克隆本机系统（免 Root 只读体检）

- `HostSystemCloner.kt` 严格在当前 `untrusted_app` 权限下只读枚举 `/system`、`/system_ext`、`/product`、`/vendor` 关键入口，分类输出：可读文件清单、SELinux 拒读清单（`EACCES`/`ENOENT`）、`scan_rootfs_align` 16KB 对齐状态、`DT_NEEDED` 依赖闭包缺失项。
- 仅当基线必需可执行文件及其完整 `DT_NEEDED` 闭包全部可读且满足页大小门禁时，才组装为只读实例 rootfs；存在任何拒读缺口时**返回 `CLONE_INCOMPLETE` 并明确拒绝组装**，绝不试图绕过 SELinux 或提权。

### 6.5 纯 GitHub 崩溃符号化闭环与宿主硬安全加固

- **构建归档（`ci-symbols.yml`）**：编译期注入 `BuildConfig.GIT_COMMIT_SHA`；Release 构建将剥离的 unstripped Native 符号打包为 `phantomcore-symbols-<sha>.tar.zst` 上传 Release 资产。
- **自动符号化（`crash-symbolize.yml`）**：监听 `issues: [opened, edited]`，正则校验并提取 `gitCommitSha` 与脱敏地址帧 → 下载对应符号包 → `llvm-symbolizer` 还原文件名/行号 → 堆栈指纹查重并自动评论打标（零私有服务器、客户端零写入令牌）。
- **脱敏预览**：客户端生成 `CrashReportBundle`（剥离本机绝对路径、序列号、账号、环境变量与令牌），提供「一键预填 GitHub Issue」与「仅导出脱敏包」双按钮。
- **宿主安全配置显式加固**：
  - `res/xml/network_security_config.xml`：`cleartextTrafficPermitted="false"`，全站默认标准系统证书链验证（严禁自定义恒 `true` 校验器）；
  - `res/xml/pc_file_paths.xml`：仅允许 `cache-path` 下的 `diag_exports/` 与 `share_staging/`，严禁 `root-path`；
  - `GuestStopReceiver`：`android:exported="false"`，核验每次启动随机生成的 `actionToken` 与 `instanceId`。

---

## 7. 量化阈值拍定与 `AC-301` ~ `AC-312` 验收对照

### 7.1 拍定 PRD 第 5 节“待架构确认”阈值

| 项 | 拍定值 | 依据 |
| :--- | :--- | :--- |
| `AC-302` `gVisor systrap` 单文件体积上限 | `<= 35 MiB`（`36,700,160` 字节） | 裁剪仅保留 `systrap` 平台并 strip，留足 arm64 Go 运行时余量且控制 APK 膨胀 |
| `AC-303` 高刷节拍达标比例 | `avg_fps >= 0.90 * clamped_hz`、`crc_bad == 0`、`seq` 严格递增 | 考虑前台系统调度与热降频，留 10% 容差，同时禁止虚报超出物理上限 |

### 7.2 验收对照表

| AC | 目标机 | 执行步骤 | 通过判据 | 必交证据 |
| :--- | :--- | :--- | :--- | :--- |
| `AC-301` | `DEV-A`（B/C `BLOCKED`） | 运行 `:gpu_probe` 扩展探针 + 注入模拟规则 | 耗时 `< 150ms`、JSON 字段完整、规则命中降级且 UI 存活 | `probe_caps.json`、耗时与命中日志 |
| `AC-302` | 构建机 + `DEV-A` | `build_gvisor.sh` + `check_align.sh` + `redline_scan.sh` + 沙箱运行 | 虚表 ULX 无退化；G0 四项全过或诚实报告不通过 | 体积/对齐/红线原文、启动与握手日志 |
| `AC-303` | `DEV-A` | `30Hz` 与宿主最高档各跑 `60s` + 超上限请求测试 | `avg_fps >= 0.90 * clamped_hz`、`crc_bad == 0`、超限被钳制 | `frames.csv`、`dumpsys display`、截图 SHA-256 |
| `AC-304` | 构建机 + `DEV-A` | `overlay_test` + `pc_overlay_test` | 三层优先级、Whiteout、`getdents64`、防逃逸、按 UID 隔离全过 | 测试原文与双 UID 对照 |
| `AC-305` | `DEV-A` | `pc_ksu_test` + 控制台切换 + `find` 扫 `su` | 双协议按授权生效、未授权 `-EINVAL`、宿主 `Uid != 0`、零 `su`/管理器 | 测试日志、`/proc/<pid>/status`、扫描输出 |
| `AC-306` | 构建机 + `DEV-A` | 示例模块安装/停用/卸载 + 恶包拒收 + `pc_zygisk_harness` | 恶包 100% 拒收、虚拟 `resetprop`/`mount` 生效、Zygisk v4 回调与 `maps` 过滤过 | 单测与夹具日志、拒收记录 |
| `AC-307` | 构建机 + `DEV-A` | `meta_test` + 强杀恢复 + Sparse/EROFS 对比 | WAL 零丢失、`_a`/`_b` 一致、提取哈希一致 | `meta_test` 输出、强杀前后对比 |
| `AC-308` | `DEV-A` | 正常提交 + `APPLYING` 强杀回滚 + 清理规则 + 安全模式 | 自动回滚哈希不变、未置顶过期快照清理而置顶保留、安全模式保 `userdata` | journal、SHA-256 对照、安全模式日志 |
| `AC-309` | 构建机 + `DEV-A` | 合规样本与畸形包输入 `PhoneInjectionAnalyzer` | 合规样本输出计划并可逆封存，畸形包被拒，原字节不变 | 单测、JSON 与前后对照 |
| `AC-310` | `DEV-A` | 运行 `HostSystemCloner` 只读扫描 | 输出可读/拒读/对齐/闭包完整报告；缺口明确拒绝组装 | 体检报告 JSON 与退出码 |
| `AC-311` | `DEV-A` | 重跑 `AC-01`~`AC-08`（1800s soak）、`AC-206`~`AC-209` | 全项不低于 Phase 2 `DEV-A` 收口基线 | 证据包、`verdict.tsv`、`SHA256SUMS` |
| `AC-312` | 构建机 + `DEV-A` | Actions 样本演练 + 脱敏包扫描 + Manifest/门禁检查 | 堆栈还原成功、脱敏包零泄密、明文/越权配置禁绝、`FAIL=0 BLOCKED=0` | Actions 日志、扫描与门禁原文 |

---

## 8. 风险与未验证内容

本文档仅完成了对 `dev` `08adb1b` 源码的静态核查与架构设计，**尚未编写 Phase 3 代码，也未在真机或构建机执行任何 Phase 3 测试**。具体未验证：

- `google/gvisor` `systrap` `G0` 闸门已在 `DEV-A`（4KB 页）上经 Owner 条件通过，但完整 Guest rootfs 启动仍以 `ULX_C17` 为主线，16KB 宿主自动回落 `ULX_C17`。
- `DEV-A` 非特权视角下 `/system` 及其依赖库实际被宿主 SELinux 阻断的具体范围（须由 `P3-2d` 实测确认）。
- `DEV-B`（16KB）与 `DEV-C`（老核 Adreno 512）全部基线仍为 `BLOCKED`。

---

## 9. 待 Owner 拍板事项（不阻塞 `P3-0a` 启动）

| 编号 | 问题 | 推荐选项 | 最晚拍板点 | 状态 |
| :--- | :--- | :--- | :--- | :--- |
| `q3-1` | 若 `gVisor systrap` G0 闸门（5 工作日）未通过，如何处置 | **A（推荐）**：保留 `pc_backend_ops_t` 虚表与 `pc.gvisor=false` 默认值，暂不接入 gVisor，聚焦在成熟 C17 ULX 上完成 `M3-1` / `M3-2`；另带实测数据评估备选方案 | G0 闸门结束前 / 开启 `P3-0b` 前 | 已拍板（2026-12-26：G0 条件通过，热路径零 ptrace；默认仍走 ULX_C17，16KB 机自动回落，保留 pc.gvisor 开关） |
| `q3-2` | 若 `DEV-A` 实测本机克隆因宿主 SELinux 无法构成完整 `DT_NEEDED` 闭包 | **A（推荐）**：如实展示体检缺口并拒绝组装，同时引导用户走官方 GSI 导入；不提供任何绕过权限或借壳提权入口 | 开启 `P3-2d` 前 | 按 PRD v1.1 `M3-2d` 方案 A 落地（待 Owner 复核签收） |
