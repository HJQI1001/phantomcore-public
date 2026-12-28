# DEV-C（OPPO R11）W2 兜底链路验证报告

> 状态：**完成**——W2 全部验证项（`AC-01~07`、`AC-207`、`AC-209`、`AC-304`、`pc_shm` 强制回落）均在 DEV-C 实测通过，无 `BLOCKED` 项。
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
| `AC-06` 上屏 | **PASS** | 60.0s 窗口 1790 帧（`seq 1→1800`），`avg 29.83fps`，`min_1s 28`，`max_gap 58.7ms`，`crc_bad=0`，`seq` 严格递增；本机连续运行 209.2s（6221 帧）无崩溃，`t0.png` ≠ `t10.png` |
| `AC-07` 冷启动 | **PASS** | 20/20 轮全 `OK`，各轮 `nonce` 互不相同，启动约 5.3–6.1s（上限 30s） |
| `AC-207` GLES 兜底上屏 60s | **PASS** | `backend=gles`、`software_renderer=false`、`zero_copy=true`、`crc_bad=0`；**丢首 2s 预热后取连续 60s 窗口**（`seq 63→1863`，1782 帧，host 59.94s / guest 60.00s）：`avg 29.73fps`（≥24 ✅）、`min_1s 27`（≥18 ✅）、`max_gap 165.0ms`（≤500ms ✅）、`crc_sampled 60 / crc_bad 0`；测试全程媒体音量 0（静音）（见 §5） |
| `AC-209` 音频 | **PASS** | `720000/720000` 帧，`xrun=0`，`underrun=0`；`STREAM_MUSIC` 音量抬至 20（非静音）时 `audio_flinger` 见活动 Track（Client `21342/10238`、`SRate=48000`、`AUDIO_DEVICE_OUT_SPEAKER`、`Underruns=0`）→ 宿主实际出声（见 §7） |
| `AC-209` 传感器 | **PASS** | accel `total=3211 win=2887 mean_hz=102.91 max_gap=9.95ms overrun=0`；gyro `total=3248 win=2928 mean_hz=102.91 max_gap=9.77ms overrun=0` |
| `AC-209` 触控 | **PASS** | 5 点按（四角+中心）+ 5 滑动：`events=140`（DOWN 10 / MOVE 120 / UP 10）、`fd delta=0`、宿主与 Guest 记录 140/140 逐行一致、映射误差 <1px |
| `AC-304` OverlayFS 双视图 | **PASS** | 自建三层夹具（mod2 > mod1 > upper > base）：常规视图 `pass=25 fail=0`，`umount_uid=2000` 视图 `pass=14 fail=0`（Whiteout、opaque、getdents64 小缓冲分页、`../` 防逃逸、跨层符号链接、copy-up、maps 隔离、无 cloaked FD 泄漏全过；见 §8） |
| `pc_shm` 三级回落 | **PASS** | 正常 `memfd=ok`；强制回落 `mode1=fallback_tmpfile`、`mode2=fallback_unlinked`；`binderd` 侧 FD 实测：mode1 为 `tmp/#NNNNN (deleted)`（O_TMPFILE）、mode2 为 `tmp/.shm-<pid>-<seq> (deleted)`（见 §9） |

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

### 5.1 `AC-207`（GLES 兜底上屏，`pc_gfxdemo --sec 75 --fps 30 --backend gles`，静音）

`evidence/AC-207/`（`frames.csv`、`gpu_backend.json`、`gfxdemo_start.txt`、`t0.png`/`t20.png`/`t40.png`/`t60.png`）：

实测：2026-12-28 22:08–22:10（UTC+8）在 DEV-C 上重跑，`pc_gfxdemo --sec 75`，丢首 2s 预热后取连续 60s 窗口，满足 `PHASE2_ARCH.md` §AC-207「丢首 2 秒后取连续 60 秒」口径。测试期间 `STREAM_MUSIC` 音量 0（静音），无外放。

| 指标 | 实测 | `AC-207` DEV-C 门槛 | 判定 |
| :--- | :--- | :--- | :--- |
| `backend` / `software_renderer` / `zero_copy` | `gles` / `false` / `true` | GLES 兜底、非 CPU 软渲染 | ✅ |
| 运行时长 / `seq` | host 首末样本跨度 74.92s，实测 2224 帧，`seq 1→2251`（含丢帧） | — | — |
| 预热丢弃 | 首 2.0s（`seq 1→62`） | 丢首 2 秒 | ✅ |
| 60s 窗口 | `seq 63→1863`，1782 帧，`host_mono` 跨度 59.94s / `guest_mono` 60.00s | 连续 60 秒 | ✅ |
| `avg_fps` | `29.73`（60 个 1s 桶平均；进程侧 `avg_fps=30.01`、`elapsed_ms=75002.7`） | ≥ 24 | ✅ |
| `min_1s_fps` | `27`（59 个完整 1s 桶） | 任一 1s ≥ 18 | ✅ |
| `max_gap_ms` | `165.0`（`seq 1425→1428` 掉一帧处，`host_mono`） | ≤ 500ms | ✅ |
| `crc_sampled` / `crc_bad` | 窗口内 `60` / `0` | 无花屏（`crc_bad=0`） | ✅ |
| 截图哈希（t0/t20/t40） | `2102c850…` / `eb05f460…` / `a9e7feb2…` 互不相同 | 画面持续推进 | ✅ |

