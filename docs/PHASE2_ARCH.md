# PhantomCore Phase 2（多机硬件对齐）技术方案

| 项 | 内容 |
| :--- | :--- |
| 版本 | `v1.0`（待架构 shtouq 复核、Owner 拍板第 10 节事项） |
| 日期 | 2026-12-26（UTC+8） |
| 需求基线 | `docs/PHASE2_PRD.md` v1.0（SHA-256 `5aacb9462534dd88564274d802bbea38dad0355e4b77d75c002bddb14396d999`） |
| 代码基线 | 本地工作区的 Phase 1 源码（交接文档记载与 `dev` `1e76e522` 逐文件一致；之后远端只合入文档改动，开工前须在干净克隆上复核行号） |
| 读者 | 开发 shtouq（按第 3 节顺序开工）、测试 shtouq（按第 8 节核验） |

路径约定：只使用仓库相对路径与 `~/phantomcore-dev/`、`~/phantomcore-qa/`。文中 `/proc`、`/dev`、`/data/local/tmp`、`/system` 均指 Android 设备或 Guest 内路径。行号指上述基线。

---

## 0. 开工前必读：源码与镜像核查得出的结论

以下结论来自直接读取源码与受控 rootfs（`rootfs.tar.zst` SHA-256 `6fefa86b…936a`，与 PRD 记载一致），改变了 PRD 的部分前提。

| 编号 | 事实 | 依据 | 对方案的影响 |
| :--- | :--- | :--- | :--- |
| F-1 | rootfs 共 898 个 ELF64：892 个最小 `p_align` 为 `0x10000`，3 个为 `0x200000`，仅 3 个为 `0x1000`（`libclang_rt.asan-aarch64-android.so`、两份 `libclang_rt.hwasan-aarch64-android.so`，命令行基线不加载）。另有 52 个 32 位 ARM ELF | 对 rootfs 逐个解析 Program Header | ELF 对齐本身不是 16KB 的主要障碍；门禁仍要做 |
| F-2 | rootfs 的 Android 14 bionic 把页大小编译为常量：`android-14.0.0_r1` 的 `libc/include/sys/user.h` 定义 `PAGE_SIZE 4096`，`linker/linker_phdr.cpp`、`libc/bionic/pthread_create.cpp` 直接使用；rootfs 内 `linker64`、`libc.so` 反汇编分别有 45、29 处 `#0xfffffffffffff000` 掩码 | AOSP 源码 + `llvm-objdump` | **判断（未在 16KB 真机验证）**：DEV-B 上即使 ELF 对齐全过，Guest 动态链接仍会因 4KB 粒度的 `mmap` / `mprotect` 失败。DEV-B 需要页大小无关的 Guest 用户态（第 4.6 节，需 Owner 拍板） |
| F-3 | `native/ulx/elf_map.c` 第 126 行：相邻段同页且权限并集含 W+X 时静默去掉 W | 源码 | 16KB 宿主加载 4KB 对齐 ELF 时，数据段会变只读，表现为随机 `SIGSEGV`。必须改为明确报错 |
| F-4 | `elf_map.c` 第 69–73 行依赖 `MAP_FIXED_NOREPLACE`（内核 4.17 起），失败后回落 `MAP_FIXED` | 源码 | DEV-C 老内核会忽略该标志、把地址当提示；回落 `MAP_FIXED` 可能覆盖 ULX 自身 |
| F-5 | `memfd_create` 回落不完整：`native/common/memfd.c` 的 `fallback_unlinked` 分支直接返回 -1；`native/engine/procfs.c` 第 18–23 行对 `run/tmpfd` 用 `O_TMPFILE`，而该目录从未创建（`init_main.c` 的 `mkdirs()` 列表里没有）；`binderd/main.c` 第 272 行、`engine/binder_client.c` 第 244 行、`engine/selinuxfs.c` 第 46、102、206 行没有回落 | 源码 | 若 DEV-C 缺 `memfd_create`，Binder 起不来 |
| F-6 | `native/ulx/CMakeLists.txt` 第 7 行硬编码了本机 NDK 中 `libclang_rt.builtins` 的绝对路径；`tools/check_align.sh` 第 10 行同样含本机绝对路径；`app/src/main/assets/` 的 9 个 Guest 程序各含 3 处本机构建路径字符串（调试信息） | `grep` / `strings` | 违反 G4，且换机无法构建。随 M2-1 首个 PR 清除 |
| F-7 | 主机侧 `dev` 之外的独立验收脚本里，AC-02 负对照的 R1 输出含 `t_exec` 自己打印的 `summary` 行（只有 `main()` 跑起来才会打印，`native/guest/t_exec.c` 第 226 行） | 交接文档 2.3 节 + 源码 | 该次 `run-as` 直接执行实际成功启动了目标，并没有证明宿主拒绝执行可写目录文件（H-01，第 7 节） |

---

## 1. 选型与许可证（免费优先 + G6）

**唯一推荐：沿用 C17 引擎 + Kotlin 原生 View 宿主（NDK r30 + CMake 3.31.6 + AGP 9.3.3），图形主路径用开源 gfxstream（宿主渲染库）+ Mesa gfxstream Vulkan（Guest ICD）+ kumquat 用户态传输，GLES 兜底用自研最小指令流，媒体与外设只用 Android NDK 自带的 AMediaCodec / AAudio / ASensor；全程免费开源、免绑卡、无付费 API。**

免费上限：NDK / SDK / AOSP / GSI / gfxstream / Mesa 无用量限制；构建在本地开发机完成，不依赖付费 CI（私有仓库若用 GitHub Actions，免费档 2000 分钟/月，本阶段不使用）。

| 风险 | 表现 | 可逆退路 |
| :--- | :--- | :--- |
| R-A 上游组合无现成产品 | gfxstream 宿主渲染库以模拟器 / 桌面宿主为主；在 Android App 进程内构建、且 Guest 无 virtio-gpu 内核驱动的组合**未经本项目验证** | 第 5.3 节 G0 可行性闸门限时验证；不通过则停下报 Owner，代码停留在 GLES 兜底 + 共享内存路径，已签收能力不受影响 |
| R-B Adreno 512 驱动差异 | EGLImage 导入 AHB、`EGL_ANDROID_native_fence_sync` 缺失或异常 | 无 fence 扩展时用 `glFinish` 同步；AHB 导入失败退到第三级共享内存路径并写诊断 |
| R-C APK 体积与构建链膨胀 | 引入 C++ 与 Rust 构建链 | 第三方代码只经 `tools/build_gfx_deps.sh` 构建，Gradle 属性 `pc.gfxstream=false` 可整体关闭，回到无第三方依赖的 APK |

### 1.1 依赖清单

体积为**估算值**（未编译），G0 完成后用实测值回填。当前 Phase 1 QA APK 为 5,730,288 字节；Phase 2 设上限 40 MB，超限须回报。

| 依赖 | 版本 / 固定点 | 许可证 | APK 增量（估） | 裁剪与隔离边界 |
| :--- | :--- | :--- | :--- | :--- |
| `google/gfxstream`（宿主 `gfxstream_backend`） | 候选固定点 commit `f2a035a1d2cbc05f77c235b4ea6654f0c2610ae5` | Apache-2.0 | 6–12 MB | 只编 arm64 Vulkan 解码后端；关闭 GLES 翻译器、快照、录屏、测试；只链接进 `:gpu_slot` 进程的库 |
| `magma-gpu/rutabaga_gfx`（`kumquat` 服务端） | 候选固定点 commit `481477db08f02c1067011393c43551ee469a5eee`；Rust 版本以其 `rust-toolchain.toml` 为准 | BSD-3-Clause；传递依赖 crate 须用 `cargo` 许可证清单逐个核对 | 1–3 MB | 只启用 gfxstream 上下文；只在 `:gpu_slot` |
| Mesa（Guest `gfxstream` Vulkan ICD，`virtgpu_kumquat` 开启） | tag `mesa-26.3.3` | MIT（个别文件另有宽松许可，按文件头核对） | 3–8 MB | 只编 `vulkan-drivers=gfxstream`；产物放 `assets` 随 Guest 程序部署 |
| Vulkan-Headers | 随 NDK r30 / Mesa 子项目固定 | Apache-2.0 / MIT | 0 | 仅头文件 |
| AMediaCodec、AImageReader、AAudio、ASensor、AHardwareBuffer、EGL、GLES3、Vulkan loader | Android 系统 NDK 库（minSdk 34） | 平台自带 | 0 | 不打包进 APK |
| ANGLE | **不引入** | BSD-3 | 0 | Phase 2 的 Guest 画面源只有自研 `pc_gfxdemo`，直接用 Vulkan 或本方案的 GLES 指令流，没有需要 GLES→Vulkan 转译的 Guest 应用 |
| ffmpeg / x264（生成 H.264 测试码流与参考帧校验和） | 开发机发行版版本，版本号记入证据 | LGPL / GPL | 0 | 只在开发机以独立 CLI 运行，不链接、不进仓库、不进 APK |
| `e2fsprogs/debugfs`（沿用） | 开发机 | GPL-2.0 | 0 | 维持独立 CLI 进程调用 |

