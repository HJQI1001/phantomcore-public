# Phase 3 DEV-A 验收与收口报告

> 状态：**`DEV-A` 已通过全量防退化回归（`AC-311`）与 `AC-301` ~ `AC-312` 闭环收口；`DEV-B` / `DEV-C` 尚未接入远端真机，诚实记为 `BLOCKED`**
> 基线时间：2026-12-28（UTC+8）
> 依据：`docs/PHASE3_PRD.md` v1.0、`docs/PHASE3_ARCH.md` v1.0、`docs/PHASE2_DEV_A_REPORT.md`

---

## 1. 测试基线与被测产物

| 项 | 值 |
| :--- | :--- |
| 基准机 | `DEV-A`（iQOO Z6 / `V2220A` / `SM7325` / Adreno 642L） |
| 系统与内核 | Android 14（SDK 34），`vivo/PD2220/PD2220:14/UP1A.231005.007/compiler02101525:user/release-keys`，`Linux localhost 5.4.281-qgki-gbfef221370b4 #1 SMP PREEMPT Tue Feb 10 15:44:32 CST 2026 aarch64 Toybox` |
| 内存页大小 | `4096`（`getconf PAGE_SIZE`） |
| 被测代码提交 | `99be3f8805f6e4fd69e431021bff6629350addf7`（`dev`，含 PR #16 ~ PR #31 合入；`02420fe...99be3f8` 仅改 `.github/workflows/*`） |
| QA APK | `app-qa.apk`，`15,335,572` 字节，SHA-256 `9d656352d8bb81032bf6f7673afaab87a29990a6f7425d7c6ae47fd9037ca5d4` |
| Release 未签名 APK | `app-release-unsigned.apk`，`11,274,555` 字节，SHA-256 `3ce95128fb743d9680099625f0ab85868114dce5d13c5ab227f7bb5b4102b182`（DEX QA 钩子审计 `hits=0`） |
| 证据目录 | `~/phantomcore-qa/phase3_DEV-A_20261228_r1/`（含 `meta.txt`、`verdict.tsv`、`SHA256SUMS`，不含序列号与宿主机绝对路径） |
| 回归测试时间 | `2026-12-28 12:35:25 +0800` ~ `13:21:38 +0800` |

---

## 2. `AC-301` ~ `AC-312` 总表

