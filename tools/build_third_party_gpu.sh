#!/usr/bin/env bash
# =============================================================================
# tools/build_third_party_gpu.sh —— 可复现构建 PhantomCore 第三方图形栈（Android arm64）
#   1. libgfxstream_backend.so  (Apache-2.0, Vulkan-only, 16KB 对齐)
#   2. libphantom_kumquat.so    (BSD-3-Clause, Rust cdylib, 16KB 对齐)
#   3. libvulkan_gfxstream.so   (MIT, Mesa 26.3.3 headless + 静态 libdrm, 16KB 对齐)
#
# 用法：
#   NDK_DIR=/path/to/android-ndk-r30 bash tools/build_third_party_gpu.sh
#
# 可选环境变量：
#   WORK_DIR          构建临时目录（默认 ${TMPDIR:-/tmp}/pc-third-party-gpu）
#   OUT_DIR           产物输出根目录（默认 <repo>/app/src/main）
#   RUSTUP_TOOLCHAIN  Rust 工具链名称（默认 stable）
#   CARGO_HOME        Cargo 缓存目录（默认 ${WORK_DIR}/.cargo-home）
#   MESON_BIN         meson 可执行文件（默认 meson）
#   NINJA_BIN         ninja 可执行文件（默认 ninja）
#   PYTHON3_BIN       python3 可执行文件（默认 python3）
#   PKG_CONFIG_BIN    pkg-config 可执行文件（默认 pkg-config）
# =============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
PATCH_DIR="$REPO_ROOT/third_party/patches"

NDK_DIR="${NDK_DIR:-${ANDROID_NDK_HOME:-}}"
if [[ -z "$NDK_DIR" || ! -d "$NDK_DIR/toolchains/llvm/prebuilt" ]]; then
  echo "ERROR: 请设置有效的 NDK_DIR 或 ANDROID_NDK_HOME" >&2
  exit 2
fi

HOST_TAG="$(ls "$NDK_DIR/toolchains/llvm/prebuilt" | head -n1)"
LLVM_BIN="$NDK_DIR/toolchains/llvm/prebuilt/$HOST_TAG/bin"
CLANG_C="$LLVM_BIN/aarch64-linux-android34-clang"
CLANG_CXX="$LLVM_BIN/aarch64-linux-android34-clang++"
LLVM_AR="$LLVM_BIN/llvm-ar"
LLVM_STRIP="$LLVM_BIN/llvm-strip"
LLVM_READELF="$LLVM_BIN/llvm-readelf"
LLVM_NM="$LLVM_BIN/llvm-nm"

WORK_DIR="${WORK_DIR:-${TMPDIR:-/tmp}/pc-third-party-gpu}"
OUT_DIR="${OUT_DIR:-$REPO_ROOT/app/src/main}"
RUSTUP_TOOLCHAIN="${RUSTUP_TOOLCHAIN:-stable}"
export CARGO_HOME="${CARGO_HOME:-$WORK_DIR/.cargo-home}"
MESON_BIN="${MESON_BIN:-meson}"
NINJA_BIN="${NINJA_BIN:-ninja}"
PYTHON3_BIN="${PYTHON3_BIN:-$(command -v python3)}"
PKG_CONFIG_BIN="${PKG_CONFIG_BIN:-$(command -v pkg-config)}"

# 上游开源仓库与固定提交（与 third_party/README.md 一致）
GFXSTREAM_URL="https://github.com/google/gfxstream.git"
GFXSTREAM_COMMIT="f2a035a1d2cbc05f77c235b4ea6654f0c2610ae5"
RUTABAGA_URL="https://github.com/crosvm/rutabaga_gfx.git"
RUTABAGA_COMMIT="481477db08f02c1067011393c43551ee469a5eee"
MESA_URL="https://gitlab.freedesktop.org/mesa/mesa.git"
MESA_COMMIT="fdf425f62482414d8de33b623f2519819b5cb6a0"

MAX_TOTAL_BYTES=31457280 # 30 MiB 体积红线

mkdir -p "$WORK_DIR/src" "$WORK_DIR/build" "$WORK_DIR/out/lib" "$WORK_DIR/out/stripped"

# 拉取指定提交并应用补丁（已拉取时仅重置并重新打补丁）
fetch_and_patch() {
  local name="$1" url="$2" commit="$3" patch="$4"
  local dir="$WORK_DIR/src/$name"
  if [[ ! -d "$dir/.git" ]]; then
    git init "$dir"
    git -C "$dir" remote add origin "$url"
  fi
  if ! git -C "$dir" cat-file -e "${commit}^{commit}" 2>/dev/null; then
    git -C "$dir" fetch --depth 1 origin "$commit"
  fi
  git -C "$dir" checkout -f "$commit"
  git -C "$dir" clean -fd
  git -C "$dir" apply "$patch"
}

echo "=== [1/5] 拉取上游固定提交并应用补丁 ==="
fetch_and_patch gfxstream "$GFXSTREAM_URL" "$GFXSTREAM_COMMIT" "$PATCH_DIR/gfxstream.patch"
fetch_and_patch rutabaga_gfx "$RUTABAGA_URL" "$RUTABAGA_COMMIT" "$PATCH_DIR/rutabaga_gfx.patch"
fetch_and_patch mesa "$MESA_URL" "$MESA_COMMIT" "$PATCH_DIR/mesa.patch"