任何 GPLv2 组件只能以独立 CLI 进程方式使用，不得链接进引擎、宿主 App 或 `:gpu_slot`。本项目代码保持 Apache-2.0。第三方源码不提交进仓库，只提交固定点、构建脚本与必要补丁（`third_party/patches/`），并新增 `NOTICE`。

---

## 2. 范围边界与红线（G1–G8）

本阶段只做 M2-1（16KB）、M2-2（多 GPU）、M2-3（Codec2 解码代理、音频输出、加速度计 / 陀螺仪、触控）、M2-4（H-01 ~ H-06）。

| 排除项 | 内容 |
| :--- | :--- |
| X-01 | `system_server`、`zygote64`、完整 Framework、Launcher / SystemUI、商业 App 兼容 |
| X-02 | 夹层 KernelSU、用户态 OverlayFS / Whiteout、Zygisk |
| X-03 | 双态分区、虚拟 Fastboot / Recovery、A/B 槽 |
| X-04 | Coherence、多任务卡片、隐身后台、OffscreenSink、SIGSTOP 冻结、输入法 / 通知 / Intent 桥接、多开 |
| X-05 | `/proc` 与 `NETLINK_ROUTE` 反检测、图形身份字符串净化及一切环境净化 |
| X-06 | 编译期多态、CI 编 16KB AOSP 镜像、自动化三机回归 |
| X-07 | Camera / GNSS / RIL / Wi-Fi / Bluetooth、音频采集与通话、视频编码 |
| X-08 | 公开发布、关闭 debuggable 的发布变体 |
| X-09 | 宿主 Root、KVM / Gunyah、`mount()`、命名空间、`.ko` / KPM（永不） |

| 闸门 | 本方案的落实 |
| :--- | :--- |
| G1 16KB / ABI | 运行时页大小；自研与第三方产物 `LOAD Align == 0x4000`；`x18` 保留（`-ffixed-x18`）；`sp` 16 字节对齐；PAC/BTI |
| G2 老核免 Root | 不在可写目录 `execve()`；禁用 `execmod`；共享内存有 `O_TMPFILE` / unlink 回落 |
| G3 并发 / FD | 禁用 `io_uring` 与 `SECCOMP_RET_USER_NOTIF`；沿用 `SECCOMP_RET_TRAP`；第 6.6 节 FD 规则 |
| G4 零泄密 | 第 0 节 F-6 清理；`-ffile-prefix-map`；不提交密钥与厂商闭源文件 |
| G5 范围 | 上表；新增需求回项目经理 |
| G6 许可证 | 第 1.1 节 |
| G7 真实验收 | 第 8 节逐项取证；未测记 BLOCKED |
| G8 工程卫生 | 每个提交带 `Agent-Role:` / `Task-ID:`；PR 经 work 转 Muse 审阅后合入；`main` 合入后回同步 `dev` |

仓库隔离：不访问 `wts112/phantomcore-vault`，不向 `wts112/phantomcore-public` 推送。

---

## 3. 仓库增量、模块划分与开工顺序（q3 = B）

### 3.1 增量目录

```text
native/
  include/pc/pc_shm.h            共享内存创建接口（含回落链）           [M2-1]
  include/pc/pc_gpu.h            GPU 控制帧与帧元数据协议               [M2-2]
  include/pc/pc_hw.h             媒体 / 外设协议                        [M2-3]
  common/shm.c                   bionic 进程用的回落链实现              [M2-1]
  boot/rootfs_gate.c             rootfs ELF 与页大小门禁                [M2-1]
  gpu/probe_jni.c                libphantom_gpuprobe.so                 [M2-2]
  gpu/slot_jni.c slot_vk.c slot_gles.c slot_ahb.c
                                 libphantom_gpuslot.so                  [M2-2]
  guest/pc_gfx_vk.c pc_gfx_gles.c
                                 pc_gfxdemo 的两个新后端                [M2-2]
  hw/hw_server.c codec.c audio.c sensor.c input.c
                                 libphantom_hw.so                       [M2-3]
  guest/pc_codecd.c pc_codectest.c pc_audiotest.c pc_sensortest.c pc_inputtest.c
                                 Guest 测试程序                         [M2-3]
  host_tests/elf_map_test.c gpu_proto_test.c hw_proto_test.c
app/src/main/java/io/github/shtouq/phantomcore/
  GpuProbeService.kt             android:process=":gpu_probe"           [M2-2]
  GpuSlotService.kt              android:process=":gpu_slot"            [M2-2]
  GpuBackend.kt                  后端决策与测试开关                     [M2-2]
  HwBridgeService.kt             android:process=":hw_bridge"           [M2-3]
tools/
  qa/common.sh verify_ac02.sh verify_ac08.sh        独立验收脚本入库     [M2-4]
  qa/replay_h01.sh replay_h02.sh                    证据回放            [M2-4]
  verify_prerelease.sh verify_prerelease.allow                           [M2-4]
  scan_rootfs_align.py                                                   [M2-1]
  build_gfx_deps.sh                                                      [M2-2]
  make_media_vectors.sh                                                  [M2-3]
third_party/patches/             只放补丁与固定点清单                    [M2-2]
NOTICE                                                                   [M2-2]
```

需要修改的现有文件在第 4–7 节逐个列出。模块责任：开发 shtouq 负责全部实现；测试 shtouq 拥有 `tools/qa/` 的判定语义（开发改动须经其复核）。

### 3.2 合入顺序与每步自测判据

先单独合入 M2-4，再按 M2-1 → M2-2 → M2-3。前一步判据不过不开下一步。所有功能 PR 合入前都跑 DEV-A 冒烟：`tools/ac/ac01.sh` ~ `ac07.sh`。

| 步 | PR（目标 `dev`） | 内容 | 自测判据 |
| :--- | :--- | :--- | :--- |
| P0 | `chore/m2-4-hygiene` | H-01 ~ H-05（H-06 是本地操作，不进 PR） | 第 7 节回放全部符合预期；`git diff --stat` 不含 `native/`、`app/` |
| P1a | `feat/m2-1-build-shm` | F-6 清理、BTI/PAC 编译选项、`pc_shm` 回落链、F-4 修复 | `tools/check_align.sh` 与 `tools/redline_scan.sh` 通过；APK 内本机路径扫描 0；强制回落开关下 DEV-A 跑通 AC-04 |
| P1b | `feat/m2-1-16k-gate` | F-3 报错、`PT_GNU_PROPERTY`、rootfs 门禁、16KB rootfs 档 | `elf_map_test` 用例通过；16KB 模拟器（开发自测，不算验收）上 ULX 启动 `toybox true` 返回 0；DEV-A 无退化 |
| P2a | `feat/m2-2-probe-gles` | `:gpu_probe`、`:gpu_slot` 框架、AHB 传递、GLES 指令流 | DEV-A 强制 `gles` 后端 60 秒达标；崩溃注入下 UI 存活 |
| G0 | 不合入的验证分支 | gfxstream 可行性（第 5.3 节） | 四条判据全过才开 P2b |
| P2b | `feat/m2-2-gfxstream` | gfxstream 主路径 | DEV-A 满足 AC-206 |
| P3a | `feat/m2-3a-codec` | 协议公共层 + 解码代理 | DEV-A 满足 AC-208 |
| P3b | `feat/m2-3bcd-hal` | 音频、传感器、触控 | DEV-A 满足 AC-209 |

---

## 4. M2-1：16KB 页全量适配

### 4.1 页大小来源

- bionic 进程：`pc_common_page_init()`（`native/common/page.c`）或 `pc_page_init()`（`include/pc/pc_base.h`）写 `g_pc_host_page_size`。
- freestanding ULX：`ulx_start()`（`ulx/ulx_main.c` 第 86 行）从 auxv `AT_PAGESZ` 读取，为 0 则退出 126。
- 对齐一律用 `PC_PAGE_ALIGN_UP` / `PC_PAGE_ALIGN_DOWN`。新进程（`:gpu_slot`、`:hw_bridge`、`:gpu_probe`）的 `JNI_OnLoad` 里必须调用 `pc_common_page_init()`。
- 现有缺口：`binderd/main.c` 自行 `sysconf`（第 489 行）；`libphantom_jni.so` 未用到页对齐宏。新增代码引用宏前要确认本进程已初始化，否则掩码为全 1 导致地址归零。

### 4.2 `native/` 逐文件清单