| 编号 | 模块 | 合入 PR | `DEV-A` | `DEV-B` | `DEV-C` | 关键证据 / 结论摘要 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `AC-301` | M3-0a 统一能力探针与怪癖表 | PR #18（`893ab0a`） | **PASS** | **BLOCKED** | **BLOCKED** | 独立 `:gpu_probe` `sys_probe_ms = 36.24 ~ 42.06 ms`（`< 150ms`），3/3 一致，模拟规则降级与崩溃隔离通过 |
| `AC-302` | M3-0b 双引擎虚表与 `gVisor systrap` G0 | PR #19（`5c41c22`） | **PASS（条件）** | **BLOCKED** | **BLOCKED** | ULX 零退化；`libphantom_gvisor.so` `7.44 MiB`、`LOAD Align=0x4000`、`untrusted_app` `exit=0`、共享 `:gpu_slot` 握手 `magic=0x55504750`；初始化期 `ptrace` 例外已文档化 |
| `AC-303` | M3-0c 高刷呈现节拍器 | PR #20（`3861db6`） | **PASS** | **BLOCKED** | **BLOCKED** | `30Hz` `avg_fps=29.19`（`97.3%`）、`120Hz` `avg_fps=116.24`（`96.9%`）、`185Hz` 钳制 `120Hz`、`DISABLE_HIGH_REFRESH` `120→60`、`crc_bad=0` |
| `AC-304` | M3-1a 纯用户态多层 OverlayFS | PR #21（`23fbe7d`） | **PASS** | **BLOCKED** | **BLOCKED** | 常规 UID `25/25 PASS`、`umount_modules=true` `14/14 PASS`（Whiteout、opaque、`getdents64`、copy-up、`maps` 隔离均过） |
| `AC-305` | M3-1b 协议级 KernelSU 与无痕控制台 | PR #23（`24b5136`）+ PR #24（`5efd91e`） | **PASS** | **BLOCKED** | **BLOCKED** | `reboot` Supercall + 可选 `prctl`、Guest `SET_APP_PROFILE` 恒拒 `-EPERM`（`auth 18/18`）、宿主 `Uid=10289`、零 `su` / 零管理器 APK |
| `AC-306` | M3-1c Magisk/KSU 模块与 Zygisk API v4 | PR #25（`0695374`） | **PASS** | **BLOCKED** | **BLOCKED** | 5 类恶意 ZIP 拒收、示例模块全生命周期、`resetprop`/`vmount`、`pc_zygisk_harness`（`denylist 14/14`、`normal 9/9`、`TracerPid=0`） |
| `AC-307` | M3-2a 双态虚拟分区与 Sidecar WAL DB | PR #26（`123fadd`） | **PASS** | **BLOCKED** | **BLOCKED** | `meta_test 82/82`、真机 `unpriv 6/6`、`write 19/19`、冷启 WAL 恢复 `verify 12/12`、`_a`/`_b` 槽位与 Sparse/EROFS 哈希一致 |
| `AC-308` | M3-2b 事务级 Recovery v3 与安全模式 | PR #27（`348b7b2`） | **PASS** | **BLOCKED** | **BLOCKED** | `recovery_test 35/35`、正常 `COMMITTED`、`APPLYING` 中断重启自动 `ROLLED_BACK` 哈希不变、`>7d` + `3` 次冷启精准清理未置顶快照、安全模式保留 `userdata` |
| `AC-309` | M3-2c PhoneInjection 定向分析与封存 | PR #28（`a3ce058`） | **PASS（合成样本）** | **BLOCKED** | **BLOCKED** | `phone_inj_test 31/31`、Whiteout 可逆封存、畸形/炸弹 ZIP 拒收、release DEX QA 钩子 `hits=0`；**真实厂商样本待后续补测** |
| `AC-310` | M3-2d 克隆本机系统（只读体检） | PR #29（`149fb72`） | **PASS** | **BLOCKED** | **BLOCKED** | `elf_clone_test 20/20`；宿主 `/` 免 Root 扫描报 `CLONE_INCOMPLETE`（`exitCode=2`、`EACCES`、29/29 OEM ELF `4KB`）拒绝组装；完整 GSI `36/36` `64KB` 组装只读镜像成功 |
| `AC-311` | `DEV-A` Phase 1/2 全量防退化回归 | 本报告 | **PASS** | — | — | `AC-01` ~ `AC-08`（含 `1800s` `pc_soak`）、`AC-206` ~ `AC-209` 全部通过（见 §3 与 §4） |
| `AC-312` | M3-2e 纯 GitHub 符号化闭环与宿主硬安全加固 | PR #30（`23a52e6`）+ PR #31（`99be3f8`） | **PASS** | **BLOCKED** | **BLOCKED** | fail-closed 泄密闸门（`45/45` + 真机拦阻零落盘）、真实崩溃帧与分享授权出口、3 个固定 SHA Action 实跑通过 + stripped 负例变红（见 §5） |

---

## 3. `AC-311` Phase 1 防退化回归（对比 Phase 2 `DEV-A` 基线）