echo "=== [2/5] 构建 libgfxstream_backend.so（Vulkan-only） ==="
GFX_CROSS="$WORK_DIR/gfxstream-android-arm64.cross"
cat > "$GFX_CROSS" <<EOF
[binaries]
c = '$CLANG_C'
cpp = '$CLANG_CXX'
ar = '$LLVM_AR'
strip = '$LLVM_STRIP'
pkg-config = '$PKG_CONFIG_BIN'

[built-in options]
c_args = ['-O2', '-mbranch-protection=standard', '-ffile-prefix-map=$WORK_DIR/src/gfxstream=third_party/gfxstream', '-ffile-prefix-map=$WORK_DIR=build']
cpp_args = ['-O2', '-mbranch-protection=standard', '-ffile-prefix-map=$WORK_DIR/src/gfxstream=third_party/gfxstream', '-ffile-prefix-map=$WORK_DIR=build']
c_link_args = ['-Wl,-z,max-page-size=16384', '-Wl,-z,common-page-size=16384', '-static-libstdc++']
cpp_link_args = ['-Wl,-z,max-page-size=16384', '-Wl,-z,common-page-size=16384', '-static-libstdc++']

[host_machine]
system = 'android'
cpu_family = 'aarch64'
cpu = 'armv8-a'
endian = 'little'
EOF

"$MESON_BIN" setup "$WORK_DIR/build/gfxstream" "$WORK_DIR/src/gfxstream" \
  --cross-file "$GFX_CROSS" \
  --wipe \
  -Dbuildtype=release \
  -Ddecoders=vulkan \
  -Dprefix="$WORK_DIR/out"
"$NINJA_BIN" -C "$WORK_DIR/build/gfxstream"
cp "$WORK_DIR/build/gfxstream/host/libgfxstream_backend.so" "$WORK_DIR/out/lib/libgfxstream_backend.so"
mkdir -p "$WORK_DIR/out/lib/pkgconfig"
if [[ -f "$WORK_DIR/build/gfxstream/meson-private/gfxstream_backend.pc" ]]; then
  cp "$WORK_DIR/build/gfxstream/meson-private/gfxstream_backend.pc" "$WORK_DIR/out/lib/pkgconfig/"
fi
"$LLVM_STRIP" -o "$WORK_DIR/out/stripped/libgfxstream_backend.so" "$WORK_DIR/build/gfxstream/host/libgfxstream_backend.so"

echo "=== [3/5] 构建 libphantom_kumquat.so（Rust cdylib） ==="
(
  cd "$WORK_DIR/src/rutabaga_gfx/kumquat/server"
  RUSTUP_TOOLCHAIN="$RUSTUP_TOOLCHAIN" \
  CC_aarch64_linux_android="$CLANG_C" \
  CXX_aarch64_linux_android="$CLANG_CXX" \
  AR_aarch64_linux_android="$LLVM_AR" \
  CARGO_TARGET_AARCH64_LINUX_ANDROID_LINKER="$CLANG_C" \
  PKG_CONFIG_PATH="$WORK_DIR/out/lib/pkgconfig" \
  PKG_CONFIG_ALLOW_CROSS=1 \
  LIBRARY_PATH="$WORK_DIR/out/lib" \
  RUSTFLAGS="-L $WORK_DIR/out/lib --remap-path-prefix=$WORK_DIR/src/rutabaga_gfx=third_party/rutabaga_gfx --remap-path-prefix=$CARGO_HOME=cargo_home --remap-path-prefix=$WORK_DIR=build -C link-arg=-Wl,-z,max-page-size=16384 -C link-arg=-Wl,-z,common-page-size=16384 -C link-arg=-Wl,-soname,libphantom_kumquat.so -C link-arg=-Wl,-rpath,\$ORIGIN" \
  cargo build --release --lib --target aarch64-linux-android --features gfxstream
)
"$LLVM_STRIP" -o "$WORK_DIR/out/stripped/libphantom_kumquat.so" \
  "$WORK_DIR/src/rutabaga_gfx/target/aarch64-linux-android/release/libphantom_kumquat.so"

echo "=== [4/5] 构建 libvulkan_gfxstream.so（Mesa headless + 静态 libdrm） ==="
MESA_CROSS="$WORK_DIR/mesa-android-arm64.cross"
cat > "$MESA_CROSS" <<EOF
[binaries]
python3 = '$PYTHON3_BIN'
c = '$CLANG_C'
cpp = '$CLANG_CXX'
ar = '$LLVM_AR'
strip = '$LLVM_STRIP'
pkg-config = '$PKG_CONFIG_BIN'
rust = ['rustc', '--target=aarch64-linux-android']
rust_ld = '$CLANG_C'

