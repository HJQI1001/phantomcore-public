# [DEV-B][16KB] 16KB 运行时验收口径待确认：DEV-B 实测 4KB 运行时、设备声明 16KB-capable

> **草稿元信息（粘贴到 GitHub 时不要带上本节）**
> - 用途：向维护者 A 确认 DEV-B 的 16KB 验收口径，仅作 Issue 草稿交设备所有者审阅，不代发。
> - 建议标签：`device/DEV-B`、`16KB`、`question`
> - 脱敏自查：无设备序列号、无 IP/配对地址、无本机绝对路径、无账号信息、无 Root 依赖。
> - 依据：`docs/devices/DEV_B_C_BASELINE.md` §0「重要偏差」/ §5「DEV-B 只读基线」（W0 只读基线，2026-12-27）。

---

## 摘要

- 本项目 W1 里程碑（`M2-1`，16KB 页全量适配）要求 DEV-B 以 **16KB 页**运行，并以 `AT_PAGESZ == 16384` 作为运行时门禁。
- W0 只读实测显示：DEV-B（荣耀 Magic7 Pro，`PTP-AN10`）当前 **`getconf PAGE_SIZE = 4096`**，启动参数 `ro.boot.hardware.cpu.pagesize = 4096`，内核版本带 `-4k` 后缀；但 `ro.product.cpu.pagesize.max = 16384`，属 **16KB-capable**（具备 16KB 能力、当前按 4KB 运行）。
- 因此 `AT_PAGESZ == 16384` 在 DEV-B 当前状态下无法成立。请维护者裁定 W1 采用以下哪种验收口径：**A 仅构建期 0x4000 对齐 + 动态页大小代码审查**、**B 走 16KB-capable 启动路径 / 其他 16KB 真机实测**、**C 暂缓 16KB 运行时验收**。

## 实测证据（只读采集，已脱敏）

设备：荣耀 Magic7 Pro（`PTP-AN10`），MagicOS `11.0.0.110`，Android 17 / SDK 37。

数据来源：`docs/devices/DEV_B_C_BASELINE.md` §0「重要偏差」与 §5「DEV-B 只读基线」（W0 只读采集，2026-12-27；采集输出已剔除设备序列号）。

| 检查项 | 命令 | 实测结果 | 说明 |
| :--- | :--- | :--- | :--- |
| 运行时页大小 | `adb shell getconf PAGE_SIZE` | `4096` | 当前系统按 4KB 页运行 |
| 启动配置页大小 | `adb shell getprop ro.boot.hardware.cpu.pagesize` | `4096` | 本次启动为 4KB 页配置 |
| 内核版本 | `adb shell uname -r` | `6.6.118-android15-8-g554929766a0d-abogki544555896-4k` | `-4k` 后缀与 4KB 内核一致 |
| 最大页大小能力 | `adb shell getprop ro.product.cpu.pagesize.max` | `16384` | 设备声明支持 16KB 页能力（16KB-capable） |
| bionic 页大小宏 | `adb shell getprop ro.product.build.no_bionic_page_size_macro` | `true` | 构建不依赖固定页大小宏，支持运行时取页大小 |

补充说明：

- 本轮仅执行只读 `getprop` / `getconf` / `uname` 等命令；**未安装 APK、未修改设置、未重启设备、未尝试切换 16KB 启动模式**。
- 切换 16KB 启动模式属于非只读操作，需设备所有者明确同意后才能评估。
- 同时确认 DEV-B 为 `arm64-v8a`，Android 17 / SDK 37，Adreno 830，Vulkan 1.3.0（详见 `docs/devices/DEV_B_C_BASELINE.md` §5）。

## 影响

1. **W1 / `M2-1` 的 `AT_PAGESZ == 16384` 动态校验无法在 DEV-B 当前状态执行**；`AC-203`（16KB 运行时主链路）与 `AC-204`（16KB 稳定性）在 DEV-B 上只能记 `BLOCKED`，不能以 4KB 运行结果代替。
2. 宿主侧可交付内容不受影响，可在构建机 / DEV-C 完成：
   - `tools/prepare_image.sh --profile=16k`（Android 15+ 16KB ARM64 GSI 第二 rootfs 档）；
   - `tools/check_align.sh` 全部自编 ELF `LOAD Align == 0x4000`；
   - 动态页大小代码审查：所有 `mmap` / `munmap` / `mprotect` / 共享内存 / ELF 段映射路径使用 `sysconf(_SC_PAGESIZE)` 或 `AT_PAGESZ`，不写死 `4096` / `0x1000` / `PAGE_SIZE`。
