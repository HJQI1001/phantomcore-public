# PhantomCore Phase 1（Seed MVP）收尾与交接文档

| 项 | 内容 |
| :--- | :--- |
| 编写 | 文档 shtouq，2026-12-26（UTC+8） |
| 交付基线 | `main` `91e844ac2a58cb6473cd33a9e962f6cc4174e287`（PR #2 合入） |
| 上游输入 | 项目经理 shtouq 的终验签收通知；独立验收证据目录（主人 Mac） |
| 核验标记 | **【实测】** = 本次在 box 或 GitHub 或主人 Mac 上直接读取核对；**【上游】** = 仅来自项目经理通知，本次未能独立核对 |

---

## 1. 交付基线总表

| 项 | 值 | 核验方式 |
| :--- | :--- | :--- |
| 仓库 | `https://github.com/wts112/PhantomCore`，`private=true`，`visibility=private`，默认分支 `main` | 【实测】GitHub API |
| PR #2 | `release(phase1): merge Phase 1 Seed MVP (dev -> main)`；`state=closed`，`merged=true`；head `dev` `1e76e522`，base `main` `30b89d84`；3 个 commit，125 个变更文件 | 【实测】GitHub API |
| PR #2 合入时间 | `2026-12-26T04:54:25Z` = 2026-12-26 12:54:25（UTC+8） | 【实测】GitHub API |
| PR #2 merge commit | `91e844ac2a58cb6473cd33a9e962f6cc4174e287` | 【实测】GitHub API |
| `main` HEAD | `91e844ac2a58cb6473cd33a9e962f6cc4174e287`，父提交 `30b89d84` 与 `1e76e522` | 【实测】GitHub API，与上游一致 |
| `dev` HEAD | `1e76e52227d26b2fc2c5ab065bad1a9ba15a2d23`（`fix(phase1): polish t_exec, gsh lookup, jni_gfx bounds, and hardening`） | 【实测】GitHub API，与上游一致 |
| 受控文件数 | `dev` 138，`main` 138；两边 blob 逐个相同 | 【实测】GitHub tree，与上游一致 |
| 远端 `main` 的 README | 与修改前本地 `README.md` 完全一致，SHA-256 `978dd3acbc27b4263871cb082a8d85eaf617eb0fee9dd9c313bbdd54e39d34be`，内容仍写「立项阶段，代码尚未开始」 | 【实测】 |
| QA APK（box） | `<repo-root>/app/build/outputs/apk/qa/app-qa.apk`，5,730,288 字节，SHA-256 `232831996268e429940c39c517e2ca780703fa4b200015c01affce0d4fe15e75`，修改时间 2026-12-26 11:38:21（UTC+8） | 【实测】与上游一致 |
| QA APK（主人 Mac） | `~/phantomcore-dev/app-qa.apk`，5,730,288 字节，SHA-256 同上 | 【实测】读取主人 Mac，与上游一致 |
| APK 对齐 | 13 个自研 ELF 全部 `LOAD Align == 0x4000`：`lib/arm64-v8a/` 下 `libphantom_binderd.so`、`libphantom_init.so`、`libphantom_jni.so`、`libphantom_ulx.so`；`assets/` 下 `guest_init`、`pc_bindertest`、`pc_gfxdemo`、`pc_soak`、`pc_testservice`、`t_exec`、`t_exec_static`、`t_syscall`、`t_vpid` | 【实测】`tools/check_align.sh` 输出 `ALIGN PASS: 13 ELF, all LOAD Align=0x4000` |
| 基准真机 | iQOO Z6：`V2220A` / `PD2220` / `SM7325`，Android 14 / SDK 34，内核 `5.4.281-qgki-gbfef221370b4`，`PAGE_SIZE=4096` | 【实测】读取主人 Mac 证据 `meta.txt` |
| R3 真机已安装 APK | `installed_apk_sha256=232831996268e429940c39c517e2ca780703fa4b200015c01affce0d4fe15e75`，证据记录的仓库 `git_HEAD=1e76e522...` | 【实测】R3 `AC-07/meta.txt` |
| R1 真机已安装 APK | `deca8158067fcf39b3f16e0ccafb4630c93e13644269083a6f9bceb79a10185b`，`git_HEAD=762586909f25bc6088d287e370d4c7c15c1bffda`（早于终验包） | 【实测】R1 `AC-01/meta.txt` |
| 证据目录 R1 | `~/phantomcore-qa/evidence_20261226/` | 【实测】目录存在 |
| 证据目录 R2 | `~/phantomcore-qa/evidence_20261226_r2/` | 【实测】目录存在 |
| 证据目录 R3 | `~/phantomcore-qa/evidence_20261226_r3/` | 【实测】目录存在，但只有 AC-02、AC-03、AC-04、AC-06、AC-07、AC-08、PRERELEASE，**没有 AC-01、AC-05、PPK_PATH_B** |
| rootfs | `~/image-work/rootfs.tar.zst` 与 `~/phantomcore-dev/rootfs.tar.zst`，SHA-256 均为 `6fefa86b61af34f1242cf4a5916a77fe3fc3a2b002c2141a7159ba22b4eb936a`；清单 1706 行 | 【实测】 |
| 主人签收动作 | 主人已拍板完成终验签收 | 【上游】 |

