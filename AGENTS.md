# AGENTS.md — PhantomCore

本文件是编程 Agent 进入本仓库的入口。

## 必读顺序

1. **先读主控 Skill**：[skills/android-userspace-vm-architect/SKILL.md](skills/android-userspace-vm-architect/SKILL.md)（硬件矩阵、免 Root 红线、分层架构与编码规则）。
2. **按需加载深度手册**：仅读取当前子系统对应的 `skills/android-userspace-vm-architect/references/01_*.md` ~ `09_*.md`，避免一次性塞满上下文。
3. **确认当前阶段范围与基准**：读 [docs/PHASE5_PRD.md](docs/PHASE5_PRD.md)、[docs/PHASE5_ARCH.md](docs/PHASE5_ARCH.md) 及双机基线 [docs/devices/DEV_B_C_BASELINE.md](docs/devices/DEV_B_C_BASELINE.md)。

## 当前阶段：Phase 5（`M5-3` 收口中）

- `main` 保留 Phase 1 签收基线 `de3f8b00be219dc915cdd0240270862d340de520`；全部开发 PR 指向 **`dev`**，审阅通过后再合入，禁止自合并。
- Phase 1 ~ Phase 4 已在 **`DEV-A`**（iQOO Z6 / Android 14 / 4KB 页）闭环收口（见 [docs/PHASE4_DEV_A_REPORT.md](docs/PHASE4_DEV_A_REPORT.md)）。
- Phase 5 已合入 `dev`（`95154b8dccc9b15e428022d92f888ec37ec717d9`，PR #49）：
  - `M5-0`：`/proc` 与 `uname()` 净化、`SO_PEERCRED` 凭据翻译、`NETLINK_ROUTE` 规范化与禁绑 `5037/5555`（保留宿主真实 VPN `tun0`）；
  - `M5-1`：编译期多态化（`tools/gen_poly_header.py` → `pc_build_poly.h` 与同源 `BuildConfig`；磁盘持久化魔数保持冻结）；
  - `M5-2`：免费 GitHub Actions `16KB` GSI 流水线（`.github/workflows/build-rootfs-16k.yml`）、默认 `pc.gvisor=false`（`39` ELF，零宿主 `ptrace`）、`:gpu_slot` `120Hz` 零丢帧优化与 `QaActionHook.kt` 弃用清理。
- 当前推进 `M5-3a`（`profiles/mem_tier/`、`profiles/gpu_quirks/`、`recipes/`、`tools/validate_profiles.py`、`tools/qa/run_matrix.sh` 与文档同步），下一步 `M5-3b`（`DEV-A` 全量防退化闭环报告）。
- **`DEV-B`（荣耀 Magic7 Pro）与 `DEV-C`（OPPO R11）** 运行时验收项在未真机实测前一律诚实标为 **`BLOCKED`**，严禁以模拟器或 4KB 结果替代。
- **永久排除**：完整 `system_server`/`zygote64`/AOSP Launcher、商业私有后台、放宽安全边界（如明文 HTTP/根路径 FileProvider/恒 true HostnameVerifier）、隐藏宿主真实 VPN `tun0`。

## 硬约束（G1–G8 摘要）

- 不依赖宿主 Root、KVM / Gunyah、`mount()`、Linux 命名空间、`.ko` / KPM、`io_uring`、`SECCOMP_RET_USER_NOTIF`、`execmod` 或自研代码新增 `ptrace(`。
- 不硬编码 `4096` / `0x1000` / `PAGE_SIZE`，运行时统一 `sysconf(_SC_PAGESIZE)`；全部自研 ELF `LOAD Align == 0x4000`；新增 IPC 结构体自然对齐 + `_Static_assert`（禁用 `packed`）。
- 零新增 Gradle 运行时依赖（`c4_gradle_deps=0`）；严格遵循根目录 [LICENSE](LICENSE)（`MITNC-1.0`）与 [NOTICE](NOTICE)。
- 所有 `.c`/`.h`/`.kt`/`.S`/`.java` 文件必须含中文注释；提交消息带 `Agent-Role:` 与 `Task-ID:` trailer。
- **仓库与泄密红线**：严禁访问 `wts112/phantomcore-vault`；未经 Owner 明确授权不推送 `wts112/phantomcore-public`；严禁在源码、文档、APK、CI 产物或证据包写入本机绝对路径、设备序列号、密钥或凭据。

## 常用门禁与验收命令

```bash
export JAVA_HOME=/path/to/jdk21
export ANDROID_HOME=/path/to/android-sdk
python3 tools/validate_profiles.py --check-docs --self-test
bash tools/check_align.sh app/build/outputs/apk/qa/app-qa.apk
bash tools/redline_scan.sh
bash tools/verify_prerelease.sh
bash tools/qa/run_matrix.sh --device-tag DEV-A --mode quick --out ~/phantomcore-qa/matrix_dev_a
```
