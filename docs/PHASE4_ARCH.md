# PhantomCore Phase 4（融合模式、隐身真后台与宿主系统桥接）技术方案

| 项 | 内容 |
| :--- | :--- |
| 版本 | `v1.0`（待架构复核与 Muse 审阅，第 6 节含 2 项待 Owner 拍板预案） |
| 日期 | 2026-12-28（UTC+8） |
| 需求基线 | `docs/PHASE4_PRD.md` v1.0（PR #34，SHA-256 `40dadca1fc1191f4264eda035acecb39463eed8acf18d909308130903970e7ca`） |
| 代码基线 | `dev` `a27f3f913e6b9f310a498b261894145b57746399`（PR #16 ~ PR #32 已合入；`MITNC-1.0` 已生效） |
| 读者 | 开发 shtouq（按第 3 节分期 PR 落地）、测试 shtouq（按第 5 节独立核验） |

> 路径约定：本文档仅使用仓库相对路径与 `~/phantomcore-dev/`、`~/phantomcore-qa/`；文中 `/proc`、`/dev`、`/system` 均指 Android 设备或 Guest 路径。

---

## 0. 开工前必读：现有代码核查结论（F-1 ~ F-6）

以下结论均直接核查自基线 `a27f3f9` 源码：

| 编号 | 事实（已核实） | 源码位置 | 对 Phase 4 方案的影响 |
| :--- | :--- | :--- | :--- |
| F-1 | 监督进程控制总线 `files/run/ctl.sock`（`SOCK_SEQPACKET`、`0600`、`SO_PEERCRED` 校验）已定义 `PC_CTL_START` ~ `PC_CTL_VMOUNT = 14` | `native/include/pc/pc_ctl.h` | Phase 4 直接追加 `15` ~ `17`，复用既有鉴权总线，不另开监听端口 |
| F-2 | GPU 协议已定义 Guest↔`:gpu_slot` 消息 `1..8`（含 `PC_GPU_SET_PACE = 8`）与 `:gpu_slot`↔主进程 `PC_OUT_HELLO..PC_OUT_PACE = 1..4`，全为自然对齐 + `_Static_assert` | `native/include/pc/pc_gpu.h` | `M4-0a` 直接追加 `PC_GPU_SET_SINK = 9` 与 `PC_OUT_SINK = 5`，向后兼容既有三槽 AHB 池 |
| F-3 | `:hw_bridge` 协议已定义通道 `PC_CH_CODEC=1`、`PC_CH_AUDIO=2`、`PC_CH_SENSOR=3`、`PC_CH_INPUT=4`，消息上限 `4096u` | `native/include/pc/pc_hw.h` | `M4-2a` / `M4-2b` 直接追加通道 `PC_CH_IME = 5` 与 `PC_CH_BRIDGE = 6`，复用单进程多路复用与 FD 审计 |
| F-4 | `pc_vpid_entry_t` 已保存 `host_pid`、`host_starttime`（`/proc/<pid>/stat` 第 22 字段）及 `guest_exe[192]` | `native/include/pc/pc_vpid.h` | `M4-0b` 发送 `SIGSTOP`/`SIGCONT` 前强制复核 `state == PC_VP_LIVE` 与实时 `host_starttime`，从根源防宿主 PID 复用误冻 |
| F-5 | `ScopedFileProvider` 已以零 AndroidX 依赖实现，严格限定 `<cache-path>` 下 `diag_exports` 与 `share_staging` 两个只读别名并防逃逸 | `app/.../diag/ScopedFileProvider.kt` | `M4-2b` 受控文件分享直接复用 `share_staging/` 与 `FLAG_GRANT_READ_URI_PERMISSION`，严禁扩权暴露 `files-path`/`root-path` |
| F-6 | `tools/verify_prerelease.sh` 检查 2 第 149 行当前拦截 `zygisk|overlay|overlayfs|fastboot|recovery|coherence|hal|gpu_probe|system_server|launcher|surfaceflinger|zygote` | `tools/verify_prerelease.sh:149` | 进入 `P4-1a` / `P4-2a` 前需仅放行已立项的 `fusion/`、`bridge/` 目录（其余禁用目录继续严格拦截），且不引入 `androidx.*`（维持 `c4_gradle_deps=0`） |