### 1.1 box 本地工作区状态（重要）

`<repo-root>` 在 2026-12-26 12:55（UTC+8）的只读检查结果：

```text
git remote -v        → 无输出（没有配置 remote）
git branch -a        → * main abf1898 Initial PhantomCore repo: ...
git rev-parse HEAD   → abf1898f6527b3ed0a790a07088a3d24a8d8457a
git ls-files | wc -l → 14
git status           → modified: docs/PHASE1_PRD.md
                       untracked: LICENSE app/ build.gradle.kts docs/PHASE1_ARCH.md gradle.properties
                                  gradle/ gradlew gradlew.bat native/ settings.gradle.kts tools/
```

内容比对：用 `git hash-object` 计算工作区文件的 blob SHA，与 GitHub `dev` `1e76e522` 的 138 个 blob 逐个比对，**138/138 一致**（比对发生在本次文档修改之前）。结论：box 工作区的**文件内容**就是终验基线，但 **git 元数据**停留在初始提交，没有 remote，源码未被 git 跟踪。

主人 Mac 的 `~/PhantomCore`：分支 `dev`，HEAD `1e76e522...`，`git ls-files` 138，工作区干净；本地 remote-tracking `origin/main` 仍为 `30b89d84`（未 fetch，不代表远端 `main`）。

---

## 2. 做了什么

### 2.1 按模块

| 模块 | 交付内容 | 代码位置 |
| :--- | :--- | :--- |
| M1 宿主引导与探针 | 前台服务启动 `nativeLibraryDir/libphantom_init.so`；探针写 `files/diag/probe.json`；提升 `RLIMIT_NOFILE`；PPK 双态检测（路径 (a) 脚本回写、路径 (b) App 40×90 秒探测） | `app/src/main/java/io/github/shtouq/phantomcore/`、`native/boot/`、`tools/ppk_check.sh` |
| M2 ULX | ARM64 用户态 ELF 加载，动态 / 静态 / `#!` / 嵌套 execve；`FD_CLOEXEC`；隐藏 fd | `native/ulx/`、`native/engine/fdcloak.c` |
| M3 Seccomp + SIGSYS | 最小 BPF 过滤器，`SECCOMP_RET_TRAP`，SIGSYS 处理 | `native/engine/seccomp_filter.c`、`sigsys.c`、`dispatch.c` |
| M4 binderd | 用户态 Binder：同步事务、FD 传递、oneway、嵌套回调、死亡通知、统计 | `native/binderd/`、`native/engine/binder_client.c` |
| M5 虚拟 PID | 双向映射、诊断 `files/diag/vpid.json` | `native/engine/vpid.c` |
| M6 上屏 | `pc_gfxdemo` → 共享帧缓冲 → `GuestSurfaceView` 渲染线程；`files/diag/frames.csv` | `native/guest/pc_gfxdemo.c`、`native/jni/jni_gfx.c`、`GuestSurfaceView.kt` |
| M7 命令行基线 | GSI 裁剪 rootfs、`guest_init`、`servicemanager`、`sh`；App 命令输入；`gsh.sh` | `tools/prepare_image.sh`、`tools/push_image.sh`、`native/guest/guest_init.c`、`tools/ac/gsh.sh` |
| 横切 | 16KB 链接对齐、红线扫描、对齐检查、`pc_soak` 负载、开发侧验收脚本 | `native/CMakeLists.txt`、`tools/`、`tools/ac/` |

### 2.2 三轮独立真机验收：脚本结论实况

下表为各证据目录中 `verdict.txt` 的原文结论（【实测】读取主人 Mac）。`REVIEW` 表示脚本要求人工看图或人工确认；`BLOCKED` 表示该项未执行。

