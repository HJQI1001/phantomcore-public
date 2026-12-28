# Phase 4 DEV-A 验收与收口报告

> 状态：**`DEV-A` 已通过全量防退化回归（`AC-407`，含 `1800s` `pc_soak` 与 `20` 次真实 `OffscreenSink` 前后台切换）及 `AC-401` ~ `AC-408` 闭环收口；`DEV-B` / `DEV-C` 尚未接入远端真机，诚实记为 `BLOCKED`**
> 基线时间：2026-12-28（UTC+8）
> 依据：`docs/PHASE4_PRD.md` v1.0、`docs/PHASE4_ARCH.md` v1.0、`docs/PHASE3_DEV_A_REPORT.md`

---

## 1. 测试基线与被测产物

| 项 | 值 |
| :--- | :--- |
| 基准机 | `DEV-A`（iQOO Z6 / `V2220A` / `SM7325` / Adreno 642L） |
| 系统与内核 | Android 14（SDK 34），`vivo/PD2220/PD2220:14/UP1A.231005.007/compiler02101525:user/release-keys`，`Linux localhost 5.4.281-qgki-gbfef221370b4 #1 SMP PREEMPT Tue Feb 10 15:44:32 CST 2026 aarch64 Toybox` |
| 内存页大小 | `4096`（`getconf PAGE_SIZE`） |
| 被测代码提交 | `729880a54b09b60688c7866b058331a44ffecaff`（`dev`，含 PR #34 ~ PR #41 合入） |
| QA APK | `app-qa.apk`，`12,930,543` 字节，SHA-256 `a37978791912aa2da0fd226e61223d0ae484149cff4ca5769613da08fee64e30`（已从 `729880a5` 全新构建，含更新后的 `assets/pc_bridge_test`） |
| Release 未签名 APK | `app-release-unsigned.apk`，`11,433,449` 字节，SHA-256 `308cbbdf2c471a8b7b2b9897a9452d8b451f558519b7d1f3fe8b5e94b71864e2`（DEX 验收 Intent 动作 `ACTION_HITS=0`） |
| 证据目录 | `~/phantomcore-qa/phase4_DEV-A_20261228_r1/`（含 `meta.txt`、`verdict.tsv`、`SHA256SUMS` 116 条，不含序列号与宿主机绝对路径） |
| 回归测试时间 | `2026-12-28 16:05:36 +0800` ~ `16:48:40 +0800` |

---

## 2. `AC-401` ~ `AC-408` 总表