---

## 1. 范围边界、依赖与红线（G1–G8）

- **范围锁定（Owner 拍板 `q3 = A`）**：仅在现有受控免 Root 基线上落地 `M4-0` ~ `M4-2`；不引入完整 `system_server` / `zygote64` / Launcher；Phase 5（`/proc` 与 `NETLINK_ROUTE` 全量净化、CI 16KB AOSP 镜像、三机自动化回归）不在本阶段实施。
- **零新增外部依赖**：全部宿主侧新能力（`documentLaunchMode`、`ShortcutManager`、`NotificationChannel`、`PendingIntent`、`BaseInputConnection`）一律使用 Android SDK 34–36 原生框架 API，保持 `c4_gradle_deps=0` 与 `MITNC-1.0`。
- **红线不退**：零 Root、零 KVM、零 `mount()`、零命名空间、零 `.ko`/KPM、零 `io_uring`、零 `SECCOMP_RET_USER_NOTIF`、零 `execmod`、自研代码零 `ptrace(`；`SIGSTOP`/`SIGCONT` 仅作用于受 `vpid` 表登记且实时核验 `host_starttime` 匹配的 Guest 子进程。
- **仓库隔离**：严禁访问 `wts112/phantomcore-vault`；未经 Owner 明确授权不推送 `wts112/phantomcore-public`。

---

## 2. 总体架构与分层数据流

```text
宿主 Android UI 层（零 AndroidX）
 ├── MainActivity / KsuConsoleActivity（总控与会话面板）
 ├── FusionAppActivity（documentLaunchMode=intoExisting, excludeFromRecents 按应用隐身）
 ├── FusionShortcutManager（ShortcutManager.requestPinShortcut 桌面直达）
 ├── GuestImeBridgeView（BaseInputConnection 中文组合态/提交态/选区/动作）
 └── GuestBridgeController（限流通知渠道 + PendingIntent 唤醒 + 白名单 Intent 导出）
        │                                     │
        ▼ (ctl.sock, SO_PEERCRED)             ▼ (gpu_out.sock / :hw_bridge)
监督进程 libphantom_init.so            隔离槽 :gpu_slot / :hw_bridge
 ├── lifecycle.c (SIGSTOP/SIGCONT       ├── OffscreenSink (DISPLAY ↔ OFFSCREEN, <=1Hz 节流)
 │   + host_starttime 校验 + 豁免表)     ├── PC_CH_IME = 5 (UTF-8 校验, <=4096 B)
 └── fusion.c (会话注册表 +             └── PC_CH_BRIDGE = 6 (通知代理 + Intent 白名单)
     displayId=0 单一前台租约)
        │
        ▼ (Guest 进程与测试夹具)
 pc_sink_test / pc_freeze_test / pc_fusion_test / pc_ime_test / pc_bridge_test
```

---

## 3. 分期 PR 规划与文件落点

每个阶段独立分支、独立 PR 指向 `dev`、独立 `DEV-A` 实测取证、经 Muse 审阅后合入：