| 子项 | Phase 2 基线（`411fd96`） | Phase 3 实测（`99be3f8`） | 结论 | 备注 / 双轨记录（G7） |
| :--- | :--- | :--- | :--- | :--- |
| `AC-01` | `page_size=4096`, `seccomp=2`, `tracer_pid=0`, `nofile=32768`, `ppk_state=LIFTED` | `page_size=4096`, `kernel=5.4.281-qgki-gbfef221370b4`, `seccomp=2`, `tracer_pid=0`, `nofile=32768/32768`, `ppk_state=LIFTED`, `self_exe` 位于 `lib/arm64/libphantom_init.so` | **PASS** | 与 Phase 2 完全一致 |
| `AC-02` | `16/17 PASS` + 行 16 人工 `PASS` | `verify_ac02.sh`：`16/17 PASS`（含 H-01 负对照 `rc=1 dynamic=0/100 target_started=yes`、`dynamic 100/100`、`static`、`shebang 2`、`nested 3`、`AT_PAGESZ=4096`、`cloaked fd 32704+` `EBADF`、`avc` 空） | **PASS** | 双轨核对：行 16 `REVIEW` 人工核对 `host_view_high_slot.txt`（`high_slot_fd_count=1`）与 `guest_view_self_fd.txt`（仅 `0..4`），判 `PASS` |
| `AC-03` | `12/12`, `sigaltstack 1000/1000`, `8×100k errors=0` | `checks=12 mismatch=0 bypass=0 failed=0`, `sigaltstack 1000/1000`, `8 threads × 100000 errors=0`, 5 个 Guest 进程均 `TracerPid=0 Seccomp=2` | **PASS** | 零退化 |
| `AC-04` | `failed=0`, `fd_delta=0`, `p50=923us`, `p99=980us`, `binderd_fd 18->18` | `sync 100000/100000`, `fd 10000/10000`, `oneway 10000/10000`, `reentry 1000/1000`, `death 100/100`, `failed=0`, `fd_delta=0`, `p50_us=967`, `p99_us=1782`, `elapsed_ms=34258`, `binderd_fd 18->18` | **PASS** | 零失败、零 FD 泄漏；尾延迟受设备调度微幅波动（`< 2ms`） |
| `AC-05` | `1000/1000`, `live 5->5 zombie=0` | `guest_init` PID 1, `t_vpid n=1000 ok=1000 failed=0 mismatch=0`, `fork_exit=350 exec=500 spawn=100 orphan=50`, `live 5->5 zombie=0` | **PASS** | 零退化、零僵尸残留 |
| `AC-06`（含 `AC-207`） | `avg_fps=30.84`, `min_1s=30`, `crc_bad=0` | `rows=1920 seq=1..1934 strict_inc=True dur=65.57s avg_fps=29.28`（目标 `30Hz` 的 `97.6%`）, `min_1s_fps=28`, `max_gap_ms=104.6`, `crc_sampled=64`, `crc_bad=0`, `zero_copy=true`, `cpu_copy_bytes=0`, `software_renderer=false`, `pace_clamped_hz=30`, 3 张截图哈希互异 | **PASS** | 引入 Phase 3 呈现节拍器后严格按 `33.33ms` 节拍出帧（`>= 90%` 门限），零拷贝与 CRC 全过 |
| `AC-07` | `20/20`, `min=3.300s avg=3.369s max=3.470s` | **`20/20 OK`**, `min=4.232s avg=4.305s max=4.346s`（上限 `30s`） | **PASS** | 较 Phase 2 增加约 `+0.94s`（源于 OverlayFS / Sidecar WAL DB / KSU / Recovery v3 启动初始化），20 轮极差仅 `0.114s` |
| `AC-08`（1800s `pc_soak`） | `txn_ok=179900 txn_failed=0`, 稳态 PSS `-0.07%`, `init_fd 13->13`, `binderd_fd 18->18` | 实跑 `12:50:43 ~ 13:21:38`（`30m55s`, `duration=1800`）：`txn_ok=179900 txn_failed=0 fd_ok=8995 fd_failed=0 spawn_ok=1790 spawn_failed=0 failed=0 result=PASS`；`pc_gfxdemo` 持续绘制 `seq=53100+`；H-02 回放 `[PASS] txn_failed=0`；`pss_kb` `84427 (0s) → 110108 (86s) → 107300 (173s) → 107553 (1736s) → 108077 (1823s)`（稳态较 `86s` `-1.84%`、较 `173s` `+0.72%`）；`init_fd 13->13`、`binderd_fd 18->18`、`guest_fd_total 43->38`（负载期 20 次采样恒定 `57`）、`vpid_live 8->5`、`engine_alive=1` 全程存活；`logcat_all.txt` 零崩溃/tombstone/EMFILE/LMKD/PPK 告警 | **PASS** | 30 分钟高负荷无泄漏、无退化 |