| 编号 | 模块 | 合入 PR | `DEV-A` | `DEV-B` | `DEV-C` | 关键证据 / 结论摘要 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `AC-401` | M4-0a `OffscreenSink` 离屏渲染槽 | PR #36（`afd1fd5`） | **PASS** | **BLOCKED** | **BLOCKED** | 专项 `20` 次切换 `frames=2546`、`seq_strict=1`、`max_display_restore_us=34476`（`<= 50ms`）；本次 `1800s` soak 内 `20` 次真实切换亦全过（`sink_switches=41`、`drained=60`、`throttled=1285`、`max_display_restore_us=34870`、`crc_bad=0`） |
| `AC-402` | M4-0b 隐身真后台与空闲 `SIGSTOP` 冻结 | PR #37（`5231e72`） | **PASS** | **BLOCKED** | **BLOCKED** | `q4-1=A`（默认 `30000ms`）；5/5 核心守护豁免拒冻、2/2 伪造 `host_starttime` 拒冻、3.0s 冻态 `delta_ticks=0`、`last_resume_us=255`、停机扫冻 `sweep_resumed=2`、`max_resume_us=291` |
| `AC-403` | M4-1a 融合会话注册表与 `displayId=0` | PR #38（`b4b1a61`） | **PASS** | **BLOCKED** | **BLOCKED** | `q4-2=A`（`PC_FUSION_MAX_SESSIONS=4`）、`reported_display_id=0`、`invariant_ok=1`、单前台租约互斥；本次回归 `pc_fusion_test --mode=verify` `10/10 PASS` |
| `AC-404` | M4-1b 多任务独立卡片与桌面快捷方式 | PR #39（`56b41ad`） | **PASS** | **BLOCKED** | **BLOCKED** | `FusionAppActivity` 双独立卡片、`excludeFromRecents`（`0x10080000 → 0x10880000`）、`ShortcutManager` 如实返回 `status="pin_requested"`、4 次交替切卡 `lease_gen 4→7`、`LOGCAT_ALERTS=0` |
| `AC-405` | M4-2a 宿主中文输入法桥接（`PC_CH_IME=5`） | PR #40（`56f2cdd`） | **PASS** | **BLOCKED** | **BLOCKED** | `BaseInputConnection` → `:hw_bridge` → Guest 5/5 逐字节一致、磁盘/logcat 零明文留痕；本次回归 `pc_ime_test --mode=proto` `23/23 PASS`（`hw_open_fds 87->87 delta=0`） |
| `AC-406` | M4-2b 通知代理与受控 Intent 桥接（`PC_CH_BRIDGE=6`） | PR #41（`729880a`） | **PASS** | **BLOCKED** | **BLOCKED** | `SHARE_FILE` 只读授权、`PendingIntent`（`FLAG_IMMUTABLE`）真实唤醒（`last_resume_us=297`、`T → R`）；本次以全新 `/etc/hosts` 构建包在 `DEV-A` 复测 `pc_bridge_test --mode=proto` **`24/24 PASS`**（`hw_open_fds 87->87 delta=0`） |
| `AC-407` | M4-2c `DEV-A` 全量防退化回归 | 本报告 | **PASS** | — | — | `AC-01` ~ `AC-08`（含 `1800s` `pc_soak` + `20` 次 `OffscreenSink` 切换）、`AC-206` ~ `AC-209` 及 Phase 3/4 抽检全过（见 §3 与 §4） |
| `AC-408` | 安全、依赖、对齐与 G4 零泄密门禁 | 本报告 | **PASS** | **BLOCKED** | **BLOCKED** | QA & Release `38 ELF LOAD Align=0x4000`、`REDLINE PASS`、`verify_prerelease.sh` `REVIEW (FAIL=0 BLOCKED=0)`、`c4_gradle_deps=0`、DEX `ACTION_HITS=0`、APK G4 `0` 命中、17/17 独立 C17 宿主单测 PASS（见 §5） |

---

## 3. `AC-407` Phase 1 防退化回归（对比 Phase 3 `DEV-A` 基线）

