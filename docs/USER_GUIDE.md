# PhantomCore 使用说明（Phase 1 Seed MVP）

适用版本：`main` `91e844ac2a58cb6473cd33a9e962f6cc4174e287`（PR #2 合入，2026-12-26）。
本文命令与界面文字均按该版本源码核对；真机现象引用独立验收证据，未在 box 上重新连真机执行。

## 1. 适用范围与基准环境

| 项 | 内容 | 核验 |
| :--- | :--- | :--- |
| 已实测机型 | iQOO Z6：`ro.product.model=V2220A`，fingerprint `vivo/PD2220/PD2220:14/UP1A.231005.007/...`，SoC `SM7325`（Snapdragon 778G），Android 14 / SDK 34，内核 `5.4.281-qgki-gbfef221370b4`，`PAGE_SIZE=4096` | 主人 Mac 证据 `meta.txt` 读取核对 |
| 其他机型 | 荣耀 Magic7 Pro（16KB）、OPPO R11 等均**未实测** | — |
| App 要求 | `minSdk = 34`，仅 `arm64-v8a` | `app/build.gradle.kts` |
| 包名 | `io.github.shtouq.phantomcore` | `app/build.gradle.kts`、`output-metadata.json` |
| 启动入口 | `io.github.shtouq.phantomcore/.MainActivity`（Launcher Activity） | `app/src/main/AndroidManifest.xml` |
| 验收变体 | `qa`：`isDebuggable = true`，使用 debug 签名；`run-as` 依赖 debuggable | `app/build.gradle.kts` |
| Root | 不需要，也不应使用 Root；验收前置检查确认 `adb shell id` 与 `run-as` 均为非 uid 0 | 证据 `prereq_*` |

## 2. APK 获取与校验

| 位置 | 路径 |
| :--- | :--- |
| box | `./app/build/outputs/apk/qa/app-qa.apk` |
| 主人 MacBook Air | `~/phantomcore-dev/app-qa.apk` |

两处均为 5,730,288 字节，SHA-256 相同（2026-12-26 实测）：

```text
232831996268e429940c39c517e2ca780703fa4b200015c01affce0d4fe15e75
```

校验命令：

```bash
# 在仓库根目录执行
stat -c '%s %n' ./app/build/outputs/apk/qa/app-qa.apk
sha256sum ./app/build/outputs/apk/qa/app-qa.apk
bash ./tools/check_align.sh ./app/build/outputs/apk/qa/app-qa.apk

# 主人 Mac
stat -f '%z %N' ~/phantomcore-dev/app-qa.apk
shasum -a 256 ~/phantomcore-dev/app-qa.apk
```

期望：大小 `5730288`，哈希与上文一致，对齐检查输出 `ALIGN PASS: 13 ELF, all LOAD Align=0x4000`。

## 3. 安装与首次启动

### 3.1 安装 APK

```bash
adb devices
adb install -r ./app/build/outputs/apk/qa/app-qa.apk
# Mac 上：adb install -r ~/phantomcore-dev/app-qa.apk
adb shell run-as io.github.shtouq.phantomcore id     # 期望非 uid 0，且 run-as 可用
```

### 3.2 推送受控 rootfs

App 本身不带 AOSP rootfs。rootfs 需先放到 App 私有目录 `files/guest/rootfs`，否则界面显示 `rootfs missing (run tools/push_image.sh)`。

已有裁剪产物（SHA-256 实测一致）：

| 位置 | 路径 | SHA-256 |
| :--- | :--- | :--- |
| box | `~/image-work/rootfs.tar.zst`（同目录有 `rootfs.files.sha256`，1706 行） | `6fefa86b61af34f1242cf4a5916a77fe3fc3a2b002c2141a7159ba22b4eb936a` |
| 主人 Mac | `~/phantomcore-dev/rootfs.tar.zst`（同目录有 `rootfs.files.sha256`） | `6fefa86b61af34f1242cf4a5916a77fe3fc3a2b002c2141a7159ba22b4eb936a` |

```bash
# 在仓库根目录执行
# 没有现成产物时重新生成（需要 debugfs、unzip、curl、sha256sum、zstd、tar；会下载 GSI）
bash tools/prepare_image.sh ~/image-work

# 推送：脚本第一个参数是含 rootfs.tar.zst 与 rootfs.files.sha256 的目录
bash tools/push_image.sh ~/image-work
```

`push_image.sh` 会先校验 `rootfs.tar.zst.sha256`，再经 `run-as` 清空并重建 `files/guest`，解包后逐文件校验。主人 Mac 的 `~/phantomcore-dev/` 下是否有 `rootfs.tar.zst.sha256` 本次未核对；若缺失，可先执行 `shasum -a 256 rootfs.tar.zst > rootfs.tar.zst.sha256` 生成（注意脚本里文件名不带路径前缀时需在该目录内生成）。

### 3.3 解除 Phantom Process Killer（D-02）