| 文件 / 位置 | 现状 | 改造 |
| :--- | :--- | :--- |
| `CMakeLists.txt` 第 10、12 行 | `-O3 …`；`-Wl,-z,max-page-size=16384` | 加 `-Wl,-z,common-page-size=16384`、`-mbranch-protection=standard`、`-Wl,-z,bti-report=error`、`-ffile-prefix-map=` 映射到相对路径；Release 产物 strip |
| `ulx/CMakeLists.txt` 第 7 行 | 本机绝对路径链接 builtins | 用 `execute_process(COMMAND ${CMAKE_C_COMPILER} --target=... -print-libgcc-file-name)` 取得 |
| `ulx/elf_map.c` `pc_ulx_map_host()` 第 48–65 行 | 以 `ps` 计算 `vlo/vhi/span`，正确 | 增加校验：每个 `PT_LOAD` 的 `p_align` 为 2 的幂且不超过 2 MiB；宿主页大于 4KB 时要求 `(p_vaddr - p_offset) % ps == 0` |
| 同上 第 69–73 行 | `MAP_FIXED_NOREPLACE` 失败回落 `MAP_FIXED` | 删除回落；返回地址必须等于 `hint`，否则 `munmap` 并返回 `PC_E_NOMEM`（老内核同样生效） |
| 同上 第 77–90 行 | `max_align > ps` 时超额映射裁剪（GSI 的 `0x10000` 走此分支） | 逻辑保留，加单测覆盖 `ps=16384` |
| 同上 第 106–128 行 | 合并同页权限，W+X 时静默去 W | 合并结果含 W 且含 X 时返回新错误码 `PC_E_ALIGN`（`pc_base.h` 追加 `-11`），ULX 打印路径与段地址后退出 126 |
| 同上 `.bss` 清零（第 100–101 行） | 按字节长度清零，与页大小无关 | 不改 |
| `include/pc/pc_ulx.h` | `pc_ulx_image_t` | 增字段 `uint32_t gnu_features`（来自 `PT_GNU_PROPERTY`） |
| `ulx/stack.c` `pc_ulx_build_stack()` | 栈 `PC_STACK_SIZE`（1 MiB）按 `ps` 取整；`AT_PAGESZ=ps`；传 `AT_HWCAP/HWCAP2` | 栈底多映射一页 `PROT_NONE` 保护页；透传 `AT_MINSIGSTKSZ`（当前未传） |
| `ulx/ulx_main.c` 第 166–167 行 | vpid 表映射长度按页取整 | 不改；第 82–92 行的 auxv 循环增读 `AT_MINSIGSTKSZ` |
| 同上 `g_xbuf[65536]`、`sbstore[2][16384]` | 静态缓冲长度，与页无关 | 不改 |
| `ulx/start.S`、`ulx/enter.S` | 无 BTI 落地指令与属性节 | 见 4.3 |
| `ulx/tramp_bounds.S`、`ulx/tramp_end.S` | `pc_tramp` 段边界；过滤器按指令地址区间比较，不要求页对齐 | 只加 `.note.gnu.property`；不改布局，仍保证 `tramp_bounds.S` 链接在最前、`pc_tramp_end` 在 `pc_engine` 之后 |
| `ulx/ulx.ld` | 文件头注明构建不使用 | 不改 |
| `engine/sigsys.c` 第 13–16 行内联汇编 `pc_raw_syscall6` | 无 `bti c` | 入口加 `hint #34` |
| `engine/binder_client.c` `pc_binder_mmap()`（第 201–224 行）、第 244–247 行 | 映射 map memfd（偏移 0）与 2 MiB arena | 尺寸是 16KB 整数倍；arena 改走回落链 |
| `include/pc/pc_binder_wire.h` | `PC_BW_MAP_SIZE` 1 MiB、`PC_BW_ARENA_SIZE` 2 MiB | 加 `_Static_assert(... % 65536 == 0)`；`PC_BINDER_REFS_MAX` 是槽数，不改 |
| `binderd/main.c` `create_mapfd()`（第 271–281 行）、`PC_BW_ATTACH`（第 309–325 行）、第 489–491 行 | memfd 无回落；arena 已校验 `st_size` | `create_mapfd()` 走回落链；校验保留 |
| `boot/init_main.c` `create_vtab()`、`create_fb()` | 长度、`data_off`、`slot_bytes` 已按页对齐 | 仅删除 `create_fb()` 里未使用的 `ps`；`mkdirs()` 增 `run/tmp` |
| `include/pc/pc_gfx.h` 帧缓冲头 | `data_off` / `slot_bytes` 页对齐 | 不改 |
| `guest/pc_gfxdemo.c` 第 48–52 行 | 先映射头再映射全量，偏移 0 | 合法，不改 |
| `jni/jni_gfx.c` 第 97–113 行 | 按 `lseek` 长度整体映射 | 合法，不改 |
| `boot/props.c` | 属性区 `PA_SIZE` 128 KiB、`PA_SIZE_SMALL` 32 KiB | 均为 16KB 整数倍；加静态断言 |
| `engine/raw.h` `pc_scratch_alloc()` | 匿名映射，内核按页取整 | 不改 |
| `engine/selinuxfs.c` 第 208 行 | `ftruncate` 到一页 | 不改长度；memfd 走引擎侧回落 |
| `engine/procfs.c` `pc_memfd_from()` | 回落目录不存在（F-5） | 改用 4.5 的引擎侧 `pc_shm_engine()` |
| `engine/path.c` `st_blksize = 4096`（第 298、305 行） | 虚拟设备固定值，带 `PC_ALLOW` | 不改；第 581 行 `f_bsize` 已用运行时页大小 |

PRD 提到的“共享内存 RingBuffer”：Phase 1 源码中没有独立的环形缓冲模块，现有共享区只有 Binder map / arena、vpid 表和三缓冲帧缓冲。M2-3 新建的环必须让 `data_off` 按页对齐（第 6 节）。

### 4.3 ARMv9 PAC / BTI 与信号栈

1. **属性节**：每个手写 `.S` 文件末尾加 `.note.gnu.property`，声明 `GNU_PROPERTY_AARCH64_FEATURE_1_BTI | GNU_PROPERTY_AARCH64_FEATURE_1_PAC`（`NT_GNU_PROPERTY_TYPE_0`，8 字节对齐）。任一目标缺失时链接器会丢掉整个属性，用 `-z bti-report=error` 在构建期拦住（含 `libclang_rt` 与 CRT 对象）。
2. **落地指令**：汇编入口 `_start`、`pc_ulx_enter`、`pc_raw_syscall6` 首条加 `bti c`（`hint #34`，旧 CPU 上是 NOP）。`pc_ulx_enter` 保留 `br x16`：经 `x16/x17` 的 `br` 可落在 `bti c` / `paciasp` 上。只有跳表目标需要 `bti j`，由编译器生成。
3. **ULX 映射的 Guest 映像**：解析 `PT_GNU_PROPERTY`，仅当声明 BTI 且 `AT_HWCAP2` 含 `HWCAP2_BTI` 时给可执行段 `mprotect` 加 `PROT_BTI`。未声明的一律不加（当前抽查的 `linker64`、`sh`、`toybox`、`servicemanager` 没有 BTI/PAC 属性）。`mprotect` 带 `PROT_BTI` 返回 `-EINVAL` 时去掉该位重试一次并记日志。
4. **PAC**：引擎不改写任何返回地址。`pc_sigsys_handler()` 只写 `regs[0]`；`pc_sys_clone()`（`engine/proc.c` 第 95 行）只改子进程的 `uc_mcontext.sp`，改前须校验 `a[1] % 16 == 0`。若将来需要读取带签名指针做诊断，先 `xpaci`。fork / 线程继承 PAC 密钥；`execve` 走 ULX 重新装载，不跨映像保留签名指针。
5. **x18 与 sp**：`pc_engine`、`phantom_ulx` 维持 `-ffixed-x18`；手写汇编只用 `x16/x17` 作临时寄存器。`_start` 已 `and sp, x0, #~15`；`pc_ulx_build_stack()` 返回前已对齐 16。
6. **信号栈**：维持 `pc_sigsys_install()` 的现有决定（`SA_SIGINFO | SA_NODEFER`，不用 `SA_ONSTACK`），路径缓冲继续走静态池 `pc_buf_get()`。16KB 页下的风险在 Guest 自己的 `sigaltstack`：若 Guest 处理器在备用栈里发起被拦截的系统调用，SIGSYS 帧会叠在备用栈上。验收程序 `t_syscall` 增加用例：备用栈大小取 `max(64 KiB, getauxval(AT_MINSIGSTKSZ) + 32 KiB)` 并向上按页取整、下方放一页保护页，在其中连续 1000 次 `openat`；引擎自身若新建备用栈也用同一公式，不使用固定的 `SIGSTKSZ`。

### 4.4 rootfs ELF 门禁

两处实现、同一规则：开发机 `tools/scan_rootfs_align.py`（导入期出清单），设备侧 `boot/rootfs_gate.c`（`boot_start_guest()` 派生 ULX 之前执行）。

| 规则 | 内容 | 失败处理 |
| :--- | :--- | :--- |
| R1 | 每个 ELF64：记录最小 `p_align` | 基线必需且小于宿主页：拦截；非必需：WARN |
| R2 | `(p_vaddr - p_offset) % ps == 0` | 同上 |
| R3 | 权限不同的 `PT_LOAD` 不落在同一页 | 同上 |
| R4 | 宿主页大于 4096 时，Guest 用户态必须页大小无关：rootfs 档案声明 `pagesize_agnostic=1`（4.6），且冒烟 `toybox true` 经 ULX 返回 0 | 拦截 |
| R5 | 32 位 ELF | 记为 `skip32` |

