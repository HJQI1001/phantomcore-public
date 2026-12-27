# tools/ac/ac_common.sh —— 开发侧验收脚本公共函数（被 ac01~ac08 source）
# 证据写入 evidence/AC-0x/（可用 EVIDENCE_ROOT 覆盖）。
PKG="${PKG:-io.github.shtouq.phantomcore}"
AC_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$AC_DIR/../.." && pwd)"
EVIDENCE_ROOT="${EVIDENCE_ROOT:-$REPO/evidence}"
ADB="${ADB_BIN:-adb}"
adb_s() { if [ -n "${ADB_SERIAL:-}" ]; then "$ADB" -s "$ADB_SERIAL" "$@"; else "$ADB" "$@"; fi; }
run_as() { adb_s shell "run-as $PKG sh -c $(printf '%q' "$1")" </dev/null 2>&1 | tr -d '\r'; }
shell_c() { adb_s shell "$1" </dev/null 2>&1 | tr -d '\r'; }
# gsh <guest 命令>：经 tools/ac/gsh.sh，返回 Guest 退出码
gsh() { PKG="$PKG" bash "$AC_DIR/gsh.sh" "$1" </dev/null 2>&1; }
init_pid() { run_as 'cat files/run/pids.json' | grep -oE '"init_pid"[: ]*[0-9]+' | grep -oE '[0-9]+$' | head -n1; }
binderd_pid() { run_as 'cat files/run/pids.json' | grep -oE '"binderd_pid"[: ]*[0-9]+' | grep -oE '[0-9]+$' | head -n1; }
start_app() { adb_s shell am start -n "$PKG/.MainActivity" --ez autostart true </dev/null >/dev/null 2>&1; }
stop_app() { adb_s shell am force-stop "$PKG" </dev/null >/dev/null 2>&1; }
meta() {
  local d="$1"
  {
    echo "model=$(shell_c 'getprop ro.product.model')"
    echo "soc=$(shell_c 'getprop ro.soc.model')"
    echo "fingerprint=$(shell_c 'getprop ro.build.fingerprint')"
    echo "git_head=$(git -C "$REPO" rev-parse HEAD 2>/dev/null)"
    echo "date=$(TZ=Asia/Shanghai date '+%F %T %z')"
  } > "$d/meta.txt"
}
evdir() { local d="$EVIDENCE_ROOT/$1"; mkdir -p "$d"; echo "$d"; }