`gpu_backend.json`：`backend=gles`、`software_renderer=false`、`zero_copy=true`、`crc_bad=0`、`pace_clamped_hz=30`、`sink_mode=display`、`last_seq=2251`；其中 `frames_presented=815`、`crc_sampled=28` 为**末个 Surface 实例**的计数（运行中 Surface 重建过，非整段值），整段 2224 帧与逐秒 CRC 以 `frames.csv` 为准。

> 说明：本版按 `evidence/AC-207/` 实际数据重算（上一版 `80d15f3` 误用了 `evidence/AC-207_prev60s/` 那次 66s 运行的数字，已更正）。截图 `t0/t20/t40/t60` 抓取时 Fusion 卡片为前台（Guest 画面在卡片底部条带），仅作「画面持续推进」佐证，无花屏判定以逐秒 CRC（60 采样/0 bad）为准。AC-207 结论 PASS 不变。

### 5.2 `AC-06`（默认 `auto` 选 `gles` 上屏）

`evidence/AC-06/`：60.0s 窗口 1790 帧（`seq 1→1800`）、`avg 29.83fps`、`min_1s 28`、`max_gap 58.7ms`、`crc_sampled 60`、`crc_bad=0`；本机连续运行 209.2s（6221 帧、`seq 1→6261` 严格递增）无崩溃。`t0.png` 与 `t10.png` 哈希不同。

## 6. `AC-07` 冷启动 —— **PASS**

`evidence/AC-07/boot.csv`：20 轮 `force-stop → start → 等就绪 nonce` 全部 `OK`（`ok_rounds=20/20`），各轮 `nonce` 互不相同；每轮耗时 `min 5.307s / avg 5.414s / max 6.077s`（上限 30s）。每轮 `id.txt` 均为 `uid=2000(shell)`，`ps.txt`（Guest `ps -A` 有 `guest_init`/`servicemanager`/`pc_testservice`/`pc_codecd`）与 `sdk.txt`（`34`）正常。

> 备注：`tools/ac/ac07.sh` 的 `run_as` 会合并 stderr，未创建日志时的 `grep: No such file` 会触发假阳性；本地运行使用工作区已补的 `2>/dev/null` 版本（`tools/ac/ac07.sh:16`）完成 20 轮实测。

## 7. `AC-209` 音频 / 传感器 / 触控 —— **PASS**

`evidence/AC-209/`：

- **音频**（`pc_audiotest --sec=15 --rate=48000 --check-fd`）：`frames_written=720000 frames_played=720000 xrun=0 underrun=0 result=PASS`，`fd_check host=109->109(delta=0) guest=4->4(delta=0)`（`audio_test.txt`、`audio_test_audible.txt`、`audio.json`）。
  - **宿主实际出声证据**：`STREAM_MUSIC` 音量 `0→20`（`Muted: false`，`audio_volume_during.txt`）时抓 `dumpsys media.audio_flinger`：输出设备 `AUDIO_DEVICE_OUT_SPEAKER`，活动 Track `Id 61 / Active=yes / Client 21342/10238（io.github.shtouq.phantomcore）/ SRate=48000 / Chn mask 0x00000003 / G db -8.5 / Underruns=0`；`dumpsys audio` 的 Track-6 `(active) uid 10238 io.github.shtouq.phantomcore`（`audio_flinger_audible.txt`）。测试完成后音量已还原为 0。
- **传感器**（`pc_sensortest --sec=30 --check-fd`）：
  - accel：`total=3211 win=2887 mean_hz=102.91 max_gap_ms=9.95 overrun=0 result=PASS`，`fd_check host=110->110(delta=0) guest=4->4(delta=0)`（`sensor_accel.txt`、`accel_guest.csv`）
  - gyro：`total=3248 win=2928 mean_hz=102.91 max_gap_ms=9.77 overrun=0 result=PASS`，`fd_check host=110->110(delta=0) guest=4->4(delta=0)`（`sensor_gyro.txt`、`gyro_guest.csv`）
  - 宿主同期读数 `sensor_host.csv` 与 Guest `gyro_guest.csv` **3248/3248 行逐行一致**（`seq`/`host_ts_ns`/`vx`/`vy`/`vz` 完全相同）；采样率 ~102.9Hz ≥ 50Hz、相邻样本最大间隔 ≤ 10ms、`overrun=0`。
