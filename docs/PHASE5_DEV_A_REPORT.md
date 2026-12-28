# Phase 5 DEV-A 验收与收口报告

> 状态：**`DEV-A` 已通过全量防退化回归（`AC-507`，含 `1800s` `pc_soak` 与 `20` 次真实 `OffscreenSink` 前后台切换）及 `AC-501` ~ `AC-508` 闭环收口；`DEV-B` / `DEV-C` 已记录 W0 只读基线（见 `docs/devices/DEV_B_C_BASELINE.md`），运行时验收项诚实记为 `BLOCKED`**
> 基线时间：2026-12-28（UTC+8）
> 依据：`docs/PHASE5_PRD.md` v1.0、`docs/PHASE5_ARCH.md` v1.0、`docs/PHASE4_DEV_A_REPORT.md`

---

## 1. 测试基线与被测产物

| 项 | 值 |
| :--- | :--- |
| 基准机 | `DEV-A`（iQOO Z6 / `V2220A` / `PD2220` / `SM7325` / Adreno 642L / 120Hz） |
| 系统与内核 | Android 14（SDK 34），`Linux localhost 5.4.281-qgki-gbfef221370b4 #1 SMP PREEMPT aarch64` |
| 内存页大小 | `4096`（`getconf PAGE_SIZE`） |
| 被测代码提交 | `5701d201fadd78f66309823d46ac9abcd85c178e`（`dev`，含 PR #43 ~ PR #50 合入） |
| 默认构建开关 | `pc.gvisor=false`（`gradle.properties`；`-Ppc.gvisor=true` 可按需开启） |
| QA APK | `app-qa.apk`，`15,969,226` 字节，SHA-256 `1ace3cd012d01aa079c855ecc9eca6b6fe74db3dc209cff3013a2968e643edd5`（已安装至 `DEV-A` 并校验远端哈希一致） |
| Release 未签名 APK | `app-release-unsigned.apk`，`8,719,350` 字节，SHA-256 `b408014caec6ea599f20aa7bf7699a189bfc3572d4bc087060427d218ffa925e`（零 `libphantom_gvisor.so`、DEX 验收动作 `ACTION_HITS=0`） |
| 证据目录 | `~/phantomcore-qa/phase5_DEV-A_20261228_r1/`（含 `meta.txt`、`verdict.tsv`、`SHA256SUMS` 181 条，不含序列号与宿主机绝对路径） |
| 回归测试时间 | `2026-12-28 20:34:32 +0800` ~ `21:19:47 +0800` |

---

## 2. `AC-501` ~ `AC-508` 总表