| 验收项 | R1 `evidence_20261226` | R2 `evidence_20261226_r2` | R3 `evidence_20261226_r3` |
| :--- | :--- | :--- | :--- |
| AC-01 | REVIEW（两张 PPK 横幅截图待人工确认，其余 PASS） | REVIEW（同上） | 目录不存在 |
| AC-02 | FAIL（负对照 1 项） | FAIL（负对照 + t_exec 输出含 FAIL + cloaked fd 3 项） | FAIL（仅负对照 1 项） |
| AC-03 | FAIL（静态扫描 USER_NOTIF 命中 1 处） | PASS | PASS |
| AC-04 | FAIL（嵌套回调记录含 deadlock/timeout/fail） | PASS | PASS |
| AC-05 | PASS | PASS | 目录不存在 |
| AC-06 | FAIL（frames.csv 时长 1.165s、seq 非严格递增） | REVIEW（截图与进程名待人工确认，量化项 PASS） | REVIEW（同上） |
| AC-07 | FAIL（成功 3/20，nonce 重复 1 次） | FAIL（成功 11/20） | PASS（20/20） |
| AC-08 | FAIL（`txn_failed == 0` 判定「实际=<空>」；soak 汇总本身 `txn_ok=180000 txn_failed=0`） | BLOCKED（`SKIP_SOAK=1`，未执行） | BLOCKED（`SKIP_SOAK=1`，未执行） |
| PRERELEASE | FAIL（检查 2 的 3 处命中） | FAIL（同） | FAIL（同） |

**与上游口径的差异**：项目经理通知称「三轮独立真机验收结果（AC-01 ~ AC-08 全通过）」。证据目录中的脚本结论并不支持「三轮全部通过」：R1 多项 FAIL，R2 的 AC-02、AC-07 为 FAIL，R3 缺 AC-01 与 AC-05，且 R3 的 AC-02 仍为 FAIL、AC-06 为 REVIEW、AC-08 为 BLOCKED。可能存在脚本判定之外的人工复核或补充验收记录，但本次在主人 Mac 的 `~/phantomcore-qa/` 下没有找到单独的人工复核或签收文件。**最终签收以主人拍板为准【上游】**，接手方如需复核，按下表逐项查看原始证据。

### 2.3 上游给出的各项数据与证据对照

