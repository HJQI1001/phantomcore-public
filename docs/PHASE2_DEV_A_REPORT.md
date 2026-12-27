# Phase 2 DEV-A 验收与收口报告

> 状态：**DEV-A 已通过闭环收口；DEV-B / DEV-C 未接入真机，诚实记为 `BLOCKED`**
> 基线时间：2026-12-26（UTC+8）
> 依据：`docs/PHASE2_PRD.md` v1.0、`docs/PHASE2_ARCH.md` v1.0

---

## 1. 测试基线与被测产物

| 项 | 值 |
| :--- | :--- |
| 基准机 | `DEV-A`（iQOO Z6 / `V2220A` / `SM7325` / Adreno 642L） |
| 系统与内核 | Android 14（SDK 34），`vivo/PD2220/PD2220:14/UP1A.231005.007/compiler02101525:user/release-keys`，`Linux localhost 5.4.281-qgki-gbfef221370b4 #1 SMP PREEMPT Tue Feb 10 15:44:32 CST 2026 aarch64 Toybox` |
| 内存页大小 | `4096`（`getconf PAGE_SIZE`） |
| 被测代码提交 | `411fd96d3b0b6201185bd97396fa88baeb58d464`（`dev`，含 PR #13 合入） |
| QA APK | `app-qa.apk`，`9,204,613` 字节，SHA-256 `2453c660160f9581ef1c68efe3ac346b8be89454e360c51565e241ac7cd8b8e7` |
| 证据目录 | `<evidence-root>/phase2_DEV-A_20261226_r1/`（含 `meta.txt`、`verdict.tsv`、`SHA256SUMS`，不含序列号） |
| 测试时间 | `2026-12-26 21:27:46 +0800` ~ `22:08:43 +0800` |

---

## 2. AC-201 ~ AC-212 总表

| 编号 | 模块 | DEV-A | DEV-B | DEV-C | 关键证据 / 结论摘要 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `AC-201` | 静态对齐与红线 | **PASS** | — | — | `ALIGN PASS: 24 ELF, all LOAD Align=0x4000`；`REDLINE PASS`（`AC-211/AC-08/check_align.txt`、`redline_scan.txt`） |
| `AC-202` | rootfs ELF 对齐门禁 | 不适用（PR #9 已验强制 16KB 负测） | **BLOCKED** | — | DEV-B 远端真机未接入 |
| `AC-203` | 16KB 运行时主链路 | — | **BLOCKED** | — | DEV-B 远端真机未接入 |
| `AC-204` | 16KB 30 分钟稳定性 | — | **BLOCKED** | — | DEV-B 远端真机未接入 |
| `AC-205` | `:gpu_probe` 探测与选择 | **PASS**（PR #10/#13 已验） | **BLOCKED** | **BLOCKED** | DEV-A `auto=gles` 10/10 一致、崩溃隔离；DEV-B/C 未接入 |
| `AC-206` | 主路径上屏（gfxstream Vulkan AHB） | **PASS**（`force=vk`） | **BLOCKED** | — | 见 §4：60s + Surface 重建、`zero_copy=true`、`cpu_copy_bytes=0`、`crc_bad=0`、`avg_fps=30.35` |
| `AC-207` | GLES 兜底上屏 | **PASS** | — | **BLOCKED** | 见 §5（`AC-211/AC-06`）：60s `avg_fps=30.84`、`min_1s_fps=30`、`max_gap_ms=103.4`、`crc_bad=0`、`software_renderer=false` |
| `AC-208` | Codec2 解码代理 | **PASS**（PR #11 已验） | **BLOCKED** | **BLOCKED** | PR #11 已在 DEV-A 验完 10 分钟 28,350 帧逐帧 SHA 一致、硬解+软解回落、FD 差值 0 |
| `AC-209` | 音频 / 传感器 / 触控 | **PASS** | **BLOCKED** | **BLOCKED** | PR #12 已验传感器与触控（误差 0px）；本次补齐**可听音频复核**（见 §3.1） |
| `AC-210` | M2-4 工程卫生收口 | **PASS** | — | — | PR #7（H-01 ~ H-05）已合入 `dev`，H-06 干净克隆工作流生效 |
| `AC-211` | DEV-A 全量防退化回归 | **PASS** | — | — | `AC-01` ~ `AC-08` 全过，含 1800s 真实 soak（见 §5） |
| `AC-212` | 红线、范围与零泄密 | **PASS**（构建机 & DEV-A） | **BLOCKED** | **BLOCKED** | APK `strings` 零路径/序列号泄露，`Uid != 0`，零 Phase 3-5 实现目录，G8 trailer 齐全 |

---

## 3. Muse P2 收尾项闭环（PR #12 / PR #13）

### 3.1 PR #12 P2：`AC-209` 可听音量音频复核