“基线必需”清单放在 rootfs 档案的 `rootfs.required`：`linker64`、`sh`、`toybox`、`toolbox`、`servicemanager`、`service`、`dumpsys`、`cmd` 及其 `DT_NEEDED` 闭包（用现有 `tools/closure.py` 生成）。

输出 `files/diag/rootfs_align.tsv`（路径、类别、最小对齐、结论）与 `rootfs_gate.json`。拦截时监督进程不派生 Guest，`PC_CTL_STATUS` 应答增加 `"gate":"E_ROOTFS_PAGESIZE:<首个违规文件>"`，界面横幅显示同一文本。**绝不静默启动后崩溃。**

离线处理顺序：① 换用对齐达标的同名库 / 二进制（优先，取自 4.6 的 16KB 档）；② 只对基线必需、且重链接不了的少量 ELF 做离线重排（移动文件偏移并同步更新 Program Header 与 Section Header；不改虚拟地址，因此只能修 R2，修不了 R3）；③ 仍不行则保持拦截并回报。F-1 表明当前基线没有需要重排的文件。

### 4.5 共享内存回落链（DEV-C）

顺序：`memfd_create` → `open(run/tmp, O_TMPFILE)` → `openat(run/tmp/.shm-<pid>-<随机>, O_CREAT|O_EXCL)` 后立即 `unlinkat`。bionic 进程实现在 `common/shm.c`（替换 `pc_memfd_create_fallback()` 的函数体，保留原签名与 `how` 三种取值），引擎内用 `pc_sys*` 实现同样三步。测试开关：环境文件 `files/run/test.force_no_memfd`（仅 debuggable 包读取）。

### 4.6 16KB 宿主的 Guest rootfs 档（需 Owner 拍板）

按 F-2，推荐：**4KB 宿主（DEV-A、DEV-C）保持现有 Android 14 rootfs 原样；16KB 宿主（DEV-B）使用第二个档案，由 Google 官方 Android 15 或更高版本的 ARM64 GSI 经同一 `tools/prepare_image.sh` 裁剪。** 免费、官方、不自编镜像，不触碰 X-06。

- `prepare_image.sh` 把 `URL`、`SHA`、期望 `sdk` 改为可由参数指定，默认值不变；产出 `rootfs.profile`（`sdk=`、`pagesize_agnostic=`、`gsi_sha256=`）。
- 版本与 SHA-256 在下载当次从官方发布页锁定并记录。**哪个构建真正页大小无关尚未验证**：官方源码里 `page_size()` 在 `PAGE_SIZE` 宏存在时仍返回常量，是否移除取决于构建配置。选定镜像必须先过两项：`linker64` / `libc.so` 反汇编无 4KB 页掩码常量的页计算用法，以及 16KB 模拟器上的 R4 冒烟。
- 影响：DEV-B 上 `ro.build.version.sdk` 不等于 34；测试侧 `verify_ac07.sh` 现要求 `sdk == 34`，入库或复用时改为读取档案。新版 `libbinder` 可能使用 `binderd` 未实现的命令，须用现有 AC-04 套件在 DEV-B 回归。
- 不批准时：DEV-B 的 AC-203、AC-204 记为不通过（门禁明确报错），其余项目照常。

---

## 5. M2-2：多 GPU 双后端

### 5.1 进程与数据流

```text
主进程(App)        :gpu_probe            :gpu_slot                      Guest(经 ULX)
GuestService ──bind──> 探测后退出
    │ 读 gpu_probe.json，决定后端
    │──────────────bind 并传入后端───────> 监听 files/run/gs/pc_gpu <──connect── pc_gfxdemo
    │                                     渲染进 AHardwareBuffer 池            (/dev/socket/pc_gpu)
GuestSurfaceView <── files/run/gpu_out.sock：AHB 句柄 + acquire fence + 帧元数据
    │ EGLImage 导入 → SurfaceView；写 frames.csv
    └── release fence ──> :gpu_slot
```

Guest 的 `/dev/socket/pc_gpu` 由现有 `host_of()`（`engine/path.c`）映射到 `files/run/gs/pc_gpu`，`connect` 经 `pc_sys_socketaddr()` 改写，引擎与过滤器无需改动。两个 socket 都是 `SOCK_SEQPACKET`、0600、校验 `SO_PEERCRED` uid。

### 5.2 `:gpu_probe`

- `GpuProbeService`（`android:process=":gpu_probe"`、`exported="false"`）加载 `libphantom_gpuprobe.so`。主进程不初始化 Vulkan / EGL 做探测（现有 `jni_gfx.c` 的贴图上下文只在后端已定后创建）。
- 分两个阶段，各自先把 `stage=vk` / `stage=gles` 写盘再调用驱动，崩溃后可定位。
  - Vulkan：API 版本；扩展 `VK_ANDROID_external_memory_android_hardware_buffer`、`VK_KHR_timeline_semaphore`、`VK_KHR_dynamic_rendering`、`VK_KHR_external_semaphore_fd`；实际分配一个 AHB 并导入为 `VkImage`。
  - GLES：版本与渲染器串；`EGL_ANDROID_get_native_client_buffer`、`EGL_ANDROID_image_native_buffer`、`GL_OES_EGL_image`、`EGL_ANDROID_native_fence_sync`；实际把 AHB 导入为纹理并清屏读回 1 个像素。
- 结果原子写入（临时文件 + `rename`）`files/diag/gpu_probe.json`：上述字段、`selected`（`vk|gles|shm`）、`reason`、驱动版本、构建指纹。
- 决策表（纯函数，写在 `GpuBackend.kt`）：

| 条件 | 后端 |
| :--- | :--- |
| 四个扩展齐全、AHB 导入成功、APK 含 gfxstream | `vk` |
| 否则，GLES ≥ 3.0 且 AHB 导入纹理成功 | `gles` |
| 否则 | `shm`（Phase 1 路径），写 `degraded=true` |

  PRD 把 `dynamic_rendering` 列为关键扩展，本方案照此判定；若 DEV-A 因此落到 `gles`，按 AC-205 记录原因并回报，不私自放宽。
- **可复现**：每次启动都重新探测（不靠缓存跳过），同输入同输出。
- **崩溃隔离**：主进程 `linkToDeath` + 5 秒超时。Vulkan 阶段崩溃或超时：记 `vk_probe_crashed`，起新进程只跑 GLES 阶段；GLES 阶段也失败则 `shm`。
- **测试开关（默认全关，仅 `FLAG_DEBUGGABLE` 包生效）**：Activity extra `pc.gpu.force=vk|gles|shm`、`pc.gpu.crash_probe=vk|gles`（对应阶段 `abort()`）。开关值写进诊断文件，带强制开关的记录不能充当自动选择的证据。

### 5.3 主路径：gfxstream Vulkan + AHB

- **Guest**：`pc_gfxdemo` 增 `--backend=auto|vk|gles|shm`（默认 `auto`：连 `pc_gpu` 询问，连不上即 `shm`）。`vk` 后端用 `dlopen` 加载部署到 `/data/local/tmp` 的 gfxstream ICD，经 `vk_icdGetInstanceProcAddr` 取入口，传输为 kumquat（Unix socket + 共享内存）。画面内容全是轴对齐矩形（背景、竖条、点阵数字），用 `vkCmdClearAttachments` 画进 720×1280 RGBA8 图像，不需要着色器。
- **宿主 `:gpu_slot`**：进程内运行 kumquat 服务端 + `gfxstream_backend`，使用宿主原生 Vulkan。预分配 3 个 `AHardwareBuffer`（`R8G8B8A8_UNORM`，`GPU_SAMPLED_IMAGE | GPU_COLOR_OUTPUT`，诊断抽样再加 `CPU_READ_RARELY`）。
- **呈现**：Guest 没有 gralloc，拿不到 AHB。Guest 提交一帧后发 `PRESENT(image_id)`；宿主在 GPU 上把该图像 `vkCmdCopyImage` 到空闲 AHB，再导出 sync fd。全程不经 CPU 像素拷贝。这一步需要给 gfxstream 加一个呈现挂钩补丁，放 `third_party/patches/`。
- **传递与同步**：`:gpu_slot` 先发帧元数据（含槽号、seq），再调用 `AHardwareBuffer_sendHandleToUnixSocket`（每个槽首次发送，之后只发槽号），acquire fence 用 `SCM_RIGHTS` 附带。主进程 `AHardwareBuffer_recvHandleFromUnixSocket` → `eglGetNativeClientBufferANDROID` → `eglCreateImageKHR` → `glEGLImageTargetTexture2DOES`；fence 经 `EGL_SYNC_NATIVE_FENCE_ANDROID` + `eglWaitSyncKHR` 等待；绘制后回传 release fence，槽回到空闲。最多 2 帧在途，消费慢时生产端丢最旧帧。

**G0 可行性闸门（P2b 之前，限 5 个工作日）**

