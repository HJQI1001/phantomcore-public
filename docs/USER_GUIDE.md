# PhantomCore 使用说明（Phase 1 ~ Phase 5）

适用基线：`dev` `95154b8dccc9b15e428022d92f888ec37ec717d9`（2026-12-28，UTC+8，含 PR #43 ~ PR #49；`main` 保留 Phase 1 签收基线 `de3f8b00`）。

## 1. 环境与机型矩阵

| 项 | 要求 / 实况 |
| :--- | :--- |
| 宿主构建机 | JDK **21**（目标字节码 **Java 17**）、Gradle `9.5.0`、AGP `9.3.3`、NDK `30.0.16248370`、CMake `3.31.6` |
| App 限制 | `minSdk = 34`、`compileSdk = 36`、仅 `arm64-v8a`、包名 `io.github.shtouq.phantomcore` |
| 验收变体 | `qa`（`isDebuggable = true`，支持 `run-as`）；`release` 剥离全部 QA 动作钩子 |
| Root 要求 | 全程免 Root；验收脚本强校验 `adb shell id` 与 `run-as` 均为非 uid 0 |
| `DEV-A`（iQOO Z6 / `V2220A`） | Android 14 / SDK 34 / `5.4.281` / `SM7325` / Adreno 642L / `4096` 页 —— **主验收与防退化基准** |
| `DEV-B`（荣耀 Magic7 Pro / `PTP-AN10`） | Android 17 / SDK 37 / `6.6.118` / 8 Elite / Adreno 830 / 运行 `4096`（`pagesize.max=16384`） —— 运行时 **`BLOCKED`** |
| `DEV-C`（OPPO R11 / `R11`） | PixelOS 17 / SDK 37 / `4.19.325` / `sdm660` / Adreno 512 / `4096` 页 —— 运行时 **`BLOCKED`** |

完整双机只读基线见 [docs/devices/DEV_B_C_BASELINE.md](devices/DEV_B_C_BASELINE.md)。

## 2. 构建开关与 APK 校验

```bash
export JAVA_HOME=/path/to/jdk21
export ANDROID_HOME=/path/to/android-sdk

# 默认构建（pc.gvisor=false，剔除 libphantom_gvisor.so，39 个自研 ELF 全部 16KB 对齐）
./gradlew :app:assembleQa :app:assembleRelease

# 按需开启可选 gVisor systrap 后端（40 ELF）
./gradlew :app:assembleRelease -Ppc.gvisor=true

# 指定编译期多态种子（默认按提交短哈希派生，保证符号化可复现；本地发布可传 random）
./gradlew :app:assembleQa -Ppc.polySeed=repro-seed-alpha

# 对齐与红线静态检查
bash tools/check_align.sh app/build/outputs/apk/qa/app-qa.apk
bash tools/redline_scan.sh
```

> 提醒：本机默认 `PATH` 中的 `java` 若版本过新（非 LTS），请务必显式设置 `JAVA_HOME` 指向 JDK 21；重新构建后 `syncGuestAssets` 会同步产物至 `app/src/main/assets/`，请勿把生成的二进制误提交进仓库。

## 3. 准备与推送受控 rootfs（按配方选择）

仓库在 `recipes/` 提供两套标准官方 AOSP GSI 配方（均不把镜像提交进 Git）：

- **4KB 基准档（`DEV-A` / `DEV-C`）**：[recipes/android14_4k_gsi.json](../recipes/android14_4k_gsi.json)（Android 14，SDK 34）
- **16KB 页大小无关档（`DEV-B` / CI）**：[recipes/android15_16k_gsi.json](../recipes/android15_16k_gsi.json)（Android 15 QPR2，SDK 35）

```bash
# 查看配方解析结果（加 --require-16k 可强制拒绝 4KB 配方）
bash tools/prepare_image.sh --recipe recipes/android14_4k_gsi.json --print-config
bash tools/prepare_image.sh --recipe recipes/android15_16k_gsi.json --require-16k --print-config

# 在电脑或 Linux CI 上拉取、裁剪并生成 rootfs.tar.zst 与校验清单
bash tools/prepare_image.sh --recipe recipes/android14_4k_gsi.json ~/image-work-4k

# 安装 APK 后经 run-as 推送到手机私有目录
adb install -r app/build/outputs/apk/qa/app-qa.apk
bash tools/push_image.sh ~/image-work-4k
```

16KB 基础镜像也可直接通过 GitHub Actions 工作流 [.github/workflows/build-rootfs-16k.yml](../.github/workflows/build-rootfs-16k.yml) 的 `workflow_dispatch` 免费构建并校验（含 `drill_4k_negative=true` 负例演练）。

## 4. 解除 Phantom Process Killer（D-02）与启动

Android 12+ 默认限制非托管子进程数量，运行 Guest 前执行一次：

```bash
adb shell "/system/bin/device_config set_sync_disabled_for_tests persistent"
adb shell "/system/bin/device_config put activity_manager max_phantom_processes 2147483647"
adb shell "settings put global settings_enable_monitor_phantom_procs false"
bash tools/ppk_check.sh
```

启动与自动启动 Guest：

```bash
adb shell am start -n io.github.shtouq.phantomcore/.MainActivity --ez autostart true
```

也支持直接从手机桌面点击 **PhantomCore** 图标进入后点 **Start**；可通过 **Stop** / **Status** 控制监督进程，在底部输入框执行 Guest 命令。

## 5. 核心能力与社区配置目录