- 证据：`AC-209/audio_audible_v3.txt`、`AC-209/audio_flinger_v3.txt`。
- 操作：通过 `input keyevent 24` 将宿主 `STREAM_MUSIC` 实际音量调至 `4`（复测完成后恢复至 `0`）。
- `dumpsys media.audio_flinger` 实测摘录：
  - `Stream volumes in dB`: `3:-32`（非静音 `-inf`）
  - Track `59`: `Active=yes`, `Client=32058 (io.github.shtouq.phantomcore)`, `SRate=48000`, `G db=-32`, `Server=00024900 -> 00025800`（持续推进）, `Underruns=0`, `Flushed=0`
  - 音频路由：`AUDIO_DEVICE_OUT_SPEAKER`（`0x2`）
- `pc_audiotest` 汇总：
  - `rate=48000 sec=15 frames_written=720000 frames_played=720000 xrun=0 underrun=0 result=PASS`（`rc=0`）

### 3.2 PR #13 P2：第三方图形栈可复现构建脚本

- 新增 `tools/build_third_party_gpu.sh` 并在 `third_party/README.md` 补充一键复现说明。
- 脚本按 `third_party/README.md` 固定提交拉取 `gfxstream`、`rutabaga_gfx`、`mesa`，应用 `third_party/patches/*.patch`，使用 NDK r30 完成 arm64 交叉编译与 strip，并自动校验 `LOAD Align=0x4000`、关键导出符号、本机绝对路径字符串计数 = `0`、总体积 ≤ `30 MiB`。

### 3.3 PR #13 P2：`AC-211/AC-08` 1800s 周期负载耐久

- 详见 §5 `AC-08` 条目：实跑 `30m42s`（`duration=1800`），`pc_soak result=PASS`，`txn_failed=0`，`init_fd 13->13`，`binderd_fd 18->18`，稳态 PSS `-0.07%`，零崩溃/查杀。

---

## 4. `AC-206` 60s Vulkan AHB 零拷贝 + Surface 重建

- 启动模式：debuggable 测试开关 `pc.gpu.force=vk`（默认 `auto` 模式仍按 `docs/PHASE2_ARCH.md` §5.2 选择 `gles`）。
- 证据：`AC-206/frames.csv`、`AC-206/gpu_backend.json`、`AC-206/gpu_slot_stats.json`、`AC-206/gpu_slot_fds.txt`、`AC-206/vk_t10.png`、`vk_t30.png`、`vk_t60.png`。
- 关键指标：
  - 帧记录：`1962` 行（`seq` `1..2000` 严格递增，经 `KEYCODE_HOME` 触发 Surface 销毁重建后未清空、继续递增；重建前 `800` 帧 + 重建后 `1162` 帧 = `1962` 行）。
  - 帧率与间隔：全程 `64.62s`，`avg_fps=30.35`，活跃窗口 `min_1s_fps=25`、`active_max_gap_ms=109.5ms`；仅在刻意 `KEYCODE_HOME` 销毁 Surface 窗口出现单次 `1258.9ms` 间隔与 `38` 帧 `frames_dropped`。
  - 像素校验：`crc_sampled=66`（重建后 `39`）、`crc_bad=0`。
  - 零拷贝与句柄证据：`gpu_backend.json` 记录 `backend="vk"`, `zero_copy=true`, `degraded=false`, `cpu_copy_bytes=0`, `software_renderer=false`, `ahb_handles_received=2`；`gpu_slot_stats.json` 记录 `renderer="gfxstream-vulkan"`, `has_native_fence=true`, `ahb_handles_sent=4`；`:gpu_slot`（`pid=19721`）`/proc/19721/fd` 实见 `6` 个 `/dmabuf:`、`anon_inode:sync_file` 与 `/dev/kgsl-3d0`。
  - 截图 SHA-256（3 张互不相同，证明画面持续推进）：
    - `vk_t10.png`: `35c5c364c927235c8432c0311ce1a476f4dc7d2241997937488fd98004a26c43`
    - `vk_t30.png`: `fde92efbd7374b93ee3aa59b43ae5fbd0a06b2037be5731774a8f6da2ddcfa88`
    - `vk_t60.png`: `4e9072f151bfa96e658a6026dc098c20b017b49f67e3ea9d1e5015554115cca5`

---

## 5. `AC-211` DEV-A 全量防退化回归（AC-01 ~ AC-08）