| 验收项 | 上游所述 | 证据核对结果 |
| :--- | :--- | :--- |
| AC-01 | 路径 (a) 双态横幅 + 纯路径 (b) 40×90s（90.3s 置 `LIFTED (app_probe_40x90s)`，0 ANR，`onResume()` 不回退） | 【实测】R2 AC-01：未解除态日志 `NOT_LIFTED`，D-02 后 `LIFTED source=ppk_check.sh`；两张横幅截图在脚本中为 REVIEW。R2 `PPK_PATH_B`：`10:56:32` `NOT_LIFTED source=app_settings`，`10:58:02.661` `LIFTED source=app_probe_40x90s`，间隔约 90.3 秒；`probe_elapsed_sec=93.8`（轮询粒度）；`anr_check.txt` 为空；`ppk_after_resume.json` 仍为 `LIFTED` |
| AC-02 | `t_exec` / `t_exec_static` `summary PASS failed=0`；cloaked fd `base=32704`，Guest 侧 `close`/`fcntl` 返回 `-EBADF`，宿主侧存活 | 【实测】R3 AC-02：`dynamic 100/100` PASS、static PASS、cloaked fd `base=32704 ... close_returns_EBADF=1 fcntl_returns_EBADF=1` PASS、宿主视角高槽位 fd 数 1 PASS。唯一 FAIL 是「负对照：宿主直接 execve 可写目录 t_exec 被拒」：`neg_direct_exec.txt` 显示 `dynamic 0/100`、`static exit=126`、`summary FAIL failed=4`、`__RC=1`，即直接执行确实失败，但脚本因输出中没有字面 `Permission denied` 判 FAIL。另有 REVIEW：Guest 视角 fd 列表需人工确认 |
| AC-03 | 8 线程 × 10 万次 0 误差、`bypass=0` | 【实测】R3：`threads=8 iterations_per_thread=100000 errors=0 PASS`，`summary checks=12 mismatch=0 bypass=0 failed=0 result=PASS`，verdict PASS |
| AC-04 | 100k sync / 10k FD / 10k oneway / 1k reentry / 100 death 全过，`refs: 1→1`、`open_fds: 0→0`、`FD 14→14 (delta=0)` | 【实测】R3：`txn_total` 增量 217512、`fd_passed` 增量 10000、`oneway_total` 增量 10000、`death_sent` 增量 200、`reentry total=1000 ok=1000 failed=0`；`binderd_before.json` 与 `after.json` 均 `refs:1`、`open_fds:0`；fd `14 → 14 delta=0`；verdict PASS |
| AC-05 | vpid 1000/1000、`live 4→4`、`zombie=0` | 【实测】R2：`t_vpid: summary n=1000 ok=1000 failed=0 mismatch=0 result=PASS`，`live` 实际 4 期望 4，`zombie=0`；verdict PASS。R3 无 AC-05 目录 |
| AC-06 | 60s+ 上屏 `avg_fps=32.00`、`min_1s=31`、`max_gap=75.65ms`、`crc_bad=0`，Surface 重建不清空 `frames.csv` | 【实测】R3 `frames_stats.txt`：`frames=2855 duration_sec=89.186 avg_fps=32.00 min_1s_window_fps=31 max_gap_ms=75.65 crc_bad=0`。R2 `surface_recreate/verify.txt`：`rows_before=2880 rows_after=3084 grew=True`、`head5_identical=True`。verdict 为 REVIEW（画面是否花屏、竖条移动需人工看图） |
| AC-07 | 20/20 冷启动，`min=4.70s / median=4.87s / max=4.95s`（`performCreate 77–101ms`，`start_guest 0.94–0.98s`） | 【实测】R3：`成功 20/20；median_sec=4.87 max_sec=4.95 min_sec=4.70`，nonce 重复 0，verdict PASS；`performCreate` 取值范围 77–101ms。`start_guest 0.94–0.98s` 本次未在证据中找到对应记录【上游】 |
| AC-08 | 13/13 ELF `0x4000` + 红线全过 + 1800s soak（`txn_ok=180,000 / failed=0 / PSS +8.99%`） | 【实测】对齐 13/13 本次在 box 复测通过；`tools/redline_scan.sh` 本次输出 `REDLINE PASS`。1800s soak 只在 R1 执行：`pc_soak: summary duration=1800 txn_ok=180000 txn_failed=0 ... result=PASS`，`PSS 101837 -> 110990 KB，增长 8.99%`；但 R1 该项 verdict 为 FAIL，原因是另一条 `txn_failed == 0` 检查取到空值。R2、R3 的 AC-08 均为 `SKIP_SOAK=1` 未执行 soak。R1 使用的 APK 哈希为 `deca8158...`，不是终验包 `23283199...` |

---

## 3. 明确没做什么（Phase 1 边界）

依据 `docs/PHASE1_PRD.md` 第 4 节与 `docs/PHASE1_ARCH.md` 开头的交付基线：

| 编号 | 未包含内容 | 归属 |
| :--- | :--- | :--- |
| — | `system_server`、`zygote64`、`surfaceflinger`、最小 Launcher：不在 Phase 1 门槛内，也不建占位代码 | 后续阶段 |
| N-01 | 16KB 荣耀 Magic7 Pro 全量适配与真机回归。Phase 1 只保留运行时页大小查询与 `-Wl,-z,max-page-size=16384` 两个留口 | Phase 2 |
| N-02 | OPPO R11 GLES 兜底、`:gpu_probe`、gfxstream Vulkan AHB | Phase 2 |
| N-03 | Codec2 代理、Camera / GNSS / RIL / Wi-Fi / Sensors / Bluetooth 等外设 HAL | Phase 2 |
| N-04 | 夹层 KernelSU、用户态 OverlayFS / Whiteout、Zygisk 夹层 | Phase 3 |
| N-05 | 双态分区、虚拟 Fastboot / Recovery、A/B 槽与回滚 | Phase 3 |
| N-06 | 融合模式、多任务卡片、隐身真后台、OffscreenSink、输入法 / 通知 / Intent 桥接 | Phase 4 |
| N-07 | 全量 `/proc` 与 `NETLINK_ROUTE` 反检测 | Phase 5 |
| N-08 | 编译期多态、CI 编镜像、三机回归 | Phase 5 |
| N-09 | 宿主 Root、KVM / Gunyah、`mount()`、命名空间、`.ko` / KPM | 永不（红线） |
| — | `BC_REQUEST_FREEZE_NOTIFICATION`：PRD 注明 Android 14 `libbinder` 无此命令，Phase 1 不实现 | — |
| — | 正式发布包：目前只有 debuggable 的 `qa` 变体用于验收，没有关闭 debuggable 的发布变体流程 | 未做 |