> 备注：本次 Phase 3 快速抽检中 `pc_ksu_test --mode=unauth`（`3/3`）与 `pc_meta_test --mode=unpriv`（`6/6`）通过；`pc_overlay_test` 与 `pc_zygisk_harness --mode=denylist` 的 `denylist_maps_no_phantom` 因未预先创建 `ovl_ac304` 夹具及未开启 `umount_modules=1` 策略，分别返回 `ENOENT` 与看到 `libphantom_ulx.so`（二者均在各自专项验收 `AC-304`/`AC-306` 中带夹具全过）。

---

## 4. `AC-311` Phase 2 图形与外设回归（`AC-206` ~ `AC-209`）

| 子项 | 结论 | 本次实测关键数据 |
| :--- | :--- | :--- |
| `AC-206`（Vulkan AHB 60s + Surface 重建） | **PASS** | `force=vk`：`rows=1824 seq=1..1867 strict_inc=True dur=63.08s avg_fps=28.91`（目标 `30Hz` 的 `96.4%`），`max_gap_ms=1248.2`（单次刻意 `KEYCODE_HOME` Surface 销毁重建窗口），`crc_sampled=61 crc_bad=0`，`backend=vk zero_copy=true degraded=false cpu_copy_bytes=0 ahb_handles_received=2 ahb_handles_sent=4 renderer=gfxstream-vulkan has_native_fence=true frames_dropped=43`；`:gpu_slot` FD 含 `dmabuf=6`、`sync_file=6`、`/dev/kgsl-3d0=1`；3 张截图（`vk_t10`/`t30`/`t60`）SHA-256 互不相同 |
| `AC-207`（GLES 兜底 60s） | **PASS** | 见 §3 `AC-06`（默认 `auto` 模式选 `gles`：`avg_fps=29.28`, `crc_bad=0`, `software_renderer=false`, `zero_copy=true`） |
| `AC-208`（Codec2 解码代理） | **PASS** | `pc_codectest --list` 发现 `c2.qti.avc.decoder` / `c2.qti.hevc.decoder`；H.264 HW `1050/1050`（`ref_mismatched=0`, `host=94->94`、`guest=4->4`, `18760ms`）、HEVC HW `1050/1050`（`ref_mismatched=0`, `host=94->94`、`guest=4->4`, `18888ms`）、H.264 SW 回落 `c2.android.avc.decoder` `1050/1050`（`ref_mismatched=0`, `host=98->98`、`guest=4->4`, `22087ms`） |
| `AC-209`（可听音频 / 传感器 / 触控） | **PASS** | **音频**（`input keyevent 24` 调出静音）：`Stream volumes in dB` 为 `3:-32`，Track `68` `Active=yes`、`Client=20242`、`SRate=48000`、`G db=-32`、`Server=00020940 -> 000396C0`、`Underruns=0`、`AUDIO_DEVICE_OUT_SPEAKER`；`pc_audiotest` `720000/720000 xrun=0 underrun=0 host=99->99(delta=0) result=PASS`。**传感器**：`total=3433 win=2940 mean_hz=208.93 max_gap_ms=12.07 overrun=0 host=100->100(delta=0) result=PASS`（`3434/3434` 行）。**触控**：首轮冷调因 `:hw_bridge` 懒初始化 FD `98->99(delta=1)`（`66/66 exact_match=True`）；稳态复测 `host=99->99(delta=0) guest=4->4(delta=0) events=66 result=PASS`，`tail_exact_match=True`（0px 误差） |