| 子项 | Phase 3 基线（`99be3f8`） | Phase 4 实测（`729880a`） | 结论 | 备注 / 双轨记录（G7） |
| :--- | :--- | :--- | :--- | :--- |
| `AC-01` | `page_size=4096`, `seccomp=2`, `tracer_pid=0`, `nofile=32768`, `ppk_state=LIFTED` | `page_size=4096`, `kernel=5.4.281-qgki-gbfef221370b4`, `seccomp=2`, `tracer_pid=0`, `nofile=32768/32768`, `ppk_state=LIFTED`, `self_exe` 位于 `lib/arm64/libphantom_init.so` | **PASS** | 与 Phase 3 完全一致 |
| `AC-02` | `16/17 PASS` + 行 16 人工 `PASS` | `verify_ac02.sh`：`16/17 PASS`（含 H-01 负对照 `rc=1 dynamic=0/100 target_started=yes`、`dynamic 100/100`、`static`、`shebang 2`、`nested 3`、`AT_PAGESZ=4096`、`cloaked fd base=32704` `EBADF`、`avc` 空） | **PASS** | 双轨核对：行 16 `REVIEW` 人工核对 `host_view_high_slot.txt`（`nofile_hard=32768 high_slot_fd_count=1`）与 `guest_view_self_fd.txt`（仅 `0..4`），判 `PASS` |
| `AC-03` | `12/12`, `sigaltstack 1000/1000`, `8×100k errors=0` | `checks=12 mismatch=0 bypass=0 failed=0`, `sigaltstack 1000/1000`, `8 threads × 100000 errors=0`, 全部 5 个 Guest 进程 `TracerPid=0 Seccomp=2` | **PASS** | 零退化 |
| `AC-04` | `failed=0`, `fd_delta=0`, `p50_us=967`, `p99_us=1782`, `elapsed_ms=34258`, `binderd_fd 18->18` | `sync 100000/100000`, `fd 10000/10000`, `oneway 10000/10000`, `reentry 1000/1000`, `death 100/100`, `failed=0`, `fd_delta=0`, `p50_us=540`, `p99_us=1887`, `elapsed_ms=27843`, `binderd_fd 18->18` | **PASS** | 零失败、零泄漏，中位延迟与总耗时均优于 Phase 3 基线 |
| `AC-05` | `1000/1000`, `live 5->5 zombie=0` | `t_vpid n=1000 ok=1000 failed=0 mismatch=0`, `fork_exit=350 exec=500 spawn=100 orphan=50`, `live 5->5 zombie=0`, `total_alloc=1166 total_release=1161` | **PASS** | 零退化、零僵尸残留 |
| `AC-06`（含 `AC-207`） | `rows=1920 avg_fps=29.28 crc_bad=0` | `rows=1908 seq=1..1924 strict_inc=True dur=65.00s avg_fps=29.34`（目标 `30Hz` 的 `97.8%`）, `max_gap_ms=79.9`, `crc_sampled=64 crc_bad=0`, `zero_copy=true cpu_copy_bytes=0 software_renderer=false`, `frames_dropped=32`, 3 张 PNG SHA-256 互异 | **PASS** | 零拷贝与 CRC 全过，`max_gap_ms` 优于 Phase 3（`104.6ms`） |
| `AC-07` | `20/20 OK`, `min=4.232s avg=4.305s max=4.346s` | **`20/20 OK`**, `min=4.194s avg=4.278s max=4.378s`（上限 `30s`） | **PASS** | 20 轮极差 `0.184s`，较 Phase 3 均值再降 `27ms` |
| `AC-08`（`1800s` `pc_soak` + `20` 次 `OffscreenSink` 切换） | `txn_ok=179900 txn_failed=0`, `pss_kb 84427→110108→108077`, `init_fd 13->13`, `binderd_fd 18->18` | 实跑 `16:18:03 ~ 16:48:40`（`duration=1800`）并注入 **`20` 次真实 `KEYCODE_HOME`（3s 后台驻留）↔ `MainActivity` 切换**：`pc_soak` `txn_ok=179800 txn_failed=0 fd_ok=8990 fd_failed=0 spawn_ok=1790 spawn_failed=0 failed=0 result=PASS`；`H-02` `verify_ac08.sh` 单源复核 `PASS` 且 **`H-02 REPLAY PASS (4/4)`**；`OffscreenSink` `sink_switches=41`、`offscreen_frames_drained=60`、`offscreen_frames_throttled=1285`、`restore_samples=20`（`min=4584μs`、`last=18279μs`、**`max=34870μs <= 50000μs`**）、`frames_soak.csv` `rows=51903 seq=1..53353 strict_inc=True`、`frames_dropped=209`（`0.40%`）、`crc_sampled=150 crc_bad=0`、`zero_copy=true cpu_copy_bytes=0`；`pss_kb` `87704 (0s) → 98924 (60s) → 96724 (120s) → 104431 (1800s)`（较 `60s` **`+5.57%`**、远低于 `20%` 上限）；`init_fd 13→14(稳态)→13`、`binderd_fd 18→22(稳态)→18`、`guest_fd_total 38→57(稳态)→38`、`vpid_live 8→5 zombie=0`、`engine_alive=1`、`ns_init == ns_app == mnt:[4026534411]`、`logcat_alerts.txt = 0 B`、停机后 `ps -ef` 无残留 | **PASS** | 30 分钟高负荷叠加 20 次真实前后台槽位切换：零崩、零断流、零泄漏、零误冻 |

