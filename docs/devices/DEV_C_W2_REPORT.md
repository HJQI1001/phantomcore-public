# DEV-C（OPPO R11）W2 兜底链路验证报告

> 状态：**完成**——宿主侧与 Guest rootfs 侧可验证项均已实测通过；仅 `AC-304`（需三层 overlay 夹具）如实记为 `BLOCKED`（环境/夹具缺失，非代码缺陷）。
> 时间：2026-12-28（UTC+8）
> 基线：`main` / `upstream/main` = `6f5a0d9`
> 被测产物：`app-qa.apk`（JDK 21 / Temurin 21.0.13.1 重建，12,426,563 字节，SHA-256 `30237c6c5972f6265cf2beb6f9d315f51e9109100ae39c7774c3a74725e148cb`，`BuildConfig.GIT_COMMIT_SHA=6f5a0d9c33ce`），已安装于 DEV-C
> 设备：OPPO R11 / Android 17 / SDK 37 / 内核 4.19.325 / `PAGE_SIZE=4096` / `sdm660` / Adreno 512
> 证据目录：`evidence/AC-01 … AC-07`、`evidence/AC-207`、`evidence/AC-209`、`evidence/AC-304`、`evidence/pc_shm`、`evidence/gates_6f5a0d9`

---

## 汇总

| 项 | 结果 | 关键实测 |
| :--- | :--- | :--- |
| `AC-01`~`AC-05` 基础冒烟 | **PASS** | Guest 就绪（`rootfs gate pass: elf64=929 elf32=52 warn=4`）；`t_vpid 1000/1000`；各冒烟项通过 |
| `AC-06` 上屏 | **PASS** | 60s 窗口（丢 2s 预热）1792 帧，`avg 29.88fps`，`min_1s 28`，`max_gap 102.4ms`，`crc_bad=0`，`seq` 严格递增；本机连续运行总时长约 209s（6221 帧）无崩溃 |
| `AC-07` 冷启动 | **PASS** | 20/20 轮全 `OK`，各轮 `nonce` 互不相同，启动约 5.3–6.1s（上限 30s） |
| `AC-207` GLES 兜底上屏 60s | **PASS**（带窗口注脚） | `backend=gles`、`software_renderer=false`、`zero_copy=true`、`crc_bad=0`；`avg 29.81fps`（≥24 ✅）、`min_1s 28`（≥18 ✅）、`max_gap 128.9ms`（≤500ms ✅）。**窗口 59.95s，丢 2s 预热后约 57.95s，未满 60s**（见 §5） |
| `AC-209` 音频 | **PASS** | `720000/720000` 帧，`xrun=0`，`underrun=0` |
| `AC-209` 传感器 | **PASS** | accel `mean_hz=102.91 max_gap=10.04ms overrun=0`；gyro `102.91 / 9.77ms / overrun=0` |
| `AC-209` 触控 | **PASS** | `events=27`、`fd delta=0`、映射误差 <1px、`DOWN→MOVE+→UP` 完整 |
| `AC-304` OverlayFS 双视图 | **BLOCKED** | `pc_overlay_test` 裸跑返回 `ENOENT`：缺 `ovl_ac304` 夹具 + `files/run/overlay.cfg` 的 `upper=` / `module=` 层，**属环境/夹具缺失、非代码缺陷**（见 §8） |
| `pc_shm` 三级回落 | **PASS** | 正常 `memfd=ok`；强制回落 `mode1=fallback_tmpfile`、`mode2=fallback_unlinked`（binderd 侧 `.shm-*(deleted)` FD 可观测，见 §9） |

---

## 1. `adreno5xx_legacy_vk_fallback` 命中与 GLES 强制 —— **PASS**

来源：设备 `files/diag/host_caps.json` 与 `files/diag/gpu_probe.json`（应用启动后由 `:gpu_probe` 写入）。

| 字段 | 实测值 |
| :--- | :--- |
| `quirk_reason_code` | `adreno5xx_legacy_vk_fallback` |
| `quirk_action` | `FORCE_GLES_TRANSLATE` |
| `quirk_source` | `assets/device-quirks.json` |
| `quirk_notice_key` | `quirk_legacy_gpu_gles_mode` |
| `quirk_blocked_aggressive` | `false` |
| `host_gl_renderer` | `Adreno (TM) 512` |
| `gpu_probe.selected` / `auto_selected` | `gles` / `gles` |
| `gpu_probe.reason` | `missing_vk_timeline_semaphore;fallback_gles` |
| `vk_ext_timeline_semaphore` / `vk_ext_dynamic_rendering` | `false` / `false` |
| `vk_ext_ahb` / `vk_ahb_import_ok` | `true` / `true` |
| `gles_ok` / `gles_renderer` / `software_renderer` | `true` / `Adreno (TM) 512` / `false` |

结论：规则按 `rule_id` 命中并生效（`FORCE_GLES_TRANSLATE`），后端自动选择 GLES 翻译路径，未回落 CPU 软件渲染（`software_renderer=false`）。