1. 用固定点把 `gfxstream_backend` 与 kumquat 为 `aarch64-linux-android` 编出，且 `LOAD Align == 0x4000`。
2. Mesa gfxstream ICD 编出后能在 DEV-A 的 ULX Guest 中 `vkCreateInstance` / `vkCreateDevice` 成功。
3. 清屏一帧经呈现挂钩进入 AHB 并在主进程上屏。
4. 新增体积实测不超过 30 MB，传递依赖许可证无 GPL/LGPL。

任一条不过：停下，带失败日志报 Owner。备选（须 Owner 拍板后才做）：在 5.4 的自研指令流上加 Vulkan 执行器，同样走 AHB，但它不是 gfxstream，AC-206 的口径要随之修改。

### 5.4 DEV-C 兜底：原生 GLES 指令流转发

范围：覆盖 `pc_gfxdemo` 与其测试所需的 GLES 3.0 子集；**不是**完整的 GLES 驱动（Phase 2 没有 Framework 和第三方 GL 应用），此边界须项目经理确认。

```c
/* native/include/pc/pc_gpu.h —— 小端，AArch64 自然对齐 */
#define PC_GPU_MAGIC   0x55504750u   /* "PGPU" */
#define PC_GPU_VERSION 1u
enum pc_gpu_msg { PC_GPU_HELLO = 1, PC_GPU_BACKEND, PC_GPU_CMDS, PC_GPU_PRESENT, PC_GPU_FRAME_DONE, PC_GPU_ERROR };
enum pc_gpu_op  { PC_GL_VIEWPORT = 1, PC_GL_ENABLE, PC_GL_DISABLE, PC_GL_SCISSOR, PC_GL_CLEAR_COLOR, PC_GL_CLEAR };
typedef struct pc_gpu_hdr {
    uint32_t magic;  uint16_t version, type;
    uint32_t seq, len;                 /* len: 负载字节数，上限 1 MiB */
    int32_t  status;  uint32_t n_fds;
} pc_gpu_hdr_t;
typedef struct pc_gpu_cmd { uint16_t op, argc; uint32_t arg[4]; } pc_gpu_cmd_t;  /* 浮点按位存入 */
typedef struct pc_gpu_frame {
    uint64_t frame_seq, guest_mono_ns;
    uint32_t slot, width, height, crc32;   /* crc32 仅抽样帧非 0 */
} pc_gpu_frame_t;
_Static_assert(sizeof(pc_gpu_hdr_t) == 24, "abi");
_Static_assert(sizeof(pc_gpu_cmd_t) == 20, "abi");
_Static_assert(sizeof(pc_gpu_frame_t) == 32, "abi");
```

解码端（`gpu/slot_gles.c`）：白名单操作码、校验 `argc` 与数值范围、未知操作码回 `PC_GPU_ERROR` 并断开。渲染目标是以 AHB `EGLImage` 作颜色附件的 FBO；`PRESENT` 时用 `eglDupNativeFenceFDANDROID` 取 fence，扩展缺失则 `glFinish` 后不带 fence。不使用 SwiftShader：启动时若 `GL_RENDERER` 为软件渲染器，写 `software_renderer=true` 和原因。

### 5.5 第三级兜底：保留 Phase 1 共享内存帧缓冲

**决定：保留。** 理由：① 它是 DEV-A 已签收的行为，是回归与排障的对照组；② 不依赖任何 GPU 扩展，DEV-C 驱动异常时仍能给出画面证据；③ 代码已存在（`pc_gfx.h`、`create_fb()`、`jni_gfx.c`），维护成本低；④ `:gpu_slot` 崩溃时可无缝回落。限制：它是 CPU 绘制加 `glTexSubImage2D` 拷贝，**不计入 AC-206 / AC-207 通过证据**，使用时必须记 `degraded=true`。

### 5.6 与 AC-06 的兼容

- `files/diag/frames.csv` 列与顺序保持 `seq,guest_mono_ns,host_mono_ns,crc_ok`；仍由 `GuestService.startFrameLog()` 在新会话初始化，Surface 重建只追加（沿用 `record_frame()` 的 `g_rec_ino` / `g_rec_seq` 严格递增逻辑，AHB 路径以会话号代替 inode）。
- 后端信息另写 `files/diag/gpu_backend.json`（后端、是否零拷贝、丢帧数、AHB 句柄发送次数），不往 CSV 加列。
- AHB 路径的 `crc_ok`：每 30 帧，`:gpu_slot` 锁定 AHB 读回算 `pc_crc32()` 写入帧元数据，主进程等 fence 后锁同一缓冲复算比对；其余帧记 -1。读回只用于抽样诊断，帧本身仍以句柄传递。
- `pc_gfxdemo` 保持 720×1280、递增帧号、单调时间、移动竖条、`--frames` / `--fps` 参数与“序号接着已发布帧数走”的行为（非 `shm` 后端由 `:gpu_slot` 在 `PC_GPU_BACKEND` 应答里给出起始 seq）。
- Surface 销毁：主进程断开 `gpu_out.sock`，`:gpu_slot` 丢帧但 Guest 不阻塞；重建后重新发送全部槽的句柄。
- `GuestSurfaceView.surfaceCreated()` 按后端分支：`shm` 走现有 `nativeCreate()`；AHB 走新的 JNI 渲染函数。

---

## 6. M2-3：媒体与基础外设（q2 = B）

### 6.1 通道与公共协议

`:hw_bridge`（`HwBridgeService` + `libphantom_hw.so`）监听 `files/run/gs/pc_hw`（Guest 内 `/dev/socket/pc_hw`），`SOCK_SEQPACKET`、0600、校验 uid。每个通道一条连接，一条消息一个 `sendmsg`。大块数据走 Guest 创建的共享内存（4.5 回落链），fd 经 `SCM_RIGHTS` 交给宿主。宿主映射前 `fstat` 校验 `st_size >= 声明长度`；memfd 时要求 `F_SEAL_SHRINK`。

```c
/* native/include/pc/pc_hw.h —— C17，全部小端（AArch64 原生），结构体无隐式填充 */
#define PC_HW_MAGIC    0x57484350u   /* "PCHW" */
#define PC_HW_VERSION  1u
#define PC_HW_MAX_FDS  4u
#define PC_HW_MAX_MSG  4096u         /* PC_ALLOW: 控制消息上限，与页大小无关 */

enum pc_hw_channel { PC_CH_CODEC = 1, PC_CH_AUDIO, PC_CH_SENSOR, PC_CH_INPUT };
enum pc_hw_type {
    PC_HW_HELLO = 1, PC_HW_OPEN, PC_HW_OPENED, PC_HW_CLOSE, PC_HW_ERROR, PC_HW_STATS,
    PC_CODEC_LIST = 16, PC_CODEC_LIST_REPLY, PC_CODEC_INPUT, PC_CODEC_INPUT_DONE,
    PC_CODEC_OUTPUT, PC_CODEC_OUTPUT_DONE, PC_CODEC_EOS,
    PC_AUDIO_KICK = 32, PC_AUDIO_DRAIN, PC_AUDIO_DRAINED,
    PC_SENSOR_KICK = 48,
    PC_INPUT_EVENT = 64
};
enum pc_hw_status {
    PC_HW_OK = 0, PC_HW_E_PROTO = -1, PC_HW_E_VERSION = -2, PC_HW_E_SIZE = -3,
    PC_HW_E_FD = -4, PC_HW_E_NOMEM = -5, PC_HW_E_UNSUPPORTED = -6, PC_HW_E_DEVICE = -7,
    PC_HW_E_TIMEOUT = -8, PC_HW_E_LIMIT = -9, PC_HW_E_PEER_GONE = -10
};
typedef struct pc_hw_hdr {
    uint32_t magic;  uint16_t version, type;
    uint16_t channel, n_fds;
    uint32_t seq, len;               /* len: 头之后的字节数 */
    int32_t  status;
} pc_hw_hdr_t;

typedef struct pc_ring {             /* 单生产者单消费者；位于共享内存首页 */
    uint32_t magic, version;
    uint32_t data_off;               /* PC_PAGE_ALIGN_UP(sizeof(pc_ring_t)) */
    uint32_t data_len;               /* 2 的幂且为页整数倍 */
    uint32_t elem_size, reserved;
    _Alignas(64) _Atomic uint64_t head;    /* 生产者累计字节 */
    _Alignas(64) _Atomic uint64_t tail;    /* 消费者累计字节 */
    _Alignas(64) _Atomic uint64_t overrun;
    _Atomic uint64_t underrun;
} pc_ring_t;
_Static_assert(sizeof(pc_hw_hdr_t) == 24, "abi");
_Static_assert(sizeof(pc_ring_t) == 256, "abi");
```

生产者写数据后 `memory_order_release` 推进 `head`，消费者 `acquire` 读取。版本不符回 `PC_HW_E_VERSION` 并断开。

### 6.2 M2-3a Codec2 解码代理

**口径**：Phase 2 没有 Framework 与 `hwbinder`（`binderd` 不支持），无法把组件注册进 Android 的 Codec2 组件库。本方案的“代理组件”是 Guest 守护进程 `pc_codecd`：经现有 `binder_ndk` 向 Guest `servicemanager` 注册 `pc.media.c2proxy`（`service list` 可见），并以组件名 `pc.avc.decoder`、`pc.hevc.decoder` 响应枚举。须项目经理确认该口径满足 AC-208“可枚举”。