| 子阶段 | 分支名 | 核心改动文件 | 对应验收 |
| :--- | :--- | :--- | :--- |
| **`P4-0a`** | `feat/m4-0a-offscreen-sink` | `native/include/pc/pc_gpu.h`、`native/gpu/slot_jni.c`、`native/jni/jni_gfx.c`、`app/.../GuestSurfaceView.kt`、`native/guest/pc_sink_test.c`、`native/host_tests/gpu_proto_test.c` | `AC-401` |
| **`P4-0b`** | `feat/m4-0b-lifecycle-freeze` | `native/include/pc/pc_ctl.h`、`native/include/pc/pc_lifecycle.h`、`native/boot/lifecycle.c`、`native/boot/ctl_server.c`、`app/.../GuestService.kt`、`native/host_tests/lifecycle_test.c`、`native/guest/pc_freeze_test.c` | `AC-402` |
| **`P4-1a`** | `feat/m4-1a-fusion-registry` | `tools/verify_prerelease.sh`（仅放行 `fusion`/`bridge`）、`native/include/pc/pc_fusion.h`、`native/boot/fusion.c`、`native/boot/ctl_server.c`、`native/host_tests/fusion_test.c`、`native/guest/pc_fusion_test.c` | `AC-403` |
| **`P4-1b`** | `feat/m4-1b-fusion-ui` | `app/src/main/AndroidManifest.xml`、`app/.../fusion/FusionAppActivity.kt`、`app/.../fusion/FusionShortcutManager.kt`、`app/.../fusion/FusionSessionStore.kt`、`app/src/debug/.../QaActionHook.kt` | `AC-404` |
| **`P4-2a`** | `feat/m4-2a-ime-bridge` | `native/include/pc/pc_hw.h`、`native/hw/hw_ime.c`、`app/.../bridge/GuestImeBridgeView.kt`、`native/host_tests/ime_test.c`、`native/guest/pc_ime_test.c` | `AC-405` |
| **`P4-2b`** | `feat/m4-2b-notify-intent-bridge` | `native/include/pc/pc_hw.h`、`native/hw/hw_bridge.c`、`app/.../bridge/GuestBridgeController.kt`、`native/host_tests/bridge_test.c`、`native/guest/pc_bridge_test.c` | `AC-406` |
| **`P4-2c`** | `docs/phase4-dev-a-closure` | `docs/PHASE4_DEV_A_REPORT.md`（`DEV-A` 全量防退化回归，含 `1800s` `pc_soak` 与 `20` 次前后台切换） | `AC-407`、`AC-408` |

---

## 4. 关键模块设计与自然对齐 C17 ABI（禁用 `packed`）

### 4.1 `M4-0a` `OffscreenSink`（扩展 `pc_gpu.h`）

在 `native/include/pc/pc_gpu.h` 末尾新增：
- Guest↔`:gpu_slot` 消息 `PC_GPU_SET_SINK = 9`
- `:gpu_slot`↔主进程消息 `PC_OUT_SINK = 5`

```c
enum pc_gpu_sink_mode {
    PC_SINK_DISPLAY   = 0, /* 正常上屏至宿主 SurfaceView */
    PC_SINK_OFFSCREEN = 1  /* 离屏槽排空模式（Surface 销毁或退后台） */
};

typedef struct pc_gpu_sink {
    uint32_t mode;       /* enum pc_gpu_sink_mode */
    uint32_t max_bg_hz;  /* 后台节流上限（默认 1Hz，范围 1..5Hz） */
    uint32_t session_id; /* 融合会话 ID，0 表示默认主会话 */
    uint32_t flags;      /* 保留位，须为 0 */
} pc_gpu_sink_t;

_Static_assert(sizeof(pc_gpu_sink_t) == 16, "pc_gpu_sink_t abi");
```

- **切换语义**：
  - `surfaceDestroyed` 或会话切至后台时，主进程发送 `PC_OUT_SINK(OFFSCREEN, max_bg_hz=1)`，`:gpu_slot` 保留 AHB 三槽池并改为排空至离屏槽，按 `max_bg_hz` 节流返回 `PC_GPU_FRAME_DONE`，**绝不**向上层返回 `EGL_BAD_SURFACE` 或挂死渲染线程，`frame_seq` 维持严格递增。
  - `surfaceCreated` 恢复时发送 `PC_OUT_SINK(DISPLAY)`，`:gpu_slot` 在 `<= 50ms` 内切换回真实 Surface 并清空节流间隔。

### 4.2 `M4-0b` 按应用隐身真后台与空闲 `SIGSTOP` / `SIGCONT`

新增 `native/include/pc/pc_lifecycle.h`，并在 `native/include/pc/pc_ctl.h` 追加 `PC_CTL_APP_FREEZE = 15`、`PC_CTL_APP_LIFECYCLE = 16`：