3. DEV-B 的 4KB 运行时仍可用于 Android 17 / Adreno 830 / Vulkan 1.3 / 高刷等其他适配项的实测，但**不能作为 16KB 运行时验收证据**。

## 候选验收口径（请维护者裁定）

### 方案 A：仅构建期 16KB 口径（构建期 0x4000 对齐 + 动态页大小代码审查）

- **验收内容**：以 `check_align.sh` 全部自编 ELF `LOAD Align == 0x4000`、`redline_scan.sh` 无裸 `4096` 类硬编码、以及动态页大小代码审查作为 W1 的 16KB 交付门槛。
- **DEV-B 处理**：`AC-203` / `AC-204` 及所有 16KB 运行时项目如实标 `BLOCKED`，不计入 W1 完成，也不用 4KB 结果替代。
- **优点**：不阻塞 W1 其余交付，不虚报 16KB 运行时通过。
- **局限**：16KB 运行时的真实行为风险留待后续 16KB 环境暴露。

### 方案 B：走 16KB-capable 启动路径 / 其他 16KB 真机实测

- **验收内容**：若 MagicOS 11 提供官方「Boot with 16KB page size」开发者选项或等效的 16KB 启动模式，经设备所有者同意后切换到 16KB 模式启动，再执行 `AC-203` / `AC-204` 全量验收（`getconf PAGE_SIZE == 16384`、`AT_PAGESZ == 16384`、动态 / 静态 ELF 各 100 次加载、`#!` 递归、`service list` 无 abort、`guest_init` 为 PID 1、冷启动 20 次、30 分钟稳定性）。
- **替代路径**：若该机型不提供 16KB 启动模式，改用其他可用的 16KB 真机执行同一套验收；官方 16KB 模拟器仅作开发辅助证据，不作为真机签收依据。
- **优点**：唯一能真正验证 16KB 运行时行为的口径。
- **前提 / 风险**：需要设备所有者同意重启或切换启动模式；若硬件 / OEM 不支持，可能无法执行。

### 方案 C：暂缓 16KB 运行时验收

- **验收内容**：本阶段 W1 只交付宿主侧构建期内容；`AC-203` / `AC-204` 及所有 16KB 运行时验收整体标 `BLOCKED` / 延后至 Phase 5（CI 构建 16KB AOSP 镜像）或后续取得 16KB 设备时再补。
- **优点**：口径最简单，不冒设备风险。
- **代价**：16KB 适配的运行时风险在本阶段完全未覆盖，后续返工成本可能较高。

## 请维护者裁定

> 本 Issue 仅请求确认验收口径，不涉及代码变更；口径确认后再按约定提交实现 PR。

1. 选择 **A / B / C** 中的哪一个作为 W1 的 16KB 验收口径？
2. 若选 **A**：是否确认 `check_align.sh` + `redline_scan.sh` + 动态页大小代码审查可作为 W1 的 16KB 交付门槛，且 `AC-203` / `AC-204` 如实标 `BLOCKED`？
3. 若选 **B**：接受哪些 16KB 环境作为验收证据（本机 16KB 启动模式 / 其他 16KB 真机 / 官方 16KB 模拟器是否仅作辅助）？如需本机 16KB 启动，是否提供对应操作步骤或镜像？
4. 若选 **C**：16KB 运行时验收挂到哪个阶段，W1 是否按仅宿主侧内容验收？

我方倾向：先按 **A** 完成 W1 可交付部分并把 16KB 运行时门禁保持 `BLOCKED`；如维护者可提供 16KB 启动路径或 16KB 真机，再按 **B** 补做运行时验收；**C** 作为最后选项。请裁定。

## 参考

- Android Developers — [Support 16 KB page sizes](https://developer.android.com/guide/practices/page-sizes)（Android 15 起支持 16KB 页设备；可在部分设备的开发者选项中开启「Boot with 16KB page size」；模拟器 16KB 系统镜像可作测试环境）
- 本仓库 `docs/PHASE2_PRD.md`：`AC-203`（16KB 运行时主链路）、`AC-204`（16KB 稳定性）
- 本仓库 `docs/devices/DEV_B_C_BASELINE.md` §0 / §5（DEV-B W0 只读基线）

---

*本 Issue 所附数据均为脱敏只读采集，不含设备序列号、IP 地址、本机路径或账号信息。*