| 编号 | 模块 | 合入 PR | `DEV-A` | `DEV-B` | `DEV-C` | 关键证据 / 结论摘要 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `AC-501` | M5-0a `/proc` 与 `uname()` 一致性净化 | PR #45（`9940728`） | **PASS** | **BLOCKED** | **BLOCKED** | 只读 `memfd` `mounts`/`mountinfo` 与 `stat().st_dev` 一致、`/proc/net/{unix,arp}` 返回 `EACCES`、维持 `Seccomp: 2` / `TracerPid: 0`；本次回归 `pc_proc_test` **`10/10 PASS`**（`sys=253:0/253:0 data=253:5/253:5`，`fd_delta=0`） |
| `AC-502` | M5-0b `SO_PEERCRED`、`NETLINK_ROUTE` 与端口禁令 | PR #46（`bc47bcf`） | **PASS** | **BLOCKED** | **BLOCKED** | `q5-1=A` 严守 `X-405` 保留宿主真实 `tun0`；Guest `bind(127.0.0.1:5037/5555)` 返回 `-EACCES`；畸形 Netlink 报文安全拒收；本次回归 `pc_net_test` **`9/9 PASS`**（`fd_delta=0`） |
| `AC-503` | M5-1a 编译期多态（`pc_build_poly.h`） | PR #47（`3b9f74b`） | **PASS** | **BLOCKED** | **BLOCKED** | `tools/gen_poly_header.py` 支持 `PC_POLY_SEED`（`q5-4=A`），双种子构建对齐与 `DEV-A` 冒烟全过、跨种子 WAL/DB 兼容可读；本次宿主单测 `poly_test` **PASS** |
| `AC-504` | M5-2a 免费 GitHub Actions 16KB 镜像 CI | PR #48（`b13739c`） | —（CI） | —（CI） | —（CI） | `.github/workflows/build-rootfs-16k.yml` 与 `recipes/android15_16k_gsi.json` 实跑：`52273803556`（绿）、`52274038991`（绿）、4KB 负例 `52273884128`（预期红） |
| `AC-505` | M5-2b 默认 `pc.gvisor=false` 与 `120Hz` 丢帧优化 | PR #49（`95154b8`） | **PASS** | **BLOCKED** | **BLOCKED** | `q5-3=A`：默认 QA/Release APK 含 `0` 个 `libphantom_gvisor.so`、10 个宿主 `.so` 均 `0` `ptrace` 符号/字符串；本次 **`120Hz × 60s`** `avg_fps=117.37`、`rendered=7043`、**`frames_dropped=0`（`0.00%`）**、`crc_bad=0` |
| `AC-506` | M5-3a 配置解耦、三机回归编排与文档同步 | PR #50（`5701d20`） | **PASS** | **BLOCKED** | **BLOCKED** | `profiles/{mem_tier,gpu_quirks}/`、`recipes/` 落地；`validate_profiles.py --check-docs --self-test` `SELF_TEST_PASS=5/5`、`doc_links=47`；`run_matrix.sh --mode quick` 实跑 **`pass=15 fail=0 blocked=0 skipped=1`**（exit `0`） |
| `AC-507` | M5-3b `DEV-A` 全量防退化回归 | 本报告 | **PASS** | — | — | `AC-01` ~ `AC-08`（含 `1800s` `pc_soak` + `20` 次真实 `OffscreenSink` 切换）、`AC-206` ~ `AC-209` 与 Phase 3/4/5 九项抽检全过（见 §3 与 §4） |
| `AC-508` | 安全、依赖、对齐与 G4 零泄密门禁 | 本报告 | **PASS** | **BLOCKED** | **BLOCKED** | QA & Release **`39 ELF LOAD Align=0x4000`**、`REDLINE PASS`、`verify_prerelease.sh` `REVIEW（FAIL=0 BLOCKED=0）`、`c4_gradle_deps=0`、DEX `ACTION_HITS=0`、APK G4 `0` 命中、`20/20` 独立 C17 宿主单测 PASS（见 §5） |

---

## 3. `AC-507` Phase 1 防退化回归（对比 Phase 4 `DEV-A` 基线）

