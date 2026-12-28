#!/usr/bin/env bash
set -euo pipefail
W=${1:-image-work}; P=io.github.shtouq.phantomcore
if [ ! -f "$W/rootfs.tar.zst.sha256" ]; then
  cat >&2 <<EOF
ERROR: 缺少校验文件：$W/rootfs.tar.zst.sha256
请在目录 "$W" 内先核对 rootfs.tar.zst 的 SHA-256 是否等于发布记录值：
  6fefa86b61af34f1242cf4a5916a77fe3fc3a2b002c2141a7159ba22b4eb936a
核对一致后，生成校验文件再重试：
  Linux: cd "$W" && sha256sum rootfs.tar.zst > rootfs.tar.zst.sha256
  macOS: cd "$W" && shasum -a 256 rootfs.tar.zst > rootfs.tar.zst.sha256
EOF
  exit 2
fi
(cd "$W" && sha256sum -c rootfs.tar.zst.sha256)
adb shell "run-as $P sh -c 'rm -rf files/guest && mkdir -p files/guest/rootfs'"
zstd -dc "$W/rootfs.tar.zst" | adb exec-in run-as $P tar -xf - -C files/guest/rootfs
adb exec-in run-as $P sh -c 'cat > files/guest/rootfs.files.sha256' < "$W/rootfs.files.sha256"
if [ -f "$W/rootfs.profile" ]; then
  adb exec-in run-as $P sh -c 'cat > files/guest/rootfs.profile' < "$W/rootfs.profile"
fi
if [ -f "$W/rootfs.required" ]; then
  adb exec-in run-as $P sh -c 'cat > files/guest/rootfs.required' < "$W/rootfs.required"
fi
adb shell "run-as $P sh -c 'cd files/guest/rootfs && sha256sum -c ../rootfs.files.sha256 | grep -v \": OK\$\" | head'"