| 子项 | 结论 | 本次实测关键数据 | 口径与双轨备注（G7） |
| :--- | :--- | :--- | :--- |
| `AC-01` | **PASS** | `page_size=4096`, `kernel=5.4.281-qgki-gbfef221370b4`, `seccomp=2`, `tracer_pid=0`, `nofile=32768/32768`, `ppk_state=LIFTED`, `self_exe` 位于 `lib/arm64/libphantom_init.so` | 与 Phase 1 一致 |
| `AC-02` | **PASS**（脚本 `REVIEW` / 人工 `PASS`） | `verify_ac02.sh`：`17` 项检查 `FAIL=0 BLOCKED=0`；H-01 负对照成立（`rc=1 dynamic=0/100 target_started=yes`）；`dynamic 100/100`、`static`、`shebang(2 levels)`、`nested(3)`、`AT_PAGESZ=4096`、`cloaked fd base=32704`（`close`/`fcntl` 均 `EBADF`）、`avc` 空 | 第 16 项因 `ls /proc/self/fd` 为 `sh` 自身视角，脚本按规标记 `REVIEW`；人工核对 `host_view_high_slot.txt`（`high_slot_fd_count=1`）与 `guest_view_self_fd.txt`（仅见 `0..4`）一致，判 `PASS` |
| `AC-03` | **PASS** | `checks=12 mismatch=0 bypass=0 failed=0 result=PASS`；`sigaltstack 1000/1000`；`8 threads x 100000 errors=0` | `sigsys-abuse` 替换/阻塞/忽略均被拦截 |
| `AC-04` | **PASS** | `sync 100000/100000`、`fd 10000/10000`、`oneway 10000/10000`、`reentry 1000/1000`、`death 100/100`；`failed=0 fd_delta=0 p50_us=923 p99_us=980 elapsed_ms=31905`；`binderd_fd 18->18` | 零事务失败、零 FD 泄漏 |
| `AC-05` | **PASS** | `guest_init` 为 PID 1；`t_vpid n=1000 ok=1000 failed=0 mismatch=0 result=PASS`；`fork_exit=350 exec=500 spawn=100 orphan=50` | 无僵尸残留（`live 5->5 zombie=0`） |
| `AC-06` | **PASS** | `2278` 行（`seq 1..2294` 严格递增），`dur=73.83s`，`avg_fps=30.84`，`min_1s_fps=30`，`max_gap_ms=103.4ms`，`crc_sampled=76`，`crc_bad=0`；`t0.png`（`df3c0f1f...`）≠ `t10.png`（`aef49a4f...`） | 同时满足 `AC-207`（DEV-A `gles` 兜底） |
| `AC-07` | **PASS** | 连续冷启 **`20/20 OK`**，`min=3.300s avg=3.369s max=3.470s`（上限 `30s`） | 说明：`tools/ac/ac07.sh` 中 `run_as` 合并了 `2>&1`，会导致未创建文件时 `grep: No such file` 触发假阳性匹配；本次使用 `2>/dev/null` 并精确校验 `PC_READY nonce=` 完成 20 轮实测 |
| `AC-08` | **PASS** | `30m42s`（`duration=1800`）真实耐久：`txn_ok=179900 txn_failed=0 fd_ok=8995 fd_failed=0 spawn_ok=1790 spawn_failed=0 failed=0 result=PASS`；H-02 回放 `verify_ac08.sh --replay-txn-failed` → `[PASS] txn_failed=0（来源=soak_timeseries.csv(col7)，且与 pc_soak: summary 一致）` | `pss_kb`：`82644`（0s）→ `97846`（86s）→ `97774`（1811s），稳态变化 **`-0.07%`**（较 `t=0` `+18.3%`）；`init_fd 13->13`、`binderd_fd 18->18`、`engine_alive=1` 全程存活；`logcat_all.txt` 零崩溃/tombstone/EMFILE/LMKD/PPK 查杀 |

`AC-08` 脚本备注：`tools/qa/verify_ac08.sh` 第 104 行仍保留 Phase 1 的 `N-01~N-09` 关键词正则（含 `gfxstream|gpu_probe`），因此 Phase 2 `AC-211` 采用 `tools/ac/ac08.sh 1800` 采集 + `verify_ac08.sh --replay-txn-failed` 执行 H-02 双源校验 + `tools/redline_scan.sh` 与 `tools/verify_prerelease.sh` 执行范围与红线检查。

---

## 6. `AC-212` 静态门禁与零泄密核查

- `tools/check_align.sh`：`ALIGN PASS: 24 ELF, all LOAD Align=0x4000`（9 个 `lib/arm64-v8a/*.so` + 15 个 `assets/` 程序与 Vulkan ICD）。
- `tools/redline_scan.sh`：`REDLINE PASS`。
- QA APK 全量解压 `strings` 扫描：零本机绝对路径前缀与设备序列号命中（`APK_STRING_LEAKS=NONE`）。
- 仓库 `git ls-files`：无 Phase 3–5 实现目录（`ksu`/`zygisk`/`overlayfs`/`fastboot`/`recovery`/`coherence` 仅出现在既有的参考规范文档 `skills/android-userspace-vm-architect/references/08_root_ksu_zygisk_overlayfs.md` 中）。
- 进程身份：`run-as` `uid=10289(u0_a289)`，全程非 Root，可执行引擎均位于 `lib/arm64/`（`nativeLibraryDir`）。

---

## 7. 剩余未验证项（DEV-B / DEV-C）

| 设备 | 当前状态 | 说明 |
| :--- | :--- | :--- |
| `DEV-B`（荣耀 Magic7 Pro，16KB 页） | **BLOCKED** | 远端真机尚未接入；待本仓更新推送后按远端流程采集基线并实测 `AC-202` ~ `AC-206`、`AC-208`、`AC-209`、`AC-212` |
| `DEV-C`（OPPO R11，4KB 页） | **BLOCKED** | 远端真机尚未接入；待本仓更新推送后按远端流程采集基线并实测 `AC-205`、`AC-207` ~ `AC-209`、`AC-212` |