```c
enum pc_mime { PC_MIME_AVC = 1, PC_MIME_HEVC = 2 };
typedef struct pc_codec_info {
    char     name[64];               /* Guest 组件名 */
    char     host_name[64];          /* 宿主解码器名 */
    uint32_t mime, hardware;         /* hardware: 1 硬件 / 0 软件 */
    uint32_t max_width, max_height;
} pc_codec_info_t;
typedef struct pc_codec_open {
    uint32_t mime, width, height, flags;       /* flags bit0: 强制软解（测试） */
    uint32_t in_slots, in_slot_size;           /* 4 个，各 >= 1 MiB，页对齐 */
    uint32_t out_slots, out_slot_size;         /* 4 个，>= width*height*3/2，页对齐 */
} pc_codec_open_t;                             /* 附 1 个 shm fd */
typedef struct pc_codec_buf {
    uint32_t slot, size;
    int64_t  pts_us;
    uint32_t flags;                            /* bit0 CSD, bit1 EOS */
    uint32_t width, height, stride;            /* 输出：裁剪后的紧排 NV12 */
    uint32_t frame_index, reserved;
} pc_codec_buf_t;
_Static_assert(sizeof(pc_codec_info_t) == 144, "abi");
_Static_assert(sizeof(pc_codec_open_t) == 32, "abi");
_Static_assert(sizeof(pc_codec_buf_t) == 40, "abi");
```

流程：`LIST` → `OPEN`(fd) → 循环 `INPUT` / `INPUT_DONE` 与 `OUTPUT` / `OUTPUT_DONE` → `EOS` → `CLOSE`。测试码流为 Annex-B，Guest 按访问单元切分。

- 宿主：Java `MediaCodecList` 按 `isHardwareAccelerated` 选名字，`AMediaCodec_createCodecByName` 创建；输出接 `AImageReader`（`YUV_420_888`），硬解结果落在 AHB，再按各平面的 `rowStride` / `pixelStride` 打包成裁剪后的 NV12 写进共享内存。Guest 无 gralloc，因此回传 YUV 而不是 AHB 句柄（PRD 允许“AHB / YUV”）。
- 不丢帧：仅当上一张 `AImage` 取走后才 `releaseOutputBuffer(render=true)`；Guest 不归还输出槽时反压到输入。
- 软解回落：硬解创建 / 配置 / 运行失败，或 `flags bit0` 时，用宿主 `c2.android.avc.decoder` / `c2.android.hevc.decoder` 从头重开；`files/diag/codec.json` 写 `hardware=0`、原因、解码器名。运行中切换不续帧，整段重跑。
- 校验：`tools/make_media_vectors.sh` 生成 1280×720、30 fps、35 秒码流和参考 NV12 逐帧 SHA-256；`pc_codectest` 输出同格式清单后逐行比对。

### 6.3 M2-3b 音频输出

```c
typedef struct pc_audio_open {
    uint32_t sample_rate;            /* 48000 */
    uint16_t channels, format;       /* 2, 1 = S16LE 交错 */
    uint32_t ring_bytes;             /* 默认 64 KiB，页整数倍 */
    uint32_t reserved;
} pc_audio_open_t;                   /* 附 1 个 shm fd：pc_ring_t + 数据 */
_Static_assert(sizeof(pc_audio_open_t) == 16, "abi");
```

Guest `pc_audiotest` 写环（满则等待，不覆盖）；宿主 AAudio 用数据回调读环（回调内不加锁、不分配、不做 IO），`SHARED` 模式、性能模式 `NONE`。环内攒满 100 ms（4800 帧）才 `requestStart`。`DRAIN` 后回 `DRAINED` 带 `frames_written`、`frames_played`、`xrun`（`AAudioStream_getXRunCount`）、环 `underrun`。设备断开（`AAUDIO_ERROR_DISCONNECTED`）回 `PC_HW_E_DEVICE`，本次测试作废重测。

### 6.4 M2-3c 传感器

```c
enum pc_sensor_kind { PC_SENSOR_ACCEL = 1, PC_SENSOR_GYRO = 2 };
typedef struct pc_sensor_open { uint32_t kind_mask, period_us, ring_bytes, reserved; } pc_sensor_open_t;
typedef struct pc_sensor_sample {
    uint64_t seq;
    int64_t  host_ts_ns;             /* ASensorEvent.timestamp */
    uint32_t kind, accuracy;
    float    v[3];
    uint32_t reserved;
} pc_sensor_sample_t;
_Static_assert(sizeof(pc_sensor_open_t) == 16, "abi");
_Static_assert(sizeof(pc_sensor_sample_t) == 40, "abi");
```

宿主用 `ASensorManager_getInstanceForPackage` + `ASensorEventQueue`，请求 `period_us = 10000`（不超过 200 Hz，无需高采样权限）。每个样本同时写 `files/diag/sensor_host.csv`；环中样本按定长读写（`elem_size = 40`，`data_len` 取 64 KiB，读写时允许跨环尾分两段拷贝）。环满时丢新样本并累加 `overrun`（验收要求 0）。应答里返回 `ASensor_getMinDelay`。

### 6.5 M2-3d 触控

```c
enum pc_touch_action { PC_TOUCH_DOWN = 0, PC_TOUCH_UP = 1, PC_TOUCH_MOVE = 2, PC_TOUCH_CANCEL = 3 };
typedef struct pc_touch_event {
    uint64_t seq;
    int64_t  event_time_ns;
    uint32_t action, pointer_id;
    int32_t  x, y;                   /* Guest 像素 0..719 / 0..1279 */
    float    view_x, view_y;
    uint32_t view_w, view_h;
} pc_touch_event_t;
_Static_assert(sizeof(pc_touch_event_t) == 48, "abi");
```

事件源在主进程：`GuestSurfaceView` 覆写 `onTouchEvent`，主进程以“输入源”身份连 `pc_hw`，`:hw_bridge` 转发给订阅的 Guest。每个指针每个动作一条；`POINTER_DOWN/UP` 归一到 `DOWN/UP`；MOVE 只转发事件当前坐标（不含历史点，宿主对照日志同口径）。发送队列上限 1024，溢出视为失败并计数，不合并、不静默丢弃。

坐标换算（现有渲染把帧拉伸铺满整个 View，见 `jni_gfx.c` `draw_texture()`，故无黑边偏移）：

```text
view_x = 屏幕注入坐标 X - View 左上角屏幕 X（getLocationOnScreen）
x = clamp( floor(view_x * 720  / view_w), 0, 719 )
y = clamp( floor(view_y * 1280 / view_h), 0, 1279 )
```

若将来改为等比缩放，渲染与换算必须同时改。

### 6.6 FD 生命周期与回收（防 EMFILE）

- **所有权**：每个 fd 只有一个持有者；`sendmsg` 成功后发送方若不再需要立即 `close`。共享内存在 `mmap` 成功后宿主即关闭 fd（映射保持有效）。跨线程共享的会话对象用引用计数，归零才 `munmap` 并释放编解码器 / 音频流。
- **接收**：一律 `MSG_CMSG_CLOEXEC`；单消息最多 `PC_HW_MAX_FDS`；出现 `MSG_CTRUNC`、数量与 `n_fds` 不符或类型不该带 fd，关闭全部收到的 fd 并断开（沿用 `binder_client.c` `collect_fds()` 的做法）。
- **预算**：每条连接最多 8 个在途 fd（含 fence）；`:hw_bridge` 最多 8 条连接；超限回 `PC_HW_E_LIMIT`。GPU 通道在途 fence 不超过 6 个。
- **超时**：请求 / 应答 5 秒；解码单帧 2 秒无进展判 `PC_HW_E_TIMEOUT`；音频 `DRAIN` 上限为剩余时长 + 2 秒。
- **对端断开**：`EPOLLHUP` / `recvmsg == 0` 时停流、停传感器、释放编解码器与映射、关闭该连接名下全部 fd。
- **取证**：`STATS` 返回本进程 `/proc/self/fd` 计数。系统媒体库首次使用会缓存 fd，故基线取“完整开关一轮之后”，结束值取最后一次 `CLOSE` 后 2 秒，差值必须为 0；Guest 侧测试进程同样自检。
- `RLIMIT_NOFILE`：监督进程沿用 `boot_rlimit()`；新 Java 进程的 JNI 入口执行同样的软限提升。

---

## 7. M2-4：H-01 ~ H-06 独立收口 PR

P0 只动 `tools/`、文档与 `README.md`，不改引擎行为。独立验收脚本目前不在仓库（测试侧工作区的 `verify_*.sh` + `common.sh`）；`tools/ac/ac02.sh` 没有负对照，`tools/ac/ac08.sh` 不判定 `txn_failed`，所以 H-01、H-02 的修改对象是入库后的 `tools/qa/`。

**入库前置**：`common.sh` 第 7、13、15 行含本机绝对路径，入库时改为由脚本自身位置推导 `REPO`，证据目录默认 `~/phantomcore-qa/evidence`。