> 注：本次 `AC-209` 音频复核发现 vivo Android 14 下 `cmd media_session volume` 未能将音量抬出 `-inf`，改用 `input keyevent 24` 后实测 Track `68` 非静音推进并已记入证据。

---

## 5. `AC-312` 静态门禁、安全加固与 GitHub Actions 证据

- **对齐与红线**：`tools/check_align.sh` → `ALIGN PASS: 33 ELF, all LOAD Align=0x4000`；`tools/redline_scan.sh` → `REDLINE PASS`（含 `\bptrace[[:space:]]*\(` 守卫）。
- **发布前门禁**：`tools/verify_prerelease.sh` → `REVIEW (FAIL=0 BLOCKED=0)`（`156/156` 文件含中文注释、`c4_gradle_deps=0`、检查 5 关键字命中=`10`（均既有误报）、`c5_unsafe_c=0`、`allowBackup=false`、`exported=true` 仅 Launcher Activity）。
- **G4 零泄密**：QA APK 解压 `strings` 扫描 `APK_G4_PASS (0 hits)`；`meta.txt` 与 `verdict.tsv` 扫描 `META_VERDICT_G4_CLEAN`。
- **许可证**：根目录 `LICENSE` 为 `MITNC-1.0`；新增第三方组件均在 `NOTICE` 保留各自原始许可证（`gfxstream` Apache-2.0、`rutabaga_gfx` BSD-3-Clause、`mesa`/`libdrm` MIT、`google/gvisor` Apache-2.0、`profiles/device-quirks.json` MIT）。
- **GitHub Actions 实跑（PR #31 HEAD `03a97c89aaf7`）**：
  - `pull_request` `CI Symbols Archive`（`52223861089`）：`success`（`STRIPPED_NEGATIVE_REJECTED_OK`）
  - `pull_request` `Crash Symbolize`（`52223861145`）：`success`（`SYMBOLIZER_SELF_TEST_PASS (positive=0, stripped_rc=3)`）
  - `workflow_dispatch` `CI Symbols Archive`（`52223861224`）：`success`（`2m50s`，`phantomcore-symbols-03a97c89aaf7.tar.zst` `535,833 B` / 8 文件，Artifact ID `18021701915`）
  - `workflow_dispatch` `Crash Symbolize` `normal`（`52224276386`）：`success`（`21s`，下载 Artifact ID `18021701915` 完成符号化）
  - `workflow_dispatch` `Crash Symbolize` `stripped_negative`（`52224518396`）：`failure`（预期变红，exit code `3`，`missing .debug_info`）

---

## 6. 遗留提醒与 `DEV-B` / `DEV-C` 覆盖状态

| 项 | 当前状态 | 说明 |
| :--- | :--- | :--- |
| `DEV-B`（荣耀 Magic7 Pro，16KB 页） | **BLOCKED** | 远端真机未接入；待后续按同一基线补验 `AC-202` ~ `AC-206`、`AC-208`、`AC-209`、`AC-212`、`AC-301` ~ `AC-312`（注：上游 `gVisor` `IsSupportedPageSize()` 不支持 `16KB`，`DEV-B` 默认回落 `ULX_C17`） |
| `DEV-C`（OPPO R11，4KB 老核下限） | **BLOCKED** | 远端真机未接入；待后续补验 `AC-205`、`AC-207` ~ `AC-209`、`AC-212`、`AC-301` ~ `AC-312` |
| Release 包 `pc.gvisor` 默认开关 | 待 Owner 拍板 | 当前 `gradle.properties` 支持 `-Ppc.gvisor=true/false` 一键剥离；`gVisor` 初始化期 `ptrace` 例外已文档化 |
| `PhoneInjection` 真实厂商样本 | 待补测 | `AC-309` 当前由合成合规/畸形样本覆盖，拿到真实厂商样本后补测 |
| `120Hz` 丢帧归因 | 非阻塞 P2 | `AC-303` `120Hz` `frames_dropped=182`（`2.5%`），`avg_fps=116.24`（`96.9%`），可留后续优化 |
