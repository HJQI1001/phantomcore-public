#!/usr/bin/env bash
# =============================================================================
# tools/ac/gsh.sh —— Guest 命令入口（架构 6.2）
# 用法：PKG=<包名> [ADB_SERIAL=<序列号>] [ADB_BIN=adb] bash tools/ac/gsh.sh "<一整条 Guest 命令>"
#   stdin 不使用（QA 以 /dev/null 调用）。
# 流程：
#   1. 本次调用生成 16 字节随机 nonce（32 个十六进制字符）。
#   2. 把命令原文经 adb 写入 App 私有目录 files/run/gsh/cmd_<nonce>（不经 shell 二次解析，引号原样保留）。
#   3. 经 run-as 执行 nativeLibraryDir/libphantom_init.so --ctl-exec，由监督进程通过 ctl.sock
#      把命令交给 Guest sh 以子 shell 执行，收集输出直到结束标记，并带回 Guest 退出码。
# 输出（stdout，stderr 合并）：
#   <Guest 命令的 stdout+stderr 原文>
#   [gsh] nonce=<32位hex> rc=<Guest 退出码>
# 退出码：
#   = Guest 命令的退出码；
#   入口自身失败时为 125，并输出以 "GSH_ERROR:" 开头的行（参数个数错误为 2）。
# =============================================================================
set -u
PKG="${PKG:-io.github.shtouq.phantomcore}"
ADB="${ADB_BIN:-adb}"

if [ "$#" -ne 1 ]; then
  echo "GSH_ERROR: usage: gsh.sh \"<guest command>\" (exactly one argument)"
  exit 2
fi
CMD="$1"
if ! command -v "$ADB" >/dev/null 2>&1; then
  echo "GSH_ERROR: adb not found ($ADB)"
  exit 125
fi

adb_s() {
  if [ -n "${ADB_SERIAL:-}" ]; then "$ADB" -s "$ADB_SERIAL" "$@"; else "$ADB" "$@"; fi
}

NONCE="$(od -An -N16 -tx1 /dev/urandom 2>/dev/null | tr -d ' \n')"
if [ "${#NONCE}" -ne 32 ]; then
  echo "GSH_ERROR: cannot generate nonce"
  exit 125
fi
ENDLINE="[gsh] nonce=$NONCE rc=125"

# 定位 nativeLibraryDir（按耗时从低到高）：
#   1. pm path 推导 <apk 目录>/lib/arm64
#   2. files/run/pids.json 的 init_pid -> /proc/<init_pid>/exe（或 maps）所在目录
#   3. 以上都失败时才回落遍历 /proc/[0-9]*（Android 上 PID 靠后时每次要 10-17s）
nlib_ok() {
  [ -n "$1" ] && adb_s shell "run-as $PKG test -x '$1/libphantom_init.so'" </dev/null >/dev/null 2>&1
}
NLIB=""
APKPATH="$(adb_s shell "pm path $PKG" </dev/null 2>/dev/null | tr -d '\r' | sed -n 's/^package://p' | head -n1)"
if [ -n "$APKPATH" ]; then
  CAND="${APKPATH%/*}/lib/arm64"
  if nlib_ok "$CAND"; then NLIB="$CAND"; fi
fi
if [ -z "$NLIB" ]; then
  INIT_PID="$(adb_s shell "run-as $PKG cat files/run/pids.json" </dev/null 2>/dev/null | tr -d '\r' | sed -n 's/.*"init_pid"[: ]*\([0-9][0-9]*\).*/\1/p' | head -n1)"
  case "$INIT_PID" in
    ''|*[!0-9]*) ;;
    *)
      CAND="$(adb_s shell "run-as $PKG sh -c 'e=\$(readlink /proc/$INIT_PID/exe 2>/dev/null); e=\${e% (deleted)}; case \"\$e\" in *libphantom_init.so) dirname \"\$e\";; *) sed -n \"s|.*[[:space:]]\\(/[^[:space:]]*libphantom_init\\.so\\)$|\\1|p\" /proc/$INIT_PID/maps 2>/dev/null | head -n1 | while read -r m; do dirname \"\$m\"; done;; esac'" </dev/null 2>/dev/null | tr -d '\r' | head -n1)"
      if nlib_ok "$CAND"; then NLIB="$CAND"; fi
      ;;
  esac
fi
if [ -z "$NLIB" ]; then
  CAND="$(adb_s shell "run-as $PKG sh -c 'for p in /proc/[0-9]*; do e=\$(readlink \$p/exe 2>/dev/null); case \"\$e\" in *libphantom_init.so) dirname \"\$e\"; break;; esac; done'" </dev/null 2>/dev/null | tr -d '\r' | head -n1)"
  if nlib_ok "$CAND"; then NLIB="$CAND"; fi
fi
if [ -z "$NLIB" ] || ! adb_s shell "run-as $PKG test -x '$NLIB/libphantom_init.so'" </dev/null >/dev/null 2>&1; then
  echo "GSH_ERROR: libphantom_init.so not found for $PKG (nativeLibraryDir=${NLIB:-none}; device offline?)"
  echo "$ENDLINE"
  exit 125
fi

CMDFILE="files/run/gsh/cmd_$NONCE"
adb_s shell "run-as $PKG mkdir -p files/run/gsh" </dev/null >/dev/null 2>&1
if ! printf '%s\n' "$CMD" | adb_s shell "run-as $PKG sh -c 'cat > $CMDFILE'" >/dev/null 2>&1; then
  echo "GSH_ERROR: cannot write command file $CMDFILE (is $PKG debuggable and installed?)"
  echo "$ENDLINE"
  exit 125
fi

OUT="$(adb_s shell "run-as $PKG '$NLIB/libphantom_init.so' --ctl-exec --files=files --cmd-file=$CMDFILE --nonce=$NONCE" </dev/null 2>&1)"
RC=$?
OUT="$(printf '%s' "$OUT" | tr -d '\r')"
[ -n "$OUT" ] && printf '%s\n' "$OUT"

if ! printf '%s\n' "$OUT" | grep -q "^\[gsh\] nonce=$NONCE "; then
  # 客户端没有给出 nonce 行：入口失败（run-as 失败、客户端无法启动等）
  adb_s shell "run-as $PKG rm -f $CMDFILE" </dev/null >/dev/null 2>&1
  echo "GSH_ERROR: ctl client did not complete (adb rc=$RC)"
  echo "$ENDLINE"
  exit 125
fi
if printf '%s\n' "$OUT" | grep -q '^GSH_ERROR:'; then
  exit 125
fi
exit "$RC"