- **触控**（`pc_inputtest --sec=40 --min-events=1 --check-fd`）：5 次点按（画面四角 + 中心）+ 5 次滑动（横/竖/斜向），`events=140`（DOWN 10 / MOVE 120 / UP 10）、`fd_check host=109->109(delta=0) guest=4->4(delta=0)`、`result=PASS`（`input_test.txt`）。
  - 宿主 `touch_host.csv` 与 Guest `input_guest.csv` **140/140 行逐行一致**（`seq`/`action`/`x`/`y`）；
  - 映射精度：注入坐标 `(100,640)` → Guest `(66,127)`，`view=(100.0,56.0)`，屏幕→视窗映射误差 `0.0px`；全量 140 事件在 720×1280 画面空间取整误差 ≤ 0.98px（< 2px 门槛）；
  - `touch_view.json`：`view_left=0 view_top=584 view_w=1080 view_h=564`。

## 8. `AC-304` OverlayFS 双视图 —— **PASS**

在 DEV-C 上自建三层夹具（`files/guest/rootfs/data/local/tmp/ovl_ac304` 基础层 + `files/ovl_test/{upper,mod1,mod2}` 增量/模块层，`files/run/overlay.cfg` 写 `module=…/m2`、`module=…/m1`、`upper=…/upper`），用 `pc_overlay_test` 实测两种 UID 视图（`evidence/AC-304/`）：

- **常规视图**（`--expect-modules=1`，`overlay_normal.txt`）：**`pass=25 fail=0 result=PASS`**
  - 三层覆盖优先级 `mod2 > mod1 > upper > base`（`shared.txt=from_mod2`）、`mod2_only`/`mod1_only`/`upper_only`/`base_only`；
  - Whiteout 与 Opaque：`masked_by_mod1`/`masked_by_upper` 返回 `ENOENT`，`opq_dir/old_base_file.txt` 被 opaque 隐藏、`opq_dir/mod1_opq_file.txt` 可见；
  - `getdents64` 小缓冲（96B）分页无重复/无 whiteout 泄露/无漏项，`lseek(0)` 回退一致；
  - `../` 与跨层符号链接防逃逸：`dirfd_dotdot_stays_guest_root`、`dirfd_dotdot_proc_isolated`、`cross_layer_symlink`、`escape_symlink_contained`；
  - copy-up（`copyup_append_ok`/`copyup_readback`）、`unlink` 经 whiteout 掩盖底层（`unlink_base_via_whiteout`/`unlink_now_enoent`）、`mmap` 常规视图可见、无 cloaked FD 泄漏。
- **`umount_modules=true` 双 UID 视图**（`--expect-modules=0`，`overlay.cfg` 追加 `umount_uid=2000`，`overlay_umount.txt`）：**`pass=14 fail=0 result=PASS`**
  - 模块层文件全部不可见（`mod2_only.txt`/`mod1_only.txt`/`mapped_mod.bin` → `ENOENT`），`shared.txt` 读到 `from_upper`，`masked_by_mod1.txt` 读到 `base_should_be_hidden`（绕过 mod1 whiteout），`opq_dir/old_base_file.txt` 读到 `old_base_in_opq`（绕过 mod1 opaque）；
  - `getdents64` 无重复无 whiteout、不含模块文件；`/proc/self/maps` 无 `ovl_test/mod`、`libphantom_ulx.so`、`libphantom_`、`/zygisk/` 痕迹；无 cloaked FD 泄漏。
- 测完已清理 `overlay.cfg` 与 `ovl_test` 夹具（恢复测试前状态）。

## 9. `pc_shm` 三级回落 —— **PASS**

- 默认路径：`probe.json` 的 `memfd=ok`，`host_caps.shm_backend=0`（`PC_SHM_KIND_MEMFD`）。
- 强制回落（`files/run/test.force_no_memfd`，仅 debuggable 包由 `binderd` / `init` 侧读取；`:gpu_probe` 进程未调 `pc_shm_set_debuggable`，其 `host_caps.shm_backend` 恒为 `0`，故回落以 `probe.json` 的 `memfd` 字段 + `binderd` FD 观测为准，见 `evidence/pc_shm/`）：
  - `mode1`（写 `1`，跳过 memfd，先试 `O_TMPFILE`）：`probe.json` → `memfd=fallback_tmpfile`（`mode1_probe.txt`）；`binderd` 侧 FD 可见 `files/run/tmp/#NNNNN (deleted)`（O_TMPFILE 匿名临时文件，`binderd_fds_mode1_tmpfile.txt`）。
  - `mode2`（写 `unlink`，强制 `O_CREAT|O_EXCL + unlink`）：`probe.json` → `memfd=fallback_unlinked`（`mode2_probe.txt`）；`binderd` 侧 FD 可见 `files/run/tmp/.shm-<pid>-<seq> (deleted)`（`binderd_fds_mode2_unlink.txt`）。
  - 测量方法：`force-stop → 写开关 → am start --ez autostart true → 等 pids.json ready=1 且 init_pid 更新 → 读 probe.json`；测完删除开关并恢复基线 `memfd=ok`（`mode0_restored_probe.txt`）。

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