代码侧核对：`main` 文件树中没有 ksu / zygisk / overlay / fastboot / recovery / coherence / hal / gpu_probe 目录；R3 PRERELEASE「N-01~N-09 无占位目录」为 PASS。

文档侧未做：`AGENTS.md` 仍写「当前阶段：只做 Phase 1」，`docs/PHASE1_PRD.md` 状态仍为「进入 Phase 1 开发与测试准备」，本次按要求未修改这两个文件。本次新增的三份文档改动尚未提交到 GitHub。

---

## 4. 已知坑、硬约束与既定豁免项

### 4.1 `verify_prerelease.sh` 检查 2 的 3 处既定非缺陷豁免

`verify_prerelease.sh` 不在仓库内，位于 `<external-qa-dir>/verify_prerelease.sh`。其检查 2 用正则 `TODO|FIXME|XXX\b|HACK\b|STUB|placeholder|占位|待实现|...` 扫描。三轮 PRERELEASE 的 `c2_todo.txt` 都列出同样 3 处，脚本结论为 FAIL。源码实际内容（【实测】按行号读取）：

| 位置 | 源码行 | 为何是非缺陷 |
| :--- | :--- | :--- |
| `native/include/pc/pc_gfx.h:33` | `/* 消费者：占位后复查，保证生产者不会覆写正在上传的槽 */` | 「占位」指帧缓冲槽位的占用标记，不是未完成代码 |
| `native/host_tests/binderd_test.c:571` | `char dir[] = "/tmp/pc-binderd-test-XXXXXX";` | `mkdtemp` 模板，下一行即 `mkdtemp(dir)`；正则中的 `XXX\b` 命中 |
| `native/host_tests/props_test.c:154` | `char tmp[] = "/tmp/pcprops.XXXXXX";` | 同上，`mkdtemp` 模板 |

「既定豁免」来自项目经理通知【上游】；脚本本身没有豁免名单，重跑仍会报 FAIL。

同一份 box 侧 PRERELEASE（2026-12-26 11:38:30 UTC+8）还有 REVIEW 项：检查 2「疑似写死假数据」2 处（`binderd_test.c:666-667` 的 `dummy`），检查 5「硬编码秘密」3 处（`rootwalk_test.c:38/46/47` 的 `/etc/passwd` 路径穿越测试用例），检查 5「system/popen」1 处。这些是测试代码中的关键字命中，本次未逐项人工裁定。

### 4.2 box 本地 git 工作区

见 1.1。不要对 `<repo-root>` 执行 `git reset --hard`、`git checkout -- .`、`git clean`：源码目前是未跟踪文件，清理会直接删除它们。对齐 git 元数据前先整体备份目录。

### 4.3 仓库边界红线

- 严禁访问、读取或修改 `wts112/phantomcore-vault`（人类专用）。
- 未经项目所有者明确要求，不把未脱敏内容推送到 `wts112/phantomcore-public`。
- 本次核验只访问了 `wts112/PhantomCore`。

### 4.4 16KB 页对齐

- `native/CMakeLists.txt:12`：`add_link_options(-Wl,-z,max-page-size=16384)`。
- 自研产物 `LOAD Align` 必须为 `0x4000`；GSI 预编译二进制按 ARCH 豁免。
- 代码不得硬编码 `4096` / `PAGE_SIZE`，已登记的例外以 `PC_ALLOW:` 注释标注；`tools/redline_scan.sh` 会跳过这些行。box 侧 AC-08 静态记录 `PC_ALLOW` 白名单 7 行（INFO，需人工确认）。

### 4.5 其他

- qa 包 `debuggable=true`，用于 `run-as` 验收；正式发布前应关闭。
- `app/build.gradle.kts` 的 `syncGuestAssets` 会在构建时把 Guest 程序复制到 `app/src/main/assets`，构建可能改动这些受控文件。
- 重新执行 `./gradlew :app:assembleQa` 会覆盖 `app/build/outputs/apk/qa/app-qa.apk`。
- AC-02 负对照、AC-08 `txn_failed` 取值等脚本判定与实际现象不一致的情况，见 2.2、2.3；后续可考虑修正验收脚本判定逻辑，但不属于 Phase 1 交付代码。
- 主人 Mac 的 `~/phantomcore-dev/` 下有 `rootfs.tar.zst` 与 `rootfs.files.sha256`，但没有 `rootfs.tar.zst.sha256`；`tools/push_image.sh` 开头会执行 `sha256sum -c rootfs.tar.zst.sha256`，在该目录直接运行会失败。box 的 `~/image-work/` 有该文件。