Android 12 起默认限制非托管子进程数量，Guest 会派生子进程。按 PRD D-02 执行一次：

```bash
adb shell "/system/bin/device_config set_sync_disabled_for_tests persistent"
adb shell "/system/bin/device_config put activity_manager max_phantom_processes 2147483647"
adb shell "settings put global settings_enable_monitor_phantom_procs false"
bash tools/ppk_check.sh      # 期望输出 PC_PPK state=LIFTED，并回写 files/diag/ppk.json
```

### 3.4 启动

```bash
adb shell am start -n io.github.shtouq.phantomcore/.MainActivity
# 自动启动 Guest（AC-07 使用的方式）：
adb shell am start -n io.github.shtouq.phantomcore/.MainActivity --ez autostart true
```

也可以在手机桌面点击 **PhantomCore** 图标，再点界面上的 **Start**。

## 4. 应用内操作

界面自上而下（`MainActivity.kt`，界面为代码构建，无布局 XML）：

1. **PPK 横幅**
   - 绿色：`PPK: LIFTED (<来源>)`，第二行是 rootfs 校验结果，例如 `rootfs verified: 1706 files`。
   - 红色：`PPK: NOT_LIFTED — run D-02:`，下面列出 D-02 三条命令。
   - 来源可能是 `ppk_check.sh`、`app_settings` 或 `app_probe_40x90s`。
2. **按钮**：`Start` 启动 Guest；`Stop` 请求停止；`Status` 查询监督进程状态。
3. **Guest 画面区**：`GuestSurfaceView`，`pc_gfxdemo` 的动态画面在这里显示。
4. **输出区**：等宽字体，显示命令与输出，末尾带 `[rc=<状态>]`。
5. **输入框**：提示文字 `guest command`，输入 Guest 命令后按输入法的发送键执行。

### 4.1 PPK 两条判定路径（AC-01）

- **路径 (a)**：电脑执行 `tools/ppk_check.sh`，脚本确认 `settings_enable_monitor_phantom_procs=false` 且 `max_phantom_processes=2147483647` 后回写 `files/diag/ppk.json`。App 读到该文件即显示 `LIFTED (ppk_check.sh)`。验收中未解除态显示红色横幅，执行 D-02 并运行脚本后显示绿色 `LIFTED`。
- **路径 (b)**：不依赖脚本回写。设置已为 `false` 但路径 (a) 不成立时，App 主动拉起 40 个 `sleep` 子进程观察 90 秒，无一提前死亡才判 `LIFTED (app_probe_40x90s)`。探测在后台进行，期间先显示 `NOT_LIFTED`，避免主线程卡住。R2 证据：`10:56:32` 记录 `NOT_LIFTED source=app_settings`，`10:58:02` 记录 `LIFTED source=app_probe_40x90s`（约 90.3 秒），脚本记录的轮询耗时 `probe_elapsed_sec=93.8`；`onResume` 后 `ppk_after_resume.json` 仍为 `LIFTED`，`anr_check.txt` 为空。

### 4.2 在 Guest 里执行命令

- App 内：在输入框输入，例如 `id`、`ps -A`、`getprop ro.build.version.sdk`、`service list`。
- 电脑侧：用 `tools/ac/gsh.sh`，只接受一个参数：

```bash
bash tools/ac/gsh.sh "id"
bash tools/ac/gsh.sh "ps -A"
bash tools/ac/gsh.sh "getprop ro.build.version.sdk"     # 期望 34
bash tools/ac/gsh.sh "service list; service check pc.test; dumpsys pc.test"
```

输出末尾有 `[gsh] nonce=<32位hex> rc=<Guest 退出码>`；入口自身失败时退出码为 125，并输出 `GSH_ERROR:` 开头的行。

### 4.3 各验收项的开发侧脚本

这些脚本需要 adb 连接基准机，证据默认写入仓库下 `evidence/AC-0x/`（可用 `EVIDENCE_ROOT` 覆盖）。

| 验收项 | 命令 | 观察点 |
| :--- | :--- | :--- |
| AC-01 引导与探针 | `bash tools/ac/ac01.sh` | `exe` 指向 `lib/arm64/libphantom_init.so` / `libphantom_binderd.so`；页大小 4096；`Max open files` 软限制 = 硬限制；PPK 日志 |
| AC-02 ULX | `bash tools/ac/ac02.sh` | `t_exec: summary PASS failed=0`；cloaked fd `base=32704`，Guest 侧 `close`/`fcntl` 返回 EBADF |
| AC-03 Seccomp + SIGSYS | `bash tools/ac/ac03.sh` | `t_syscall: summary checks=12 mismatch=0 bypass=0 failed=0 result=PASS`；`Seccomp: 2`、`TracerPid: 0` |
| AC-04 binderd | `bash tools/ac/ac04.sh` | `service list` 含 `manager` 与 `pc.test`；压测 `summary failed=0`；binderd fd 前后差 0 |
| AC-05 虚拟 PID | `bash tools/ac/ac05.sh` | Guest `ps -A` 中 PID 1 为 `guest_init`；`t_vpid: summary n=1000 ok=1000`；`live` 回到基线、`zombie=0` |
| AC-06 上屏 | `bash tools/ac/ac06.sh` | 先在 Guest 启动 `/data/local/tmp/pc_gfxdemo &`；`frames.csv` 统计 `avg_fps`、`min_1s_window_fps`、`max_gap_ms`、`crc_bad` |
| AC-07 冷启动 | `bash tools/ac/ac07.sh` | `boot.csv` 20 轮结果与耗时；每轮执行 `id`、`ps -A`、`getprop ro.build.version.sdk` |
| AC-08 对齐与稳定性 | `bash tools/ac/ac08.sh 1800` | 红线扫描、对齐检查、1800 秒 `pc_soak` 负载 |

