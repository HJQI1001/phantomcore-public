#!/usr/bin/env bash
# PhantomCore M3-2e P2-3: 严格归档未 strip 的 RelWithDebInfo 原生符号包（零静默回退）
# 用法：bash tools/archive_symbols.sh <short_sha> <cxx_root_or_flat_dir> <out_tar_zst> [max_bytes]
set -euo pipefail

if [ "$#" -lt 3 ] || [ "$#" -gt 4 ]; then
  echo "USAGE: $0 <short_sha> <cxx_root_or_flat_dir> <out_tar_zst> [max_bytes]" >&2
  exit 2
fi

SHORT_SHA="$1"
SRC_ROOT="$2"
OUT_TAR="$3"
MAX_BYTES="${4:-268435456}"

if ! printf '%s' "$SHORT_SHA" | grep -qE '^[0-9a-f]{7,40}$'; then
  echo "ERROR: invalid short sha: $SHORT_SHA" >&2
  exit 2
fi

if [ ! -d "$SRC_ROOT" ]; then
  echo "ERROR: source directory not found: $SRC_ROOT" >&2
  exit 1
fi

READELF=""
for cand in llvm-readelf readelf \
  "${ANDROID_NDK_HOME:-/nonexistent}/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-readelf" \
  "${ANDROID_NDK_HOME:-/nonexistent}/toolchains/llvm/prebuilt/darwin-x86_64/bin/llvm-readelf" \
  "${ANDROID_HOME:-/nonexistent}/ndk/30.0.16248370/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-readelf" \
  "${ANDROID_HOME:-/nonexistent}/ndk/30.0.16248370/toolchains/llvm/prebuilt/darwin-x86_64/bin/llvm-readelf"; do
  if [ -x "$cand" ] || command -v "$cand" >/dev/null 2>&1; then
    READELF="$cand"
    break
  fi
done
if [ -z "$READELF" ]; then
  echo "ERROR: llvm-readelf/readelf not found" >&2
  exit 1
fi

SYM_DIR="$(mktemp -d)"
trap 'rm -rf "$SYM_DIR"' EXIT

# 优先匹配 RelWithDebInfo 构建对象目录；仅当无子目录匹配时扫描根目录直属 .so（供负例测试）
FOUND_LIST="$(mktemp)"
trap 'rm -rf "$SYM_DIR" "$FOUND_LIST"' EXIT

find "$SRC_ROOT" -type f -name '*.so' -path '*/RelWithDebInfo/*/obj/arm64-v8a/*' | sort > "$FOUND_LIST"
if [ ! -s "$FOUND_LIST" ]; then
  find "$SRC_ROOT" -maxdepth 1 -type f -name '*.so' | sort > "$FOUND_LIST"
fi

COUNT=0
while IFS= read -r so; do
  [ -n "$so" ] || continue
  COUNT=$((COUNT + 1))
  base="$(basename "$so")"
  if [ -e "$SYM_DIR/$base" ]; then
    echo "ERROR: duplicate symbol library basename: $base ($so)" >&2
    exit 1
  fi
  SECS="$("$READELF" -S "$so" 2>/dev/null || true)"
  if ! printf '%s\n' "$SECS" | grep -q '\.debug_info' || ! printf '%s\n' "$SECS" | grep -q '\.debug_line'; then
    echo "ERROR: stripped native library rejected (missing .debug_info/.debug_line): $so" >&2
    exit 1
  fi
  cp "$so" "$SYM_DIR/$base"
done < "$FOUND_LIST"

if [ "$COUNT" -eq 0 ]; then
  echo "ERROR: no unstripped RelWithDebInfo arm64-v8a .so files found under $SRC_ROOT" >&2
  exit 1
fi

echo "Verified $COUNT unstripped .so files for ${SHORT_SHA}:"
ls -lh "$SYM_DIR"

mkdir -p "$(dirname "$OUT_TAR")"
tar -C "$SYM_DIR" -cf - . | zstd -19 -q -f -o "$OUT_TAR"
SIZE_BYTES="$(wc -c < "$OUT_TAR" | tr -d ' ')"
echo "Archive size: ${SIZE_BYTES} bytes (limit: ${MAX_BYTES})"
if [ "$SIZE_BYTES" -gt "$MAX_BYTES" ]; then
  rm -f "$OUT_TAR"
  echo "ERROR: symbol archive exceeds size limit (${SIZE_BYTES} > ${MAX_BYTES})" >&2
  exit 1
fi

if command -v sha256sum >/dev/null 2>&1; then
  sha256sum "$OUT_TAR" > "${OUT_TAR}.sha256"
else
  shasum -a 256 "$OUT_TAR" > "${OUT_TAR}.sha256"
fi
echo "ARCHIVE_OK: $OUT_TAR (${SIZE_BYTES} B, ${COUNT} files)"
