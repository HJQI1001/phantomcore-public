#!/usr/bin/env bash
# =============================================================================
# tools/build_gvisor.sh —— 可复现构建 PhantomCore 可选 gVisor systrap 后端（Android arm64）
# 用法：
#   bash tools/build_gvisor.sh
# 可选环境变量：
#   GVISOR_SRC_DIR  本地未改动上游 git 仓库路径（只读提取固定提交，不修改原目录）
#   OUT_PATH        输出文件（默认 <repo>/app/src/main/jniLibs/arm64-v8a/libphantom_gvisor.so）
#   GO_BIN          go 可执行文件（默认 go）
# =============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
PATCH_FILE="$REPO_ROOT/third_party/patches/gvisor.patch"
RUNNER_SRC="$REPO_ROOT/third_party/gvisor_runner/main.go"
OUT_PATH="${OUT_PATH:-$REPO_ROOT/app/src/main/jniLibs/arm64-v8a/libphantom_gvisor.so}"
GO_BIN="${GO_BIN:-$(command -v go || true)}"

GVISOR_URL="https://github.com/google/gvisor.git"
GVISOR_COMMIT="07529b78c8cbbf55439a6362d2fa3863cce2a241"
MAX_BYTES=36700160 # 35 MiB 体积红线

if [[ -z "$GO_BIN" || ! -x "$GO_BIN" ]]; then
  echo "ERROR: 未找到 go 工具链，请安装 Go 或设置 GO_BIN" >&2
  exit 2
fi
if [[ ! -f "$PATCH_FILE" || ! -f "$RUNNER_SRC" ]]; then
  echo "ERROR: 缺少补丁或 runner 源码" >&2
  exit 2
fi

WORK_DIR="${TMPDIR:-/tmp}/pc-gvisor-build-$$-$(date +%s)"
umask 077
mkdir "$WORK_DIR"
cleanup() { rm -rf "$WORK_DIR"; }
trap cleanup EXIT

SRC_WORK="$WORK_DIR/gvisor"
mkdir -p "$SRC_WORK"

echo "=== [1/4] 提取未修改上游固定提交 $GVISOR_COMMIT ==="
if [[ -n "${GVISOR_SRC_DIR:-}" && -d "$GVISOR_SRC_DIR/.git" ]]; then
  git -C "$GVISOR_SRC_DIR" cat-file -e "${GVISOR_COMMIT}^{commit}"
  git -C "$GVISOR_SRC_DIR" archive "$GVISOR_COMMIT" | tar -x -C "$SRC_WORK"
  git -C "$SRC_WORK" init -q
else
  git init -q "$SRC_WORK"
  git -C "$SRC_WORK" remote add origin "$GVISOR_URL"
  git -C "$SRC_WORK" fetch --depth 1 origin "$GVISOR_COMMIT"
  git -C "$SRC_WORK" checkout -q --detach "$GVISOR_COMMIT"
fi

echo "=== [2/4] 应用补丁并适配本地 Go 补丁版本声明 ==="
git -C "$SRC_WORK" apply --check "$PATCH_FILE"
git -C "$SRC_WORK" apply "$PATCH_FILE"

python3 - "$SRC_WORK/go.mod" "$GO_BIN" <<'PY'
import re, subprocess, sys
gomod_path, go_bin = sys.argv[1], sys.argv[2]
gov = subprocess.check_output([go_bin, "env", "GOVERSION"], text=True).strip()
m = re.match(r"go(\d+)\.(\d+)(?:\.(\d+))?", gov)
if not m:
    sys.exit(0)
loc = (int(m.group(1)), int(m.group(2)), int(m.group(3) or 0))
text = open(gomod_path, "r", encoding="utf-8").read()
def repl(match):
    req = (int(match.group(1)), int(match.group(2)), int(match.group(3) or 0))
    if loc < req and loc[:2] == req[:2]:
        return f"go {loc[0]}.{loc[1]}.{loc[2]}"
    return match.group(0)
new_text = re.sub(r"^go\s+(\d+)\.(\d+)(?:\.(\d+))?$", repl, text, count=1, flags=re.M)
if new_text != text:
    open(gomod_path, "w", encoding="utf-8").write(new_text)
    print(f"go.mod normalized for local toolchain {gov}")
PY

mkdir -p "$SRC_WORK/cmd/pc_gvisor"
cp "$RUNNER_SRC" "$SRC_WORK/cmd/pc_gvisor/main.go"

echo "=== [3/4] 交叉编译 Android arm64 libphantom_gvisor.so ==="
mkdir -p "$(dirname "$OUT_PATH")"
(
  cd "$SRC_WORK"
  GOOS=linux GOARCH=arm64 CGO_ENABLED=0 GOTOOLCHAIN=local \
    "$GO_BIN" build -trimpath -ldflags="-s -w -R 16384" -o "$OUT_PATH" ./cmd/pc_gvisor
)
chmod 755 "$OUT_PATH"

echo "=== [4/4] 审计体积、16KB 对齐与路径泄露 ==="
SZ="$(wc -c < "$OUT_PATH" | tr -dc '0-9')"
if (( SZ > MAX_BYTES )); then
  echo "FAIL: libphantom_gvisor.so 体积 $SZ 超出 35 MiB ($MAX_BYTES)" >&2
  exit 1
fi
bash "$REPO_ROOT/tools/check_align.sh" "$OUT_PATH"
LEAK_PAT="$(printf '/%s/|/%s/|/%s/|/%s/' 'Users' 'workspace' 'home' 'cursor')"
LEAKS="$(strings "$OUT_PATH" | grep -cE "$LEAK_PAT" || true)"
if [[ "$LEAKS" -ne 0 ]]; then
  echo "FAIL: libphantom_gvisor.so 检测到 $LEAKS 处本机路径字符串" >&2
  exit 1
fi
SHA="$(shasum -a 256 "$OUT_PATH" 2>/dev/null | awk '{print $1}' || sha256sum "$OUT_PATH" | awk '{print $1}')"
echo "OK  libphantom_gvisor.so  bytes=$SZ  leaks=0  sha256=$SHA"
echo "BUILD_GVISOR_PASS"