- **运行时后端与图形**：`:gpu_probe` 启动探测后自动选择 Vulkan（`gfxstream` + `kumquat`）或 GLES 3.0 三槽 AHB 零拷贝（`Adreno 5xx` 与旧核通过 `profiles/device-quirks.json` 自动降级）；`120Hz` 在 `DEV-A` 实测 `7051` 帧 `0` 丢帧、`avg_fps=117.52`。
- **离屏槽、冻结与融合模式**：切到后台自动转入 `OffscreenSink`（默认 `1Hz` 节流），空闲超过阈值后触发 `SIGSTOP` 冻结并在唤醒时 `SIGCONT` 恢复；融合会话保持 `displayId=0`，支持多任务独立卡片、快捷方式、宿主中文输入法（`PC_CH_IME=5`）与通知/受控 Intent 桥接（`PC_CH_BRIDGE=6`）。
- **夹层工作台**：用户态多层 OverlayFS、协议级 KernelSU（策略仅限宿主控制台写入）、Zygisk v4 harness、WAL/DB 虚拟分区与事务级 Recovery v3、脱敏崩溃排错导出（Fail-Closed 泄密闸门）。
- **一致性与多态化**：`/proc`（`mounts`/`mountinfo`/`maps`/`net`/`cmdline`/`version`）与 `uname()` 净化、`SO_PEERCRED` 凭据翻译、`NETLINK_ROUTE` 规范化（保留宿主真实 VPN `tun0`）、禁绑 `127.0.0.1:5037/5555`、编译期多态 `pc_build_poly.h`（冻结磁盘持久化魔数）。
- **声明式配置与校验**：
  - 内存档位：[low_6g.json](../profiles/mem_tier/low_6g.json)、[balanced_8g.json](../profiles/mem_tier/balanced_8g.json)、[flagship_12g.json](../profiles/mem_tier/flagship_12g.json)
  - GPU 怪癖表：[adreno_5xx.json](../profiles/gpu_quirks/adreno_5xx.json)、[adreno_6xx_7xx_8xx.json](../profiles/gpu_quirks/adreno_6xx_7xx_8xx.json)、[mali_legacy.json](../profiles/gpu_quirks/mali_legacy.json)（与 [device-quirks.json](../profiles/device-quirks.json) 规则全覆盖对齐）
  - 校验命令：`python3 tools/validate_profiles.py --check-docs --self-test`

## 6. 命令行调试与统一回归编排

在 Guest 内执行命令（只接受单个命令参数，可执行程序位于 `/data/local/tmp/`）：

```bash
bash tools/ac/gsh.sh "id"
bash tools/ac/gsh.sh "/data/local/tmp/pc_proc_test"
bash tools/ac/gsh.sh "/data/local/tmp/pc_net_test"
bash tools/ac/gsh.sh "/data/local/tmp/pc_gfxdemo --sec 60 --fps 120"
```

统一三机回归脚本（自动脱敏 `meta.txt`、`verdict.tsv`、`summary.md` 并生成 `SHA256SUMS`）：

```bash
# 快速烟雾（默认跳过 pc_soak）
bash tools/qa/run_matrix.sh --device-tag DEV-A --mode quick --out ~/phantomcore-qa/matrix_dev_a

# 全量回归（含 1800s pc_soak、20 轮冷启与 60s 120Hz 压测）
bash tools/qa/run_matrix.sh --device-tag DEV-A --mode full --out ~/phantomcore-qa/matrix_dev_a_full
```

离线设备上运行 `run_matrix.sh` 会如实将全部设备项标记为 **`BLOCKED`** 并返回退出码 `2`，不会伪造通过。

单项开发脚本 `tools/ac/ac01.sh` ~ `ac08.sh` 与独立验收脚本 `tools/qa/verify_ac02.sh` / `verify_ac08.sh` 仍可按需单独调用。

## 7. 诊断文件与常见问题

```bash
P=io.github.shtouq.phantomcore
adb shell run-as $P cat files/run/pids.json
adb shell run-as $P cat files/diag/backend.json
adb shell run-as $P cat files/diag/gpu_backend.json
adb shell run-as $P cat files/diag/gpu_slot_stats.json
adb shell run-as $P cat files/diag/ppk.json
adb shell run-as $P cat files/diag/frames.csv
```

| 现象 | 处理 |
| :--- | :--- |
| `rootfs missing` | 确认已按第 3 节推送 `rootfs.tar.zst` 与 `rootfs.files.sha256` |
| `PPK: NOT_LIFTED` | 执行第 4 节三条 D-02 命令并重跑 `tools/ppk_check.sh`（或等待 App 90s 后台探测） |
| `sink_mode` 长期为 `offscreen` | 设备锁屏或 App 未在前台，先解锁并保持 `MainActivity` 可见 |
| `gsh.sh` 提示命令找不到 | 使用 Guest 路径 `/data/local/tmp/<程序名>` |
| `run-as` 失败 | 确认安装的是 `qa` 变体（`debuggable=true`）而非 `release` 包 |

## 8. 卸载、清理与回滚

```bash
P=io.github.shtouq.phantomcore
adb shell am force-stop $P   # 停止 App 与 Guest
adb shell pm clear $P        # 清空数据（含 rootfs 与诊断文件）
adb uninstall $P             # 卸载
```

如需切回历史版本做只读排查或对比，请使用新分支而不要覆盖未提交工作区：

```bash
git fetch origin
git switch -c check-phase1 de3f8b00be219dc915cdd0240270862d340de520
git switch -c check-p5-2b 95154b8dccc9b15e428022d92f888ec37ec717d9
```