| 子项 | Phase 4 基线（`729880a`） | Phase 5 实测（`5701d20`） | 结论 | 备注 / 双轨记录（G7） |
| :--- | :--- | :--- | :--- | :--- |
| `AC-01` | `page_size=4096`, `seccomp=2`, `tracer_pid=0`, `nofile=32768/32768`, `ppk_state=LIFTED` | `page_size=4096`, `kernel=5.4.281-qgki-gbfef221370b4`, `seccomp=2`, `tracer_pid=0`, `nofile=32768/32768`, `ppk_state=LIFTED`, `selected="ulx"`, `gvisor_bin_present=false`, `init`/`binderd` 均位于 `lib/arm64/` | **PASS** | 默认 `pc.gvisor=false` 生效 |
| `AC-02` | `16/17 PASS` + 行 16 人工 `PASS` | `verify_ac02.sh`：`16/17 PASS`（含 H-01 负对照 `rc=1 dynamic=0/100 target_started=yes`、`dynamic 100/100`、`static`、`shebang 2`、`nested 3`、`AT_PAGESZ=4096`、`cloaked fd base=32512` `EBADF`、`avc` 空） | **PASS** | 双轨核对：行 16 `REVIEW` 人工核对 `host_view_high_slot.txt`（`nofile_hard=32768 high_slot_fd_count=1`）与 `guest_view_self_fd.txt`（仅 `0..4`），判 `PASS`；动态多态后 `cloak_base=32512` 正常 |
| `AC-03` | `12/12`, `sigaltstack 1000/1000`, `8×100k errors=0` | `checks=12 mismatch=0 bypass=0 failed=0`, `sigaltstack 1000/1000`, `8 threads × 100000 errors=0`, 全部 7 个引擎/Guest 进程 `TracerPid=0 Seccomp=2` | **PASS** | 零退化 |
| `AC-04` | `failed=0`, `fd_delta=0`, `p50_us=540`, `p99_us=1887`, `elapsed_ms=27843`, `binderd_fd 18->18` | `sync 100000/100000`, `fd 10000/10000`, `oneway 10000/10000`, `reentry 1000/1000`, `death 100/100`, `failed=0`, `fd_delta=0`, `p50_us=609`, `p99_us=1814`, `elapsed_ms=28842`, `binderd_fd 18->18` | **PASS** | 零失败、零泄漏，`p99` 略优 |
| `AC-05` | `1000/1000`, `live 5->5 zombie=0` | `t_vpid n=1000 ok=1000 failed=0 mismatch=0`, `fork_exit=350 exec=500 spawn=100 orphan=50`, `live 5->5 zombie=0`, `total_alloc=1272 total_release=1267` | **PASS** | 零退化、零僵尸残留 |
| `AC-06`（含 `AC-207`） | `rows=1908 avg_fps=29.34 crc_bad=0 frames_dropped=32` | `rows=1768 seq=1..1768 strict_inc=True dur=59.91s avg_fps=29.47 csv_fps=29.51`（目标 `30Hz` 的 `98.2%`）, `max_gap_ms=101.6`, `crc_sampled=59 crc_bad=0`, `zero_copy=true cpu_copy_bytes=0 software_renderer=false`, **`frames_dropped=0`**, 3 张 PNG SHA-256 互异 | **PASS** | 丢帧由 `32` 降至 **`0`** |
| `AC-07` | `20/20 OK`, `min=4.194s avg=4.278s max=4.378s` | **`20/20 OK`**, `min=3.896s avg=4.165s max=4.487s`（上限 `30s`） | **PASS** | 均值较 Phase 4 再降 `113ms` |
| `AC-08`（`1800s` `pc_soak` + `20` 次 `OffscreenSink` 切换） | `txn_ok=179800 txn_failed=0`, `pss_kb +5.57%`, `frames_dropped=209(0.40%)`, `max_display_restore_us=34870` | 实跑 `20:49:07 ~ 21:19:47`（`duration=1800`、`final_el=1805`）并注入 **`20` 次真实 `KEYCODE_HOME`（3s 后台驻留）↔ `MainActivity` 切换**：`pc_soak` `txn_ok=179800 txn_failed=0 fd_ok=8990 fd_failed=0 spawn_ok=1790 spawn_failed=0 failed=0 result=PASS`；`H-02` `verify_ac08.sh` 单源复核 `PASS` 且 **`H-02 REPLAY PASS (4/4)`**；`OffscreenSink` `sink_switches=41`、`offscreen_frames_drained=60`、`offscreen_frames_throttled=1298`、`last_display_restore_us=8115`、**`max_display_restore_us=37569 <= 50000`**；`frames_soak.csv` `rows=51941 seq=1..53299 strict_inc=True dur=1799.92s`、`frames_rendered=52001`、**`frames_dropped=0`（`0.000%`）**、`crc_ok=1732/1732`（`crc_bad=0`）、`zero_copy=true cpu_copy_bytes=0`；`pss_kb` `87007 (0s) → 100787 (60s) → 95916 (1805s)`（较 `60s` **`-4.83%`**，较 `0s` `+10.24%`）；`init_fd 13→14→13`、`binderd_fd 18→22→18`、`guest_fd_total 57→57→38`、`vpid_live 8→5 zombie=0`、`binderd.json txn_total=360252 txn_failed=0`、`engine_alive=1`、`logcat_alerts.txt = 0 B`、停机后 `residual_procs=NONE` | **PASS** | 30 分钟高负荷叠加 20 次真实前后台切换：零崩、零断流、零丢帧、零泄漏；另经 `mnt_ns_verify.txt` 复核 `ns_init == ns_app == mnt:[4026534488]`（注：驱动脚本内嵌 Python `<3.12` f-string 引号转义导致中间态逐次采样文本为空，以权威 `gpu_slot_stats.json` 与 `offscreen_switch_log.txt` 20 条记录为准） |

---

## 4. `AC-507` Phase 2 / Phase 5 专项回归与 Phase 3/4/5 抽检