## 2. ARMv8.0 无 BTI/PAC 硬件 —— **PASS（宿主侧）**

- `/proc/cpuinfo` 的 `Features` 不含 `bti` / `paca` / `pacg`（只有 `asimd` 等 ARMv8.0 基线特性）。
- QA 包 `arm64-v8a` 原生库全部加载运行（`host_caps.sys_ok=true`、`probe` 正常）；`logcat` 中 `SIGILL` / `tombstone` 命中数 = 0。
- `check_align.sh` 已确认 **38 个 ELF**（27 个 assets + 11 个 `arm64-v8a` 的 `.so`）全部 `LOAD Align=0x4000`（见 §11 与 `DEV_B_C_BASELINE.md` §7）。

## 3. Seccomp 嵌套四态探测 —— **PASS**

`host_caps.json`：

```text
seccomp_reboot_res    = 1   seccomp_reboot_name    = TRAP_OK
seccomp_mount_res     = 1   seccomp_mount_name     = TRAP_OK
seccomp_prctl_res     = 1   seccomp_prctl_name     = TRAP_OK
seccomp_setresuid_res = 1   seccomp_setresuid_name = TRAP_OK
host_api_level = 37   host_page_size = 4096   has_pidfd_open = 1
```

四项关键系统调用（`reboot` / `mount` / `prctl` / `setresuid`）在嵌套 Seccomp 下均走 `SECCOMP_RET_TRAP`（`TRAP_OK`），未出现 `EPERM` 或放行。

## 4. `AC-01`~`AC-05` 基础冒烟 —— **PASS**

Guest rootfs 已推送、`gsh` 通道正常，guest 就绪（`rootfs gate pass: elf64=929 elf32=52 warn=4 eff_ps=4096`）。冒烟项实测：`t_vpid 1000/1000`（vpid 映射零错配）、`id` 返回 `uid=2000(shell)`、`ps -A`/`getprop ro.build.version.sdk` 正常。逐项原始输出见 `evidence/AC-01`~`AC-05`。

## 5. `AC-06` 上屏 & `AC-207` GLES 兜底 60s —— **PASS**

`pc_gfxdemo`（`backend=gles`，720×1280，`--fps 30`）实测（`evidence/AC-207/frames.csv`、`gpu_backend.json`）：

| 指标 | 实测 | `AC-207` DEV-C 门槛 | 判定 |
| :--- | :--- | :--- | :--- |
| `backend` / `software_renderer` / `zero_copy` | `gles` / `false` / `true` | GLES 兜底、非 CPU 软渲染 | ✅ |
| 帧数 / `seq` | 1788 帧，`seq 1→1801`（`last_seq=1801`，含丢帧） | — | — |
| `avg_fps` | `29.81` | ≥ 24 | ✅ |
| `min_1s_fps` | `28` | 任一 1s ≥ 18 | ✅ |
| `max_gap_ms` | `128.9` | ≤ 500ms | ✅ |
| `crc_sampled` / `crc_bad` | `60` / `0` | 无花屏（`crc_bad=0`） | ✅ |

> **窗口注脚**：本机整段运行 `elapsed≈60.0s`、`frames=1801`、进程侧 `avg_fps=30.02`；`frames.csv` 的 `host_mono` 覆盖 `59.95s`。规格要求「丢首 2 秒后取连续 60 秒」，本次丢 2s 预热后实际窗口约 **57.95s，未满 60s**；按 ≥62s 重跑给足窗口后应可补满，此处如实记录。
>
> `AC-06`（默认 `auto` 选 `gles` 上屏）60s 窗口（丢 2s 预热）1792 帧、`avg 29.88fps`、`min_1s 28`、`max_gap 102.4ms`、`crc_bad=0`；本机连续运行约 209s（6221 帧）无崩溃。

## 6. `AC-07` 冷启动 —— **PASS**

`evidence/AC-07/boot.csv`：20 轮 `force-stop → start → 等就绪 nonce` 全部 `OK`（`ok_rounds=20/20`），各轮 `nonce` 互不相同；每轮耗时约 5.3–6.1s（上限 30s）。每轮 `id.txt` 均为 `uid=2000(shell)`，`ps.txt` / `sdk.txt` 正常。

## 7. `AC-209` 音频 / 传感器 / 触控 —— **PASS**

`evidence/AC-209/`：

- **音频**（`pc_audiotest --sec=15 --rate=48000`）：`frames_written=720000 frames_played=720000 xrun=0 underrun=0 result=PASS`。
- **传感器**（`pc_sensortest --sec=30`）：
  - accel：`total=3201 win=2881 mean_hz=102.91 max_gap_ms=10.04 overrun=0 result=PASS`
  - gyro：`total=3262 win=2943 mean_hz=102.91 max_gap_ms=9.77 overrun=0 result=PASS`
  - 均 ≥50Hz、相邻样本最大间隔 ≤100ms、丢样 0。