[built-in options]
c_args = ['-O2', '-mbranch-protection=standard', '-ffile-prefix-map=$WORK_DIR/src/mesa=third_party/mesa', '-ffile-prefix-map=$WORK_DIR=build']
cpp_args = ['-O2', '-mbranch-protection=standard', '-ffile-prefix-map=$WORK_DIR/src/mesa=third_party/mesa', '-ffile-prefix-map=$WORK_DIR=build']
c_link_args = ['-Wl,-z,max-page-size=16384', '-Wl,-z,common-page-size=16384', '-static-libstdc++']
cpp_link_args = ['-Wl,-z,max-page-size=16384', '-Wl,-z,common-page-size=16384', '-static-libstdc++']
rust_args = ['-C', 'link-arg=-Wl,-z,max-page-size=16384', '-C', 'link-arg=-Wl,-z,common-page-size=16384']

[host_machine]
system = 'android'
cpu_family = 'aarch64'
cpu = 'armv8-a'
endian = 'little'
EOF

"$MESON_BIN" setup "$WORK_DIR/build/mesa" "$WORK_DIR/src/mesa" \
  --cross-file "$MESA_CROSS" \
  --wipe \
  -Dbuildtype=release \
  -Dgallium-drivers= \
  -Dvulkan-drivers=gfxstream \
  -Dvirtgpu_kumquat=true \
  -Dplatforms= \
  -Dopengl=false \
  -Dgles1=disabled \
  -Dgles2=disabled \
  -Degl=disabled \
  -Dglx=disabled \
  -Dallow-fallback-for=libdrm \
  -Dlibdrm:default_library=static
"$NINJA_BIN" -C "$WORK_DIR/build/mesa" src/gfxstream/guest/vulkan/libvulkan_gfxstream.so
"$LLVM_STRIP" -o "$WORK_DIR/out/stripped/libvulkan_gfxstream.so" \
  "$WORK_DIR/build/mesa/src/gfxstream/guest/vulkan/libvulkan_gfxstream.so"

echo "=== [5/5] 审计对齐、导出符号、路径泄露与体积 ==="
TOTAL=0
check_so() {
  local name="$1"
  shift
  local f="$WORK_DIR/out/stripped/$name"
  local sz
  sz="$(wc -c < "$f" | tr -dc '0-9')"
  TOTAL=$((TOTAL + sz))
  local aligns
  aligns="$("$LLVM_READELF" -lW "$f" | awk '$1=="LOAD"{print $NF}' | sort -u | tr '\n' ' ')"
  if [[ "$aligns" != "0x4000 " ]]; then
    echo "FAIL: $name LOAD Align=[$aligns] != 0x4000" >&2
    exit 1
  fi
  local leaks leak_pat
  leak_pat="$(printf '/%s/|/%s/|/%s/|/%s/' 'Users' 'workspace' 'home' 'cursor')"
  leaks="$(strings "$f" | grep -cE "$leak_pat" || true)"
  if [[ "$leaks" -ne 0 ]]; then
    echo "FAIL: $name 检测到 $leaks 处本机路径字符串" >&2
    exit 1
  fi
  local sym
  for sym in "$@"; do
    if ! "$LLVM_NM" -D "$f" | grep -q " T ${sym}$"; then
      echo "FAIL: $name 缺少导出符号 $sym" >&2
      exit 1
    fi
  done
  local sha
  sha="$(shasum -a 256 "$f" 2>/dev/null | awk '{print $1}' || sha256sum "$f" | awk '{print $1}')"
  echo "OK  $name  bytes=$sz  align=0x4000  leaks=0  sha256=$sha"
  "$LLVM_READELF" -d "$f" | grep NEEDED | sed 's/^/    /'
}

check_so libgfxstream_backend.so stream_renderer_init gfxstream_pc_copy_guest_image_to_ahb gfxstream_pc_release_ahb_cache
check_so libphantom_kumquat.so pc_kumquat_start pc_kumquat_stop
check_so libvulkan_gfxstream.so vk_icdGetInstanceProcAddr gfxstream_vk_get_host_image_handle

echo "TOTAL_BYTES=$TOTAL (limit=$MAX_TOTAL_BYTES)"
if (( TOTAL > MAX_TOTAL_BYTES )); then
  echo "FAIL: 总体积超出 30 MiB 上限" >&2
  exit 1
fi

mkdir -p "$OUT_DIR/jniLibs/arm64-v8a" "$OUT_DIR/assets"
cp "$WORK_DIR/out/stripped/libgfxstream_backend.so" "$OUT_DIR/jniLibs/arm64-v8a/libgfxstream_backend.so"
cp "$WORK_DIR/out/stripped/libphantom_kumquat.so" "$OUT_DIR/jniLibs/arm64-v8a/libphantom_kumquat.so"
cp "$WORK_DIR/out/stripped/libvulkan_gfxstream.so" "$OUT_DIR/assets/libvulkan_gfxstream.so"
chmod 755 "$OUT_DIR/jniLibs/arm64-v8a/libgfxstream_backend.so" \
          "$OUT_DIR/jniLibs/arm64-v8a/libphantom_kumquat.so" \
          "$OUT_DIR/assets/libvulkan_gfxstream.so"
echo "BUILD_THIRD_PARTY_GPU_PASS"
