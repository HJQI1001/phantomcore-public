# DEV-C（OPPO R11）W2 兜底链路验证报告（进行中）

> 状态：**部分完成**——宿主侧可验证项已实测；需 Guest rootfs 的项如实记为 `BLOCKED`
> 时间：2026-12-27（UTC+8）
> 被测产物：`app-qa.apk`（SHA-256 `6422639c87e7822fe2fe36c3bb82f854623fda7118bb44d15abb2f1846d46985`），已安装于 DEV-C
> 设备：OPPO R11 / Android 17 / SDK 37 / 内核 4.19.325 / `PAGE_SIZE=4096` / `sdm660` / Adreno 512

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
- QA 包 7 个 `arm64-v8a` 原生库全部加载运行（`host_caps.sys_ok=true`、`probe` 正常）；`logcat` 中 `SIGILL` / `tombstone` 命中数 = 0。
- `check_align.sh` 已确认 22 个 ELF 全部 `LOAD Align=0x4000`（见 `DEV_B_C_BASELINE.md` §7）。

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

## 4. `pc_shm` 三级回落 —— **部分（正常路径 PASS，强制回落未验）**

- 默认路径：`host_caps.shm_backend = 0`（`PC_SHM_KIND_MEMFD`），即 `memfd_create` 可用。
- 强制回落测试：向 `files/diag/test.force_no_memfd` 写入 `1`（跳过 memfd）与 `unlink`（强制 unlink 回落）后重启应用，`shm_backend` 仍为 `0`——原因是 `:gpu_probe` 进程未调用 `pc_shm_set_debuggable()`，该开关在 `:gpu_probe` 的 `host_caps` 探测里不生效（实际开关由 `binderd` / `init` 的 `files/run/test.force_no_memfd` 读取）。
- 结论：`O_TMPFILE` 与 `O_CREAT|O_EXCL + unlink` 两级回落**未在 DEV-C 实测**，记为 `BLOCKED`（需用 `files/run/test.force_no_memfd` 走 `binderd` 路径，或补一个可观测的回落记录点后再测）。

## 5. `AC-303` 高刷节拍器（DEV-C 60Hz 上限） —— **部分 PASS**

`files/diag/display_pace.json`：

```text
max_supported_hz = 60   supported_hz_list = [60]   active_refresh_hz = 60.0
requested_hz = 30   clamped_hz = 30   interval_ns = 33333333
surface_frame_rate_applied = true   disable_high_refresh = false
```

物理刷新率上限读取正确（60Hz，单档），请求 30Hz 时钳制到 30Hz 且节拍间隔 33.3ms 与 30Hz 一致。**`185Hz` 超限钳制与 60s 帧率/`crc_bad` 统计未测**（需 Guest rootfs 跑 `pc_gfxdemo`）。

## 6. 依赖 Guest rootfs 的项 —— **BLOCKED**

设备 `files/guest/rootfs/` 下只有 `data` 目录，未推送 rootfs 镜像；工作区 `image-work/` 只有 `gsi.zip`（208.9 MB），尚未用 `tools/prepare_image.sh` 产出 `rootfs.tar.zst`。因此以下项未执行：

| 项 | 状态 | 说明 |
| :--- | :--- | :--- |
| `AC-01` ~ `AC-07` 基础冒烟 | **BLOCKED** | 需 Guest rootfs 与 `gsh` 通道 |
| `AC-207` GLES 兜底上屏 60s | **BLOCKED** | 需 `pc_gfxdemo`（`gpu_slot_stats.json` 当前 `frames_rendered=0`） |
| `AC-209` 音频 / 传感器 / 触控 | **BLOCKED** | 需 `pc_audiotest` / `pc_sensortest` / `pc_inputtest` |
| `AC-304` OverlayFS 双视图 | **BLOCKED** | 需 `pc_overlay_test` |

> 下一步：在 WSL（Ubuntu 24.04）中运行 `tools/prepare_image.sh` 产出 rootfs，再用 `tools/push_image.sh` 推到 OPPO 后补跑上述项。

## 7. 其它实测记录

- `files/diag/backend.json`：`requested=ulx selected=ulx reason=default_ulx host_page_size=4096 gvisor_bin_present=false`（本包未含 gVisor 库）。
- `files/diag/rootfs_gate.json`：`total_elf64=15 ok=15 warn=0 required_fail=0 pagesize_agnostic=0 gate_ok=true`。
- `files/logs/supervisor.log`：`PC_INIT: rootfs gate pass: elf64=15 elf32=0 warn=0 eff_ps=4096`、`PC_BACKEND: requested=ulx selected=ulx reason=default_ulx`、`neg_app_execv returned=1 errno=13 child_exit=126`（负测符合预期）。