```c
enum pc_freeze_action {
    PC_FREEZE_RESUME = 0, /* 发送 SIGCONT 唤醒 */
    PC_FREEZE_STOP   = 1, /* 发送 SIGSTOP 冻结 */
    PC_FREEZE_SWEEP  = 2  /* 停机前全量 SIGCONT 清理 */
};

typedef struct pc_freeze_req {
    int32_t  vpid;            /* 目标虚拟 PID */
    uint32_t action;          /* enum pc_freeze_action */
    uint64_t host_starttime;  /* 期望的 /proc/<pid>/stat 第 22 字段 */
    uint32_t idle_timeout_ms; /* 仅自动策略使用：5000..300000ms，默认见 q4-1 */
    uint32_t flags;           /* 保留位，须为 0 */
} pc_freeze_req_t;

typedef struct pc_lifecycle_state {
    int32_t  vpid;
    int32_t  host_pid;
    uint64_t host_starttime;
    uint32_t state;          /* 0=RUNNING, 1=STOPPED, 2=PROTECTED, 3=EXITED */
    uint32_t protected_flag; /* 1=核心守护豁免，严禁冻结 */
    uint64_t last_active_ns; /* 最近一次活跃单调时钟戳 */
} pc_lifecycle_state_t;

_Static_assert(sizeof(pc_freeze_req_t) == 24, "pc_freeze_req_t abi");
_Static_assert(sizeof(pc_lifecycle_state_t) == 32, "pc_lifecycle_state_t abi");
```

- **安全与防误冻硬约束**：
  1. 冻结前必须同时满足：`vpid` 条目 `state == PC_VP_LIVE`、实时重读 `/proc/<host_pid>/stat` 第 22 字段等于请求 `host_starttime`、目标不在豁免清单中。
  2. **不可变核心守护豁免清单**：`vpid == 1`（`guest_init`）、`servicemanager`、`pc_testservice`、`pc_codecd`、`binderd`、当前交互 `sh`。
  3. **停机防僵死**：`GuestService.stopGuest()` 在发送 `SIGTERM` 前必须无条件执行 `PC_FREEZE_SWEEP` 对全部已冻子进程发送 `SIGCONT`，杜绝冻结态残留。
  4. **跨机型兼容**：若某机型（如 MagicOS / PixelOS）在后台强杀 `T (stopped)` 进程，经 `profiles/device-quirks.json` 的规则标志关闭自动 `SIGSTOP`，仅保留 `OffscreenSink` 低频节流。

### 4.3 `M4-1` 融合模式会话注册表与宿主独立任务卡片

新增 `native/include/pc/pc_fusion.h`，并在 `native/include/pc/pc_ctl.h` 追加 `PC_CTL_FUSION_SESSION = 17`：

```c
enum pc_fusion_flag {
    PC_FUSION_FLAG_STEALTH_BG = 1u, /* 开启 excludeFromRecents 隐身真后台 */
    PC_FUSION_FLAG_PINNED     = 2u  /* 已请求桌面快捷方式 */
};

typedef struct pc_fusion_session {
    uint32_t session_id;          /* 1..PC_FUSION_MAX_SESSIONS */
    uint32_t vuid;                /* 关联 Guest 虚拟 UID */
    int32_t  host_task_id;        /* 宿主 ActivityManager Task ID */
    uint32_t virtual_display_id;  /* 内部唯一槽位号 */
    uint32_t reported_display_id; /* 对 Guest 统一恒为 0（防副屏异常） */
    uint32_t flags;               /* pc_fusion_flag 掩码 */
    uint32_t state;               /* 0=IDLE, 1=FOREGROUND, 2=BACKGROUND, 3=FROZEN */
    uint32_t reserved;            /* 显式对齐填充 */
    char     label[64];           /* 会话显示名称（UTF-8，禁控制字符） */
} pc_fusion_session_t;

_Static_assert(sizeof(pc_fusion_session_t) == 96, "pc_fusion_session_t abi");
```

- **单一前台租约**：任意时刻仅 1 个融合会话持有 `:gpu_slot` 的 `DISPLAY` 租约；其余存活会话自动挂在 `OffscreenSink`（`PC_SINK_OFFSCREEN`），切换前台时先将旧会话降级为 `OFFSCREEN`，再激活新会话，避免双主抢占崩溃。
- **宿主组件**：
  - `FusionAppActivity`：`android:documentLaunchMode="intoExisting"`、`android:exported="false"`，启动意图携带 `session_id`；按 `PC_FUSION_FLAG_STEALTH_BG` 动态调用 `ActivityManager.AppTask.setExcludeFromRecents()`。
  - `FusionShortcutManager`：调用 `ShortcutManager.requestPinShortcut()` 创建快捷方式，Intent 仅含受控整型 `session_id`，严禁夹带命令或文件路径；宿主桌面屏蔽弹窗时返回明确状态码，不假报成功。

