# 第三方组件与补丁说明

本目录记录 PhantomCore Phase 2（G0 / M2-2）图形栈与 Phase 3（M3-0b）可选 `gVisor systrap` 后端所依赖的上游开源项目、固定提交、许可证与最小裁剪补丁。

## 上游项目与固定提交

| 组件 | 产物 | 固定提交 | 许可证 | 补丁 |
| :--- | :--- | :--- | :--- | :--- |
| gfxstream | `app/src/main/jniLibs/arm64-v8a/libgfxstream_backend.so` | `f2a035a1d2cbc05f77c235b4ea6654f0c2610ae5` | Apache-2.0 | `patches/gfxstream.patch` |
| rutabaga_gfx / kumquat | `app/src/main/jniLibs/arm64-v8a/libphantom_kumquat.so` | `481477db08f02c1067011393c43551ee469a5eee` | BSD-3-Clause | `patches/rutabaga_gfx.patch` |
| Mesa (26.3.3) | `app/src/main/assets/libvulkan_gfxstream.so` | `fdf425f62482414d8de33b623f2519819b5cb6a0` | MIT | `patches/mesa.patch` |
| google/gvisor (`systrap`, 可选) | `app/src/main/jniLibs/arm64-v8a/libphantom_gvisor.so` | `07529b78c8cbbf55439a6362d2fa3863cce2a241` | Apache-2.0 | `patches/gvisor.patch` |

传递依赖经审计无 GPL/LGPL-only 强制依赖。

## 补丁摘要

- `patches/gfxstream.patch`：启用 Android NDK Vulkan-only Meson 构建、修复上游 `#if GFXSTREAM_ENABLE_HOST_GLES` 守卫、在 `host/gfxstream_backend.lds` 导出 `gfxstream_pc_*`、新增宿主 `VkImage -> AHardwareBuffer` 拷贝与同步栅栏导出挂钩。
- `patches/rutabaga_gfx.patch`：将 AOSP 专有 `nativewindow` crate 置于 `android_nativewindow` feature 之后、支持 `@` 前缀抽象域套接字（调试对照用）、新增 `kumquat/server/src/lib.rs` 进程内动态库入口（`pc_kumquat_start` / `pc_kumquat_stop`）与 `eventfd` 优雅退出。
- `patches/mesa.patch`：无头 Android 构建（`-Dplatforms=`、内置 Rust `virtgpu_kumquat_ffi`、静态 MIT `libdrm`）、通过 `KUMQUAT_GPU_SOCKET_PATH` 环境变量选择 kumquat 传输与套接字路径、`DrmSync.cpp` 单调时钟 `poll()` 等待并重试 `EINTR`、导出 `gfxstream_vk_get_host_image_handle`。
- `patches/gvisor.patch`（3 个文件、4 处最小改动）：在 `subprocess.go` 中禁用 `seccompNotifyIsSupported`（杜绝 `SECCOMP_FILTER_FLAG_NEW_LISTENER` / `USER_NOTIF`）；在 `mmap_min_addr.go` 中为 `/proc/sys/vm/mmap_min_addr` 的 `EACCES` 提供 `64 KiB` 回落；在 `stub_unsafe.go` 中改用运行时 arm64 `stubfilter.*.Build()` 替代上游 x86_64 预编译字节码，并跳过被 Android 14 seccomp 拦截的可选 `SYS_MSEAL`（保留 `mprotect` `RX`/`RO`）。
- `gvisor_runner/main.go`：调用 Apache-2.0 `gvisor.dev/gvisor/pkg/sentry/platform/systrap` 的独立入口程序（`--mode=selftest`、`--sock=<path>`），可通过 Gradle 属性 `-Ppc.gvisor=false` 从 APK 完全剔除；不改变上游 Apache-2.0 授权。

## Android arm64 交叉编译关键参数（NDK r30）

- 统一 16KB 页对齐：`-Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384`
- C/C++：API 34、`aarch64-linux-android34-clang(++)`、`-mbranch-protection=standard`、`-ffile-prefix-map` 去路径。
- Rust（`libphantom_kumquat.so`）：`aarch64-linux-android`、`--features gfxstream`、`--remap-path-prefix` 去路径、`-Wl,-soname,libphantom_kumquat.so -Wl,-rpath,$ORIGIN`。
- Mesa：`meson` `-Dvulkan-drivers=gfxstream -Dvirtgpu_kumquat=true -Dplatforms= -Dallow-fallback-for=libdrm -Dlibdrm:default_library=static`。

## 一键可复现构建

```bash
NDK_DIR=/path/to/android-ndk-r30 bash tools/build_third_party_gpu.sh
```

脚本按本文件固定提交拉取三个上游仓库并应用 `third_party/patches/*.patch`，完成 Android arm64 构建与 strip，并自动校验：

- 3 个产物所有 `LOAD` 段均为 `Align=0x4000`；
- 关键导出符号齐全（`stream_renderer_init` / `gfxstream_pc_*` / `pc_kumquat_*` / `vk_icdGetInstanceProcAddr` / `gfxstream_vk_get_host_image_handle`）；
- 本机绝对路径字符串泄露计数 = `0`；
- 3 个产物总体积 ≤ `30 MiB`（`31457280` 字节）。

## 可选 `gVisor systrap` 后端可复现构建

```bash
bash tools/build_gvisor.sh
```

可选环境变量 `GVISOR_SRC_DIR` 可指定本地未打补丁的上游 git 仓库（仅只读提取固定提交，不改动源目录）。脚本执行：

- `GOOS=linux GOARCH=arm64 CGO_ENABLED=0 GOTOOLCHAIN=local go build -trimpath -ldflags="-s -w -R 16384"`；
- 自动校验 `libphantom_gvisor.so` 全部 `LOAD` 段均为 `Align=0x4000`、体积 `<= 35 MiB`（`36700160` 字节）、本机绝对路径字符串泄露计数 = `0`；
- Gradle 默认 `pc.gvisor=true` 打包该文件；使用 `-Ppc.gvisor=false` 可从 APK 完全剔除 `libphantom_gvisor.so`。