---

## 5. 备份与回滚方案

| 对象 | 备份 | 回滚方法 |
| :--- | :--- | :--- |
| README（修改前） | `<backup-dir>/README.md.bak_20261226`，6085 字节，SHA-256 `978dd3acbc27b4263871cb082a8d85eaf617eb0fee9dd9c313bbdd54e39d34be`，与修改前原文件及远端 `main` README 一致 | `cp -p <backup-dir>/README.md.bak_20261226 <repo-root>/README.md` |
| 新增文档 | `docs/USER_GUIDE.md`、`docs/PHASE1_HANDOVER.md` 为新建，无旧版本 | 删除这两个文件即可回到修改前状态 |
| 代码基线 | GitHub `main` `91e844ac`、`dev` `1e76e522`；box 源码包 `~/PhantomCore-bundles/phantomcore-dev-clean-r3.tar.gz`（SHA-256 `f4f5aff1ea50a4333501d61ef3bfa9668a7f4125a98005d9e72128a957b029e2`，内容是否等同终验基线本次未逐文件核对） | 在干净克隆中 `git switch -c <新分支> 91e844ac2a58cb6473cd33a9e962f6cc4174e287`；不要在 box 脏工作区上强制覆盖 |
| 终验 APK | box 与主人 Mac 各一份，哈希相同 | `adb install -r -d <终验 APK>`，安装前先 `sha256sum` 确认为 `23283199...15e75` |
| 历史 APK | `~/pc-backup/qa-round2-fix/app-qa-before-r2.apk`、`~/pc-backup/qa-round3-fix/app-qa-before-r3.apk` 等为修复前版本，不是终验包 | 仅用于对比，不作为回滚目标 |

---

## 6. 下一步：进入 Phase 2 的衔接点

### 6.1 接手前核对清单

1. GitHub `main` 是否仍为 `91e844ac2a58cb6473cd33a9e962f6cc4174e287`，`dev` 是否仍为 `1e76e52227d26b2fc2c5ab065bad1a9ba15a2d23`。
2. 终验 APK SHA-256 是否仍为 `232831996268e429940c39c517e2ca780703fa4b200015c01affce0d4fe15e75`，`tools/check_align.sh` 是否输出 `ALIGN PASS: 13 ELF`。
3. box `<repo-root>` 的 git 元数据是否已与远端对齐（当前未对齐，见 1.1）。
4. 三份文档是否已通过 PR 合入 `main`。
5. 2.2 中脚本结论与「全通过」口径的差异是否已由主人确认。
6. 项目所有者是否已明确宣布进入 Phase 2（`AGENTS.md` 要求）。

### 6.2 待同步动作（均需项目所有者同意后执行）

1. **对齐 box 工作区与远端 `main`**：先整体备份 `<repo-root>`（含未跟踪源码），再添加 remote `https://github.com/wts112/PhantomCore.git` 并 fetch；由于工作区内容已与 `dev`/`main` 一致，可用不覆盖工作区文件的方式把本地分支指向 `91e844ac` 并更新索引。具体命令由执行方提出方案后再做，禁止 `reset --hard` / `clean`。
2. **文档合入 PR**：从 `main` 新建文档分支，提交 `README.md`、`docs/USER_GUIDE.md`、`docs/PHASE1_HANDOVER.md`，开 PR 合入 `main`。本次未提交、未推送、未开 PR。
3. **同步阶段说明**：如主人同意，更新 `AGENTS.md` 的「当前阶段」与 `docs/PHASE1_PRD.md` 的状态字段。

### 6.3 Phase 2 首批任务入口

按 README 路线图与 PRD N-01 ~ N-03，Phase 2 为「多机硬件对齐」：

1. 16KB 页设备全量适配与真机回归（荣耀 Magic7 Pro，Android 17，16KB 页）——对应 N-01。Phase 1 已保证自研 ELF `0x4000` 对齐，可作为起点。
2. OPPO R11（Adreno 512）`gpu_probe`、gfxstream Vulkan AHB 与 GLES 兜底——对应 N-02。
3. Codec2 代理与外设 HAL——对应 N-03。

Phase 2 的需求清单与验收标准尚未编写；需由项目经理 shtouq 立项后再开工。