### 4.4 `M4-2a` 宿主中文输入法桥接（`pc_hw.h` 通道 `PC_CH_IME = 5`）

在 `native/include/pc/pc_hw.h` 追加通道 `PC_CH_IME = 5` 与消息 `PC_IME_EVENT = 80`、`PC_IME_ACK = 81`：

```c
#define PC_IME_MAX_TEXT_BYTES 4096u /* PC_ALLOW: IME 单次提交文本上限，与页大小无关 */

enum pc_ime_op {
    PC_IME_OP_COMPOSING = 1, /* 拼音/候选组合态文本 */
    PC_IME_OP_COMMIT    = 2, /* 确认提交文本（UTF-8 中文/Emoji） */
    PC_IME_OP_DELETE    = 3, /* 退格/选区删除 */
    PC_IME_OP_SELECTION = 4, /* 光标与选区变更 */
    PC_IME_OP_ACTION    = 5  /* 回车/搜索/发送等编辑器动作 */
};

typedef struct pc_ime_event {
    uint32_t session_id;
    uint16_t op;        /* enum pc_ime_op */
    uint16_t flags;     /* 保留位 */
    int32_t  sel_start; /* 光标或选区起点 */
    int32_t  sel_end;   /* 光标或选区终点 */
    uint32_t text_len;  /* 紧随头部之后的 UTF-8 字节长度（<= 4096） */
    uint32_t action_id; /* EditorInfo IME_ACTION_* */
} pc_ime_event_t;

_Static_assert(sizeof(pc_ime_event_t) == 24, "pc_ime_event_t abi");
```

- 校验规则：严格拒绝 `text_len > PC_IME_MAX_TEXT_BYTES`、非法 UTF-8 序列与内嵌 `\0` 字节；**不落盘用户输入历史**；支持 `BaseInputConnection` 全套组合态/提交态/删词/选区同步。

### 4.5 `M4-2b` 宿主通知代理与受控 Intent 桥接（`pc_hw.h` 通道 `PC_CH_BRIDGE = 6`）

在 `native/include/pc/pc_hw.h` 追加通道 `PC_CH_BRIDGE = 6` 与消息 `PC_BRIDGE_NOTIFY_POST = 96`、`PC_BRIDGE_NOTIFY_CANCEL = 97`、`PC_BRIDGE_INTENT_OPEN = 98`、`PC_BRIDGE_INTENT_SHARE = 99`、`PC_BRIDGE_REPLY = 100`：

```c
#define PC_BRIDGE_MAX_NOTIFY_RATE  5u   /* 每秒最多投递 5 条通知 */
#define PC_BRIDGE_MAX_ACTIVE_NOTIF 16u  /* 单会话同时最多活跃 16 条通知 */

typedef struct pc_bridge_notify {
    uint32_t session_id;
    uint32_t notify_id;
    uint16_t title_len; /* <= 128 B */
    uint16_t body_len;  /* <= 512 B */
    uint32_t flags;     /* 保留位 */
} pc_bridge_notify_t;

typedef struct pc_bridge_intent {
    uint32_t session_id;
    uint16_t kind;     /* 1=OPEN_URI, 2=SHARE_FILE */
    uint16_t uri_len;  /* <= 1024 B */
    uint32_t mime_len; /* <= 128 B */
    uint32_t flags;    /* 保留位 */
} pc_bridge_intent_t;

_Static_assert(sizeof(pc_bridge_notify_t) == 16, "pc_bridge_notify_t abi");
_Static_assert(sizeof(pc_bridge_intent_t) == 16, "pc_bridge_intent_t abi");
```