---

## 4. `AC-407` Phase 2 回归（`AC-206` ~ `AC-209`）与 Phase 3/4 抽检

| 子项 | 结论 | 本次实测关键数据 |
| :--- | :--- | :--- |
| `AC-206`（Vulkan AHB 60s + Surface 重建） | **PASS** | `force=vk`：`rows=1843 seq=1..1882 strict_inc=True dur=63.99s avg_fps=28.79`（目标 `30Hz` 的 `96.0%`），`max_gap_ms=1327.6`（单次刻意 `KEYCODE_HOME` Surface 重建窗口），`crc_sampled=25 crc_bad=0`，`zero_copy=true cpu_copy_bytes=0`，**`frames_dropped=0`**，`sink_switches=3`，`offscreen_frames_drained=2`，`offscreen_frames_throttled=37`，`max_display_restore_us=32647`（`<= 50ms`）；`:gpu_slot` FD 含 `dmabuf=6`、`sync_file=5`、`/dev/kgsl-3d0=1`；3 张 PNG SHA-256 互异 |
| `AC-207`（GLES 兜底 60s） | **PASS** | 见 §3 `AC-06`（`auto` 选 `gles`：`avg_fps=29.34`、`crc_bad=0`、`zero_copy=true`、`software_renderer=false`） |
| `AC-208`（Codec2 解码代理） | **PASS** | `pc_codectest --list` 发现 `c2.qti.avc.decoder` / `c2.qti.hevc.decoder`；H.264 HW `1050/1050`（`ref_mismatched=0`、`host=94->94`、`guest=4->4`、`17982ms`）、HEVC HW `1050/1050`（`ref_mismatched=0`、`host=94->94`、`guest=4->4`、`18177ms`）、H.264 SW 回落 `c2.android.avc.decoder` `1050/1050`（`ref_mismatched=0`、`host=98->98`、`guest=4->4`、`20661ms`） |
| `AC-209`（可听音频 / 传感器 / 触控） | **PASS** | **音频**（`input keyevent 24` 抬出静音，测后 `keyevent 25` 恢复）：`Stream volumes in dB` `3:-46`（`Muted: false`），`AudioFlinger` Track `71` `Active=yes`、`Client=5456`、`SRate=48000`、`G db=-46`、`Server=0000AC80 -> 00047040`、`Underruns=0`；`pc_audiotest` `720000/720000 xrun=0 underrun=0 host=86->86(delta=0) guest=4->4(delta=0) PASS`。**传感器**：`total=3517 win=2932 mean_hz=209.00 max_gap_ms=12.07 overrun=0 host=88->88(delta=0) guest=4->4(delta=0) PASS`。**触控**（预热后稳态）：`events=63 min=10 host=87->87(delta=0) guest=4->4(delta=0) PASS` |
| Phase 3 / 4 核心抽检 | **PASS** | `pc_ksu_test --mode=unauth` `3/3 PASS`；`pc_meta_test --mode=unpriv` `6/6 PASS`；`pc_sink_test --mode=proto` `9/9 PASS`；`pc_fusion_test --mode=verify --expect-active 1 --expect-count 2 --bg-session 2` `10/10 PASS`；`pc_ime_test --mode=proto` `23/23 PASS`（`hw_open_fds 87->87 delta=0`）；**`pc_bridge_test --mode=proto` `24/24 PASS`（`hw_open_fds 87->87 delta=0`，设备内二进制已复核含 `/etc/hosts` 测试串）** |

---

## 5. `AC-408` 静态门禁、安全、依赖与 G4 零泄密证据