| 子项 | 结论 | 本次实测关键数据 |
| :--- | :--- | :--- |
| `AC-505`（GLES `120Hz × 60s`） | **PASS** | `rows=7043 seq=1..7043 strict_inc=True dur=59.95s avg_fps=117.37 csv_fps=117.48`（目标 `120Hz` 的 `97.8%`），`max_gap_ms=60.2`，`frames_rendered=7043`，`frames_sent=7043`，**`frames_dropped=0`（`0.00%`）**，`crc_sampled=59 crc_bad=0`，`zero_copy=true cpu_copy_bytes=0`，分阶段采样 `max_acquire_wait_us=20686`、`max_render_us=35968`、`max_fence_wait_us=0`、`max_send_us=9083` |
| `AC-206`（Vulkan AHB 60s + Surface 重建） | **PASS** | `pc.gpu.force=vk`：`rows=1734 seq=1..1772 strict_inc=True dur=59.90s avg_fps=29.53 csv_fps=28.95`，`max_gap_ms=1293.4`（单次刻意 `KEYCODE_HOME` Surface 重建窗口），`crc_sampled=31 crc_bad=0`，`zero_copy=true cpu_copy_bytes=0`，**`frames_dropped=0`**，`max_display_restore_us=7900`（`<= 50ms`），3 张 PNG SHA-256 互异 |
| `AC-207`（GLES 兜底 60s） | **PASS** | 见 §3 `AC-06`（`auto` 选 `gles`：`avg_fps=29.47`、`frames_dropped=0`、`crc_bad=0`、`zero_copy=true`、`software_renderer=false`） |
| `AC-208`（Codec2 解码代理） | **PASS** | `pc_codectest --list` 发现 `c2.qti.avc.decoder` / `c2.qti.hevc.decoder`；H.264 HW、HEVC HW、H.264 SW（`c2.android.avc.decoder`）均 **`1050/1050 ref_mismatched=0`**，宿主/Guest FD 变化均为 `delta=0` |
| `AC-209`（可听音频 / 传感器 / 触控） | **PASS** | **音频**（`input keyevent 24` 抬出静音，测后 `keyevent 25` 恢复静音）：`STREAM_MUSIC` `Muted: false`（`speaker: 1`），`AudioFlinger` Track `77` `Active=yes`、`Client=23460`、`SRate=48000`、`G db=-55`、`Server=00009600 -> 00045240`、`Underruns=0`；`pc_audiotest` `720000/720000 xrun=0 underrun=0 host=98->98(delta=0) guest=4->4(delta=0) PASS`。**传感器**：`total=6483 win=5850 mean_hz=417.84 max_gap_ms=5.91 overrun=0 host=100->100(delta=0) guest=4->4(delta=0) PASS`。**触控**（预热后稳态）：`events=53 min=10 host=99->99(delta=0) guest=4->4(delta=0) PASS` |
| Phase 3 / 4 / 5 九项抽检 | **PASS** | `pc_ksu_test --mode=unauth` `3/3`；`pc_meta_test --mode=unpriv` `6/6`；`pc_zygisk_harness --mode=normal` `9/9`；`pc_sink_test --mode=proto` `9/9`；`pc_fusion_test --mode=verify` `10/10`（经 `--ctl-cmd=17` 创建 2 会话核验后清理）；`pc_ime_test --mode=proto` `23/23`（`hw_open_fds 99->99 delta=0`）；`pc_bridge_test --mode=proto` `24/24`（`hw_open_fds 99->99 delta=0`）；`pc_proc_test` `10/10`（`st_dev` 与 `mountinfo` 一致，`fd 4->4`）；`pc_net_test` `9/9`（`fd 4->4`） |
| `run_matrix.sh --mode quick` | **PASS** | 在 `DEV-A` 实跑 `5701d201` 产物：**`pass=15 fail=0 blocked=0 skipped=1`**（exit `0`，`AC-08_SOAK` `SKIPPED`），自动推荐 `flagship_12g` |

---

## 5. `AC-508` 静态门禁、安全、依赖与 G4 零泄密证据