- **安全硬约束**：
  1. 通知 `PendingIntent` 一律带 `PendingIntent.FLAG_IMMUTABLE`，点击动作仅允许触发本 App 内 `FusionAppActivity` 与对应会话 `PC_FREEZE_RESUME`。
  2. `OPEN_URI` 严格解析 Scheme 并仅放行 `https:`、`mailto:`、`geo:`；**一律拒绝** `file://`、`http://`、`intent://`、`content://`（外部伪造）、控制字符及任何显式外部 `ComponentName`。
  3. `SHARE_FILE` 仅接受已完成规范化路径检查并拷贝进 `cache/share_staging/` 的单层普通文件，经 `ScopedFileProvider.getUriForFile()` 生成只读 URI 并仅附 `FLAG_GRANT_READ_URI_PERMISSION`。

---

## 5. 量化阈值拍定与 `AC-401` ~ `AC-408` 核验矩阵

| 编号 | 目标机 | 核验动作 | 锁定量化阈值 | 原始证据 |
| :--- | :--- | :--- | :--- | :--- |
| `AC-401` | `DEV-A` | 20 次前后台 Surface 销毁/重建 | `seq` 严格递增、`EGL_BAD_SURFACE == 0`、后台 `<= 1Hz`、切回前台 `<= 50ms`、`crc_bad == 0` | `pc_sink_test` 日志、`frames.csv` |
| `AC-402` | `DEV-A` | 豁免拒冻 + 错误 `starttime` 负例 + 空闲冻结/唤醒 + 停机扫冻 | 豁免 `100%` 拒冻、错 `starttime` `100%` 拒冻、冻后态 `T` 且 CPU `<= 0.5%`、唤醒 `<= 100ms`、停机后僵死 `0` | `pc_freeze_test`、`/proc/<pid>/stat` |
| `AC-403` | 构建机 + `DEV-A` | 融合会话 CRUD + 越界负例 + `displayId=0` 检查 | 单测全过、越界/非法 `vuid` 必拒、`reported_display_id == 0`、单前台租约无冲突 | `fusion_test`、`pc_fusion_test` |
| `AC-404` | `DEV-A` | 双会话独立多任务卡片 + 隐身开关 + 桌面快捷方式 | 双卡独立、`excludeFromRecents` 生效、快捷方式直达会话（或如实回报被桌面屏蔽） | `dumpsys activity recents`、截图/UI dump |
| `AC-405` | 构建机 + `DEV-A` | 中文组合/提交/Emoji/删词/选区/动作 + 畸形负例 | 往返零乱码、超 `4096 B`/非法 UTF-8/NUL `100%` 拒收、`:hw_bridge` 稳态 FD 差 `0` | `ime_test`、`pc_ime_test` |
| `AC-406` | 构建机 + `DEV-A` | 通知投递/限流/点击唤醒 + Intent 正负例 | 限流 `<= 5/s` & `<= 16` 条、点击 `SIGCONT` 拉起、白名单通过、禁区 Scheme/Component/穿越 `100%` 拒收 | `bridge_test`、`pc_bridge_test`、`dumpsys notification` |
| `AC-407` | `DEV-A` | 重跑 `AC-01` ~ `AC-08`（`1800s` soak + `20` 次前后台切换）与 `AC-206` ~ `AC-209` | 全项不低于 Phase 3 `DEV-A` 基线，零崩溃/EMFILE/LMKD | 证据包、`verdict.tsv`、`SHA256SUMS` |
| `AC-408` | 构建机 + `DEV-A` | 对齐、红线、发布前、DEX、G4 扫描 | `0x4000` 全过、`REDLINE PASS`、`FAIL=0 BLOCKED=0`、`c4_gradle_deps=0`、Release QA 钩子 `0`、G4 `0` 命中 | 门禁输出原文 |

---

## 6. 待 Owner 拍板项（最晚拍板点）

| 编号 | 问题 | 选项（推荐项标首） | 最晚拍板点 |
| :--- | :--- | :--- | :--- |
| **`q4-1`** | 默认后台空闲自动 `SIGSTOP` 冻结超时 | **A（推荐）**：`30s`（兼顾省电与快速验证；QA 支持 `5..300s` 可配） / **B**：`60s`（更保守） | `P4-0b` 开工前 |
| **`q4-2`** | `FusionAppActivity` 并发活跃会话上限（`PC_FUSION_MAX_SESSIONS`） | **A（推荐）**：`4`（严控免 Root App 内存与 FD 上限） / **B**：`8`（多任务更多，内存占用翻倍） | `P4-1a` 开工前 |