| 项 | 目标文件 | 改动 | 回放验证 |
| :--- | :--- | :--- | :--- |
| H-01 | `tools/qa/verify_ac02.sh` 负对照段、`tools/qa/replay_h01.sh` | 不再匹配字面 `Permission denied`。解析 `__RC`、`t_exec: summary` 行与 `dynamic ok/total`：`__RC != 0` 且 `dynamic 0/N` 判“负对照成立（链路不可用）”；`dynamic` 成功次数大于 0 判 FAIL；缺 `__RC` 判“取值失败”。同时输出 `target_started=yes/no`（有无 `summary` 行） | 用 R3 `neg_direct_exec.txt` 回放应为成立、`target_started=yes` |
| H-02 | `tools/qa/verify_ac08.sh` 判定段、`tools/qa/replay_h02.sh` | 主来源：`soak_timeseries.csv` 第 7 列（`binderd.json` 的 `txn_failed`）；该列无任何数字时改用 `pc_soak: summary` 行的 `txn_failed=`，并注明来源；两处都没有判“取值失败”（非零退出、显式报错），绝不当 0；两处都有且不一致判 FAIL | R1 证据回放 PASS；清空第 7 列且删 summary 行后报“取值失败” |
| H-03 | `tools/verify_prerelease.sh`、`tools/verify_prerelease.allow`（依赖 `tools/qa/common.sh`） | 从测试侧原样迁入（原文件 SHA-256 `0cd16573ded53c88c8c6ee934ad17cec27423ab0ece648f44e50837ce37358ed`），只改路径推导与检查 2 的过滤 | 见下 |
| H-04 | `tools/push_image.sh` 第 4 行前 | `rootfs.tar.zst.sha256` 不存在时向 stderr 输出：缺哪个文件、在 `$W` 目录内执行 `sha256sum rootfs.tar.zst > rootfs.tar.zst.sha256`（macOS 用 `shasum -a 256`）、并提醒先与发布记录的哈希 `6fefa86b…936a` 核对；退出码 2。原 `sha256sum -c` 不变 | 删除校验文件运行，看到提示且设备未被改动 |
| H-05 | `README.md` 路线图 Phase 1 行（本地第 176 行） | 单元格改为“Owner 拍板签收（2026-12-26），脚本证据缺口与口径差异见 `docs/PHASE1_HANDOVER.md` §2” | `git diff` 只有这一处 |
| H-06 | 无代码改动；本地操作，经 Owner 同意后执行 | 见下 | 见下 |

**H-03 豁免格式与过滤**：`verify_prerelease.allow` 每行 `相对路径<TAB>整行原文`，仅以下 3 条：

| 文件（当前行号） | 行内容 |
| :--- | :--- |
| `native/include/pc/pc_gfx.h`（33） | `/* 消费者：占位后复查，保证生产者不会覆写正在上传的槽 */` |
| `native/host_tests/binderd_test.c`（571） | `    char dir[] = "/tmp/pc-binderd-test-XXXXXX";` |
| `native/host_tests/props_test.c`（154） | `    char tmp[] = "/tmp/pcprops.XXXXXX";` |

匹配键是“路径 + 完整行内容”（行号只作参考），用定长整行比较，不用正则。脚本迁入 `tools/` 后其检查正则会命中脚本自己和豁免文件，因此检查 2 另需**仅按精确文件名排除 `tools/verify_prerelease.sh` 与 `tools/verify_prerelease.allow` 这两个文件本身，严禁放大为排除整个 `tools/` 目录**（与 `redline_scan.sh` 排除自身同理；属路径排除而非第 4 条内容豁免，测试 shtouq 已认可）。验证：基线运行检查 2 不再 FAIL；在任一源码文件加一行待办标记后 FAIL；复制某条豁免行到另一个文件后 FAIL。其余 REVIEW 项保持人工裁定。

**H-01 须同时回报的事实**：R1 输出含 `summary` 行，说明 `run-as` 域里目标实际启动了（F-7）。按 PRD 修正判定后它只证明“不经 ULX 链路不可用”，**不证明宿主拒绝执行可写目录文件**。在 P1a 补一个真正的负对照（PM 与测试 shtouq 已确认采纳）：debuggable 包里由监督进程（App 域）**先 `fork()` 子进程**，再由子进程对 `files/guest/rootfs/data/local/tmp/t_exec` 调用 `execv`，并将目标路径与真实 `errno` 数值写入只读诊断日志（`files/diag/neg_app_execv.txt`），子进程非 0 退出且不影响监督进程；验收核对 `errno == EACCES(13)`，不接受仅打印 PASS 文字。

**H-06 步骤**（禁止 `git reset --hard`、`git clean`，也不用 `git checkout -- .`）：

1. `tar -czf ~/phantomcore-dev/backup-<日期>.tar.gz -C <repo-root> .`，记录 SHA-256 并解包抽查。
2. 在**新目录**克隆远端：`git clone <私有仓库地址> ~/phantomcore-dev/PhantomCore-clean`，切到 `dev`。
3. `diff -rq`（排除 `.git`、构建目录）列出旧工作区与新克隆的差异，逐条确认后把需要保留的文件复制到新克隆。
4. 之后在新克隆上开发；旧目录保留不动。

---

## 8. 量化阈值与验收对照

### 8.1 拍定 PRD 第 5 节“待架构确认”项

| 项 | 拍定值 | 测量口径 | 硬件依据 |
| :--- | :--- | :--- | :--- |
| AC-207 DEV-C GLES 帧率 | 平均 ≥ 24 fps；任一 1 秒窗口 ≥ 18 fps；最大帧间隔 ≤ 500 ms（采纳草案） | 首帧起丢弃 2 秒后取连续 60 秒，按 `frames.csv` 的 `host_mono_ns`；720×1280，`--fps 30` | SD660 / Adreno 512 画几十个矩形远有余量；留余量给老机热降频与后台调度。实测低于 30 也记录原值 |
| AC-209 音频 underrun | **0** | 48 kHz、双声道、S16、15 秒正弦扫频。热身：起播后前 9600 帧（200 ms）不计；统计窗口从第 9601 帧到最后一帧写入帧（≥ 10 秒）；数值 = 窗口内 `AAudio XRunCount` 增量与环 `underrun` 增量均为 0；结束后 `frames_written == frames_played` | 非低延迟模式 + 100 ms 预填，三档芯片都不需要靠放宽阈值 |
| AC-209 传感器采样率 | 请求 100 Hz，实测均值 ≥ 50 Hz，相邻样本最大间隔 ≤ 100 ms，丢样 0 | 加速度计、陀螺仪各连续 30 秒，丢弃首 1 秒；均值 = (N-1) / (末时间戳 - 首时间戳) | 手机 MEMS IMU 常见上限 ≥ 200 Hz。若某机 `getMinDelay` 表明硬件上限低于 50 Hz，记录该值，门槛改为上限的 90%，并回报项目经理确认，不自行判过 |
| AC-209 样本一致性 | Guest 与宿主日志按 `seq` 一一对应，三轴值与时间戳逐位相同 | 比对两份 CSV | 纯转发，不做滤波 |
| AC-209 触控误差 | max(|Δx|, |Δy|) ≤ 2 Guest 像素；事件数与顺序一致；每次滑动至少 1 个 `ACTION_MOVE` 且严格满足 `ACTION_DOWN → ACTION_MOVE+ → ACTION_UP` | 四角（内缩 8 屏幕像素）与中心各 ≥ 5 次 `adb shell input tap`，滑动 ≥ 5 次 `input swipe`；期望值按 6.5 公式由注入坐标计算；滑动校验起点、终点坐标及完整 `DOWN → MOVE+ → UP` 事件序列 | 1080p 屏上 1 个 Guest 像素约 1.5 屏幕像素，取整误差 ≤ 1 |

### 8.2 证据包规范

目录 `~/phantomcore-qa/phase2_<设备>_<日期>_r<轮次>/`，按 `AC-2xx/` 分子目录，根目录含：

- `meta.txt`：`ro.product.model`、`ro.build.version.release` / `sdk`、`ro.build.fingerprint`、`uname -a`、`getconf PAGE_SIZE`、`ro.soc.model`、GPU 渲染器串与 Vulkan 版本 / 扩展、`/proc/meminfo` 首行、`run-as` 是否可用、PPK 状态、APK SHA-256、rootfs 档 SHA-256、代码 commit、UTC+8 时间。
- `SHA256SUMS`（全部证据文件）、`verdict.tsv`（项、结论 PASS/FAIL/BLOCKED/REVIEW、证据文件名、人工复核意见）。
- 不含序列号、账号或个人数据；截图前清掉通知栏。

远端执行（q1）：work → Muse → `qi`。派单附同一 QA APK 及 SHA-256、commit、两个 rootfs 档及哈希、脚本与步骤。顺序：DEV-A 防退化 → DEV-B / DEV-C。`qi` 先只采基线（不刷机、不改系统设置）；安装 APK、推 rootfs、PPK 解除会改动朋友的设备，须单独确认后执行。测试 shtouq 复核原始文件，结论不一致时双轨记录。