- **对齐检查（`tools/check_align.sh`）**：QA APK 与 Release 未签名 APK 均为 **`ALIGN PASS: 39 ELF, all LOAD Align=0x4000`**。
- **默认 `pc.gvisor=false` 与零 `ptrace` 核查（`AC-508/gvisor_ptrace_audit.txt`）**：QA 与 Release APK 均 `gvisor_so_count=0`，均完整打入 `assets/{device-quirks.json,mem_tier/*.json,gpu_quirks/*.json}`；全部 `10` 个宿主 `lib/arm64-v8a/*.so` 经 `llvm-readelf -sW` 与 `strings` 核验均为 **`sym_ptrace=0 str_ptrace=0`**。
- **配置与文档校验（`tools/validate_profiles.py --check-docs --doc docs/PHASE5_DEV_A_REPORT.md --self-test`）**：`SELF_TEST_PASS=5/5`，`VALIDATE_PROFILES_PASS device_rules=2 mem_tiers=3 gpu_quirks=3 recipes=2 doc_links=47`。
- **红线扫描（`tools/redline_scan.sh`）**：`REDLINE PASS`。
- **发布前门禁（`tools/verify_prerelease.sh`，exit `3`）**：`REVIEW（FAIL=0 BLOCKED=0）` —— `187` 个源码文件均含中文注释、`c4_gradle_deps=0`、`c5_unsafe_c=0`、检查 5 关键字命中=`10`（维持既有基线，零新增）、`c5_exported=1`、`allowBackup=false`。
- **许可证**：根目录 `LICENSE` 为 `MITNC-1.0`；零 `androidx.*` 运行时依赖；既有第三方组件保留原始许可证于 `NOTICE`。
- **Release DEX 验收入口审计**：`pc.bridge.action`、`pc.ime.action`、`pc.fusion.action`、`pc.sink.action`、`pc.freeze.action`、`pc.phoneinj`、`pc.clone` 全部 `RELEASE_DEX_QA_ACTION_HITS=0`。
- **APK 与证据 G4 扫描**：`QA_G4_HITS=0 []`、`RELEASE_G4_HITS=0 []`、`EVIDENCE_LEAKS=0 []`（`181` 项 `SHA256SUMS` 校验通过）。
- **宿主 C17 单测（`clang -std=c17 -Wall -Wextra -Werror -Inative/include` + 临时生成 `pc_build_poly.h`）**：**`20/20`** 独立可移植单测全过（`backend_test`、`bridge_test`、`crash_diag_test`、`elf_clone_test`、`elf_map_test`、`fb_test`、`fusion_test`、`gpu_proto_test`、`hw_proto_test`、`ime_test`、`ksu_test`、`lifecycle_test`、`net_cred_test`、`overlay_test`、`phone_inj_test`、`poly_test`、`proc_sanitize_test`、`quirks_test`、`recovery_test`、`zygisk_test`）；其余 6 项依赖 Linux UAPI 头文件或跨模块链接（`binderd_test`、`filter_test`、`meta_test`、`props_test`、`rootwalk_test`、`vpid_test`），已在 CI / Linux 构建或真机回归中覆盖。

---

## 6. 遗留提醒与 `DEV-B` / `DEV-C` 覆盖状态

| 项 | 当前状态 | 说明 |
| :--- | :--- | :--- |
| `DEV-B`（荣耀 Magic7 Pro，`PTP-AN10`，SDK 37，内核 `6.6.118-4k`） | **BLOCKED** | W0 只读基线已记录于 `docs/devices/DEV_B_C_BASELINE.md`；运行时为 4KB（`pagesize.max=16384`），待真机接入后通过 `tools/qa/run_matrix.sh` 补验 Phase 2 ~ Phase 5 运行时验收项 |
| `DEV-C`（OPPO R11，PixelOS 17，SDK 37，内核 `4.19.325`） | **BLOCKED** | W0 只读基线已记录于 `docs/devices/DEV_B_C_BASELINE.md`；Adreno 512 命中 `adreno5xx_legacy_vk_fallback`，待真机接入后补验 GLES 兜底、`SIGSTOP` 冻结与桥接兼容性 |
| 真实厂商 `PhoneInjection` 样本 | **OPEN** | 需真实样本到位后单跟验证，不造假结项 |
| 公开仓 `wts112/phantomcore-public` 同步 | 待授权 | 当前仍停留在上一批已授权脱敏快照，未经 Owner 明确授权不推送 |