- **对齐检查（`tools/check_align.sh`）**：QA APK 与 Release 未签名 APK 均为 **`ALIGN PASS: 38 ELF, all LOAD Align=0x4000`**。
- **红线扫描（`tools/redline_scan.sh`）**：`REDLINE PASS`。
- **发布前门禁（`tools/verify_prerelease.sh`，exit `3`）**：`REVIEW (FAIL=0 BLOCKED=0)` —— `177/177` 源码文件含中文注释、`c2_n_placeholder_dirs=0`、`c2_phase1_out_of_scope_symbols=0`、`c4_gradle_deps=0`、`c5_unsafe_c=0`、检查 5 关键字命中=`10`（维持既有基线，零新增）、`c5_exported=1`、`allowBackup=false`。
- **许可证**：根目录 `LICENSE` 为 `MITNC-1.0`；零 `androidx.*` 运行时依赖；既有第三方组件保留原始许可证于 `NOTICE`。
- **Release DEX 验收入口审计**：`pc.bridge.action`、`pc.ime.action`、`pc.fusion.action`、`pc.sink.action`、`pc.freeze.action`、`pc.phoneinj`、`pc.clone` 全部 `ACTION_HITS=0`（仅余空实现 `QaActionHook` 桩类）。
- **APK 与证据 G4 扫描**：`QA_G4_HITS=0 []`、`RELEASE_G4_HITS=0 []`、`META_VERDICT_G4_CLEAN`（`meta.txt` 与 `verdict.tsv` 均 `0` 命中）。
- **宿主 C17 单测（`clang -std=c17 -Wall -Wextra -Werror -Inative/include`）**：`17/17` 独立可移植单测全过（`backend_test`、`bridge_test`、`crash_diag_test`、`elf_clone_test`、`elf_map_test`、`fb_test`、`fusion_test`、`gpu_proto_test`、`hw_proto_test`、`ime_test`、`ksu_test`、`lifecycle_test`、`overlay_test`、`phone_inj_test`、`quirks_test`、`recovery_test`、`zygisk_test`）；其余 6 项依赖 Linux UAPI 头文件或跨模块链接（`binderd_test`、`filter_test`、`meta_test`、`props_test`、`rootwalk_test`、`vpid_test`），已在 CI / Linux 构建或真机回归中覆盖。

---

## 6. 遗留提醒与 `DEV-B` / `DEV-C` 覆盖状态

| 项 | 当前状态 | 说明 |
| :--- | :--- | :--- |
| `DEV-B`（荣耀 Magic7 Pro，16KB 页） | **BLOCKED** | 远端真机未接入；待后续补验 Phase 2 ~ Phase 4 全部对应验收项（含 16KB 宿主下 `OffscreenSink`、冻结兼容性与融合卡片） |
| `DEV-C`（OPPO R11，4KB 老核下限） | **BLOCKED** | 远端真机未接入；待后续补验老核 GLES 兜底、`SIGSTOP` 后台保活兼容性与融合桥接 |
| `P4-0a` / `AC-407` 少量丢帧观察 | 非阻塞 P2 | 常规 `GLES` 60s `frames_dropped=32`、`1800s` soak + `20` 次切换 `frames_dropped=209`（`0.40%`）、`Vulkan` 60s `frames_dropped=0`；`crc_bad` 恒为 `0`，可留 Phase 5 优化 |
| `QaActionHook.kt:65` 弃用告警 | 非阻塞 P2 | `MODE_BACKGROUND_ACTIVITY_START_ALLOWED` 在更高 SDK 上有弃用提示，仅存在于 `debug` 源集 |
| Phase 5 待办与既有遗留 | 规划中 | 全量 `/proc` 与 `NETLINK_ROUTE` 净化、CI 自动构建 16KB AOSP 基础镜像、三机自动化回归，以及 Issue #33 跟踪的 Release `pc.gvisor` 开关 / 真实厂商 `PhoneInjection` 样本 / `120Hz` 丢帧优化 |