### 8.3 AC-201 ~ AC-212 对照表

| AC | 设备 | 步骤 | 通过判据 | 必交证据 |
| :--- | :--- | :--- | :--- | :--- |
| 201 静态对齐与红线 | 构建机 | `tools/check_align.sh <apk>`（含 assets 内 Guest 程序与 ICD）；`tools/redline_scan.sh` | `ALIGN PASS` 且计数 = 自研与自编第三方 ELF 总数（清单随 PR 给出）；`REDLINE PASS` | 两份原文、`readelf -lW` |
| 202 rootfs 门禁 | 构建机 + DEV-B | `scan_rootfs_align.py`；设备启动 | 清单覆盖全部 ELF；基线链全部合规；无对齐类崩溃与 `execmem` 拒绝；拦截时有明确错误 | `rootfs_align.tsv`、`rootfs_gate.json`、`adb logcat -b all -d` 过滤结果、启动日志 |
| 203 16KB 主链路 | DEV-B | `getconf`=16384；`ac01`~`ac05`、`ac07` | 页大小与 `AT_PAGESZ`=16384；动态 / 静态各 100/100；`#!` 递归；`service list` 无 abort；`guest_init` PID 1；冷启动 ≥ 19/20、≤ 30 秒；无 PAC/BTI 类信号；Uid ≠ 0 | `probe.json`、脚本输出、tombstone / crash logcat |
| 204 16KB 稳定性 | DEV-B | `ac08.sh 1800` + H-02 判定 | 无崩溃 / EMFILE / 查杀；`txn_failed == 0` 且取值非空；PSS 增长记录 | `soak_timeseries.csv`、`pc_soak` 汇总 |
| 205 探测与选择 | A、B、C | 每机冷启动 10 次；各注入一次 vk、gles 阶段崩溃 | 探测只在 `:gpu_probe`；10/10 一致；A、B 为 `vk`（否则记原因回报），C 缺扩展时为 `gles`；崩溃后 UI 存活 | `gpu_probe.json` ×10、`ps -A`、logcat |
| 206 主路径 | A、B | `pc_gfxdemo` 60 秒 + Surface 重建 | 平均 ≥ 30、任一秒 ≥ 24、帧间隔 ≤ 500 ms；`crc_bad == 0` 且抽样数 > 0；10/30/60 秒截图哈希不同；Surface 销毁重建后帧记录继续增长且不清空；`gpu_backend.json` 为 `vk`、`zero_copy=true`、`ahb_imported_frames` 与 `frames.csv` 总帧数同量级且 `cpu_copy_bytes == 0`，并核对 `:gpu_slot` 的 `/proc/<pid>/fd`（经 `run-as`）或诊断日志存在 `dmabuf`/AHB 句柄传递 | 截图、录屏、`frames.csv`、`gpu_backend.json`、`:gpu_slot` fd/句柄核验日志 |
| 207 GLES 兜底 | C 自动；A 强制 `gles` | 同上（60 秒 + Surface 重建） | C：8.1 阈值；A：AC-206 阈值；Surface 销毁重建后帧记录继续增长且不清空；无软件渲染器 | 同 206 + 选择记录 |
| 208 解码 | A；B、C 远端 | 构建机预固化 35 秒 H.264 码流参考帧数与参考 SHA-256 → 枚举 → 硬件解码 → 强制软解 → 连续循环 10 分钟（HEVC 推荐项单列） | 输出帧数 = 预固化参考帧数；逐帧 SHA-256 与构建机参考清单全同（若个别硬件需评估 1-bit 舍入差须测前锁死量化门槛入库，禁止现场放水）；不同关键帧 SHA-256 互不相同（防全黑/静态假帧）；硬件标记正确；回落有记录；FD 差 0 | `codec.json`、构建机预固化参考清单与实测校验清单、码流 SHA-256、关键帧去重断言、FD 计数 |
| 209 音频 / 传感器 / 触控 | A；B、C 远端 | `pc_audiotest`（同步采 `dumpsys media.audio_flinger`）、`pc_sensortest`、`pc_inputtest` | 8.1 全部（含滑动至少 1 个 `ACTION_MOVE` 且严格 `DOWN → MOVE+ → UP`）；`dumpsys media.audio_flinger` 见活跃 AAudio 轨道（`ACTIVE`、非静音、帧数增长）且实际出声；FD 差 0 | Guest 与宿主 CSV、`dumpsys media.audio_flinger` 摘录、现场/外录短音频佐证、坐标与事件序列对照表 |
| 210 收口 | 构建机 + A | 第 7 节回放 | 全部符合；P0 无引擎改动 | 命令与输出、`git diff --stat`、退出码 |
| 211 DEV-A 回归 | A | 统一走 `tools/qa/verify_ac01.sh` ~ `verify_ac08.sh` 全量（避免绕过 H-01/H-02 收口修正），soak 1800 秒，不得跳过 | `docs/PHASE1_PRD.md` 原门槛全过；AC-06 ≥ 30/24 fps、≤ 500 ms；页大小 4096 | 全套输出、与终验数据对照表 |
| 212 红线与零泄密 | 构建机 + 三机 | 本机绝对路径扫描（源码、新增文档、APK 内全部文件的 `strings`）、`git ls-files`、trailer 检查 | 0 命中；无 Phase 3–5 目录；无密钥 / 厂商闭源文件；Uid ≠ 0；可执行引擎在 `nativeLibraryDir` | 扫描原文、`git log --format=full`、`/proc/<pid>/status` |

DEV-B、DEV-C 另执行 Phase 1 AC-01 ~ AC-05、AC-07 作为该机基线。独立验收脚本中写死的 `sdk == 34` 按 rootfs 档读取；`t_exec` 的 `AT_PAGESZ` 检查（目前只要求 > 0）改为与 `sysconf` 比对。

---

## 9. 风险与未验证项

### 9.1 风险

| 级别 | 风险 | 规避 / 退路 |
| :--- | :--- | :--- |
| 高 | DEV-B 的 Guest 用户态页大小（F-2） | 4.6 第二 rootfs 档；先在 16KB 模拟器验证 |
| 高 | gfxstream 在 App 进程内 + 无内核驱动的组合 | G0 闸门 |
| 高 | 远端链路受阻或朋友设备不能装包 | 记 BLOCKED；不以模拟器结果签收 |
| 中 | MagicOS / 老机查杀 | 前台服务 + PPK 解除 + 白名单；新增三个 App 进程会增加内存占用，记录 PSS |
| 中 | DEV-C 内核缺特性（`memfd`、`MAP_FIXED_NOREPLACE`） | 4.5、4.2；强制回落开关在 DEV-A 预测 |
| 中 | DEV-C 实际系统版本低于 minSdk 34 | 基线采集先确认；低于 34 则停下报项目经理 |
| 中 | 新版 GSI `libbinder` 行为变化 | AC-04 套件在 DEV-B 回归 |
| 低 | 厂商解码器输出布局差异 | 经 `AImage` 平面步长归一化 |

### 9.2 本方案未验证的内容

本文档只做了静态阅读与离线分析，**没有改代码、没有编译、没有生成 APK、没有接任何真机或模拟器**。具体未验证：

- DEV-B、DEV-C 的基线（页大小、内核、系统版本、GPU 扩展、`run-as`），等 `qi` 回传；三机硬件参数均以实测为准。
- F-2 在 16KB 内核上的实际失败现象；任何 16KB 可用 GSI 构建。
- gfxstream / kumquat / Mesa 固定点能否为 Android 编译、能否在 ULX Guest 中运行；呈现挂钩补丁的工作量；所有体积估算。
- `-z bti-report=error` 在现有目标（含 `libclang_rt`、CRT）上是否通过。
- DEV-A 上四个 Vulkan 扩展是否齐全；DEV-C 的 AHB 导入能力。
- 第 6 节结构体尺寸为按 AArch64 对齐规则推算，以 `_Static_assert` 编译结果为准。

---

## 10. 待拍板事项

| 编号 | 问题 | 建议 | 决定人 |
| :--- | :--- | :--- | :--- |
| q1 | 16KB 宿主使用 Android 15+ GSI 的第二 rootfs 档（DEV-B 上 sdk 不再是 34） | **Owner 已拍板同意（2026-12-26）** | Owner |
| q2 | G0 不过时是否允许用自研 Vulkan 指令流替代 gfxstream，并改 AC-206 口径 | **Owner 已拍板确认（2026-12-26）：届时带证据拍板，现在不预授权** | Owner |
| q3 | “Codec2 代理组件可枚举”按 6.2 口径；GLES 兜底按 5.4 子集范围 | **PM 已确认** | 项目经理 |
| q4 | H-01 修正后的判定语义，及补 P1a App 域 `fork()+execv` 负对照（核对 `errno == EACCES(13)`） | **PM / 测试已确认** | 项目经理 + 测试 shtouq |
| q5 | 远端设备上安装 APK、推 rootfs、改 PPK 设置的授权 | **Owner 已拍板确认（2026-12-26）：执行前逐项确认** | Owner（并经机主同意） |