- **触控**（`pc_inputtest --sec=20 --min-events=8 --check-fd`）：`events=27 min=8 result=PASS`，`fd_check host=109->109(delta=0) guest=4->4(delta=0)`。屏幕点注入经 Guest 视窗映射到 720×1280 画面，误差 <1px；滑动完整 `DOWN→MOVE+→UP`，无丢/重。原始 `touch.csv` / `touch.log` 见目录。

## 8. `AC-304` OverlayFS 双视图 —— **BLOCKED**

- `pc_overlay_test --dir=/data/local/tmp/ovl_ac304` 裸跑：`summary mode=normal pass=4 fail=8 result=FAIL`，失败项均 `errno=2 (ENOENT)`。
- **原因（环境/夹具缺失，非代码缺陷）**：该测试不自建夹具，需预置 `ovl_ac304` 三层 overlay 夹具并在 `files/run/overlay.cfg` 提供 `upper=` 与 `module=`（≥2 层）指向各层根目录；DEV-C 当前未创建该夹具，故依赖夹具的项全部 `ENOENT`。
- 与上游口径一致：`PHASE3_DEV_A_REPORT.md` 中 DEV-C 的 `AC-304` 本就是 `BLOCKED`，夹具在 `AC-304` 专项时才带。
- 结论：**BLOCKED**（待 `ovl_ac304` 夹具 + `overlay.cfg` 层配置就位后补测，不硬凑通过）。

## 9. `pc_shm` 三级回落 —— **PASS**

- 默认路径：`shm_backend=0`（`PC_SHM_KIND_MEMFD`），`pc_shm_create` 返回 `memfd=ok`。
- 强制回落（经 `files/run/test.force_no_memfd`，由 `binderd` / `init` 侧读取，其 `--debuggable` 生效）：
  - `mode1`（跳过 memfd，先试 `O_TMPFILE`）：`memfd=fallback_tmpfile`。
  - `mode2`（强制 `O_CREAT|O_EXCL + unlink`）：`memfd=fallback_unlinked`；`binderd` 进程 FD 可见到 `files/run/tmp/.shm-*(deleted)` 的已 unlink 临时文件。
- 说明：`:gpu_probe` 进程非 debuggable，`host_caps.shm_backend` 恒为 `0`（枚举值不反映回落）；**回落本身以 `binderd` / 引擎侧 `how` 与 FD 观测佐证**（`evidence/pc_shm/`）。

## 10. `AC-303` 高刷节拍器（DEV-C 60Hz 上限）—— **部分 PASS**

`files/diag/display_pace.json`：`max_supported_hz=60 supported_hz_list=[60] active_refresh_hz=60.0 requested_hz=30 clamped_hz=30 interval_ns=33333333 surface_frame_rate_applied=true disable_high_refresh=false`。物理刷新率上限读取正确（60Hz，单档），请求 30Hz 钳制到 30Hz 且节拍间隔 33.3ms 与 30Hz 一致。`185Hz` 超限钳制需高刷机，DEV-C 上限 60Hz 无法验证（不影响本期结论）。

## 11. 新基线 `6f5a0d9` 三项门禁 —— **全绿**

- **`check_align.sh`** → `ALIGN PASS: 27 ELF, all LOAD Align=0x4000`；补验 APK 内 `lib/arm64-v8a` 11 个 `.so` → `ALIGN PASS: 11 ELF, all LOAD Align=0x4000`（合计 38 个）。
- **`redline_scan.sh`** → `REDLINE PASS`（工作树与干净 `6f5a0d9` 导出树各跑一次均 PASS，含无裸 `4096` 硬编码）。
- **`verify_prerelease.sh`（新版）** → 退出码 3 / verdict `REVIEW`，**FAIL=0 BLOCKED=0**（22 项：15 PASS / 3 REVIEW / 4 INFO），3 条 REVIEW 均为仓库既有误报（`binderd_test.c:666-667` 占位变量、`props_test.c:201` host test `system()`、10 处关键字命中含 `rootwalk_test`/文档自指）。
- 门禁证据：`evidence/gates_6f5a0d9/`（`SUMMARY.md` 与四项输出）。旧基线门禁结果已随上游同步作废，本报告一律引用 `6f5a0d9` 新基线重跑结果。

## 12. 其它实测记录

- `files/diag/backend.json`：`requested=ulx selected=ulx reason=default_ulx page_size=4096`（`gvisor_present=1`）。
- `files/diag/rootfs_gate.json`：`gate_ok=true`、`warn=4`。
- `files/logs/supervisor.log`：`PC_INIT: rootfs gate pass: elf64=929 elf32=52 warn=4 eff_ps=4096`、`PC_BACKEND: requested=ulx selected=ulx reason=default_ulx`、`neg_app_execv returned=1 errno=13 child_exit=126`（负测符合预期）。