手动查看诊断文件：

```bash
P=io.github.shtouq.phantomcore
adb shell run-as $P cat files/run/pids.json
adb shell run-as $P cat files/diag/probe.json
adb shell run-as $P cat files/diag/ppk.json
adb shell run-as $P cat files/diag/frames.csv
adb shell run-as $P cat files/logs/guest.log
adb logcat -d -s PC_PPK PC_SVC PC_INIT PC_ROOTFS PC_GFX
```

`frames.csv` 在每次 Guest 启动会话开始时重建表头，之后只追加；Surface 重建不会清空它（`GuestService.kt` 注释与 R2 `surface_recreate/verify.txt`：`rows_before=2880 rows_after=3084`，`head5_identical=True`）。

## 5. 常见问题与排查

| 现象 | 依据 | 处理 |
| :--- | :--- | :--- |
| 横幅显示 `rootfs missing (run tools/push_image.sh)` | `RootfsInstaller.verifyRootfs`：`files/guest/rootfs/system/bin/sh` 不存在 | 按 3.2 推送 rootfs |
| 横幅显示 `rootfs present, manifest missing (not verified)` | `files/guest/rootfs.files.sha256` 不存在 | 重新执行 `tools/push_image.sh`，确认清单一起写入 |
| 横幅显示 `rootfs mismatch: ok=... bad=...` | 清单中有文件哈希不一致 | 重新推送 rootfs |
| 红色横幅 `PPK: NOT_LIFTED` | PPK 未证明已解除 | 执行 3.3 的 D-02 命令，再运行 `tools/ppk_check.sh`；或不运行脚本，等待路径 (b) 约 90 秒探测结束 |
| 点 Start 后约 90 秒才拉起监督进程 | 启动前会重判 PPK，路径 (b) 探测需 90 秒 | 属设计行为；先用 `ppk_check.sh` 走路径 (a) 可避免等待 |
| 输出区显示 `libphantom_jni not loaded` | `CtlClient` 加载 `libphantom_jni` 失败 | 确认安装的是 arm64-v8a 的 qa 包，必要时重新安装 |
| `gsh.sh` 输出 `GSH_ERROR: libphantom_init.so not found` | Guest 未启动或 App 未安装 | 先启动 Guest，确认 `files/run/pids.json` 存在 |
| `run-as` 失败 | qa 包为 debuggable 才能 `run-as`；部分系统可能限制 | 确认安装的是 qa 变体；检查设备是否允许 `run-as` |
| 重新构建后 APK 哈希与终验包不同 | 构建时间、路径等可能影响产物 | 以第 2 节终验 APK 为准；重新构建前先备份终验包 |

## 6. 卸载、数据清理与回滚

```bash
P=io.github.shtouq.phantomcore
adb shell am force-stop $P          # 停止 App 与 Guest
adb shell pm clear $P               # 清除 App 数据（含已推送的 rootfs 与诊断文件），保留安装
adb uninstall $P                    # 卸载
```

回滚到终验 APK：

```bash
adb install -r -d ./app/build/outputs/apk/qa/app-qa.apk
sha256sum ./app/build/outputs/apk/qa/app-qa.apk   # 确认为 23283199...15e75
```

若签名不一致导致 `install -r` 失败，先 `adb uninstall`，再安装并重新推送 rootfs。

代码回滚到指定提交（只读查看，或新建分支，不要在有未提交改动的工作区上强制覆盖）：

```bash
git fetch origin
git log --oneline origin/main -n 5
git switch -c rollback-check 91e844ac2a58cb6473cd33a9e962f6cc4174e287   # 终验合入点
git switch -c rollback-dev  1e76e52227d26b2fc2c5ab065bad1a9ba15a2d23    # dev 基线
```

文档回滚：本次修改前的 README 备份在 `<backup-dir>/README.md.bak_20261226`（SHA-256 `978dd3acbc27b4263871cb082a8d85eaf617eb0fee9dd9c313bbdd54e39d34be`）。
