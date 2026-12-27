#!/usr/bin/env bash
# =============================================================================
# common.sh —— PhantomCore Phase 1 独立验收套件公共函数库
# 角色：测试 shtouq（第 4 环 独立验收）
# 基准：docs/PHASE1_PRD.md v1.1 第 5 节 AC-01~AC-08；docs/PHASE1_ARCH.md 第 4 节、6.2、6.3
# 原则：不信任开发自报，全部经 adb / run-as / /proc / logcat / dumpsys / readelf / 静态扫描独立复核。
# 本文件只被 source，不单独执行；所有写入只落在 EVIDENCE_ROOT（默认 ~/phantomcore-qa/evidence）。
# =============================================================================
set -euo pipefail

# ---------- 可覆盖环境变量 ----------
QA_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export QA_DIR
export PKG="${PKG:-io.github.shtouq.phantomcore}"          # 宿主包名（ARCH 6.2 锁定）
export REPO="${REPO:-$(cd "$QA_DIR/../.." && pwd)}"        # 源码仓库（只读使用，由脚本位置推导）
export APK="${APK:-}"                                      # 验收 APK 路径；为空时自动在仓库构建产物里找
export EVIDENCE_ROOT="${EVIDENCE_ROOT:-$HOME/phantomcore-qa/evidence}"
export ADB_SERIAL="${ADB_SERIAL:-}"                        # 多设备时指定序列号
export MAIN_ACTIVITY="${MAIN_ACTIVITY:-.MainActivity}"     # 启动 Activity

# ADB_BIN：adb 可执行文件。优先级：显式 ADB_BIN > PATH 中的 adb > macOS Homebrew / Android SDK 常见路径
if [[ -z "${ADB_BIN:-}" ]]; then
  if command -v adb >/dev/null 2>&1; then
    ADB_BIN="$(command -v adb)"
  else
    for c in /opt/homebrew/bin/adb /usr/local/bin/adb "$HOME/Library/Android/sdk/platform-tools/adb" "${ANDROID_HOME:-/nonexistent}/platform-tools/adb"; do
      if [[ -x "$c" ]]; then ADB_BIN="$c"; break; fi
    done
  fi
fi
export ADB_BIN="${ADB_BIN:-}"

# 当前验收项与证据目录（由 init_evidence 设置）
AC_ID=""
EVDIR=""
QA_FAILS=0
QA_BLOCKS=0
QA_CHECKS=0

# ---------- 日志 ----------
ts_now() { TZ=Asia/Shanghai date '+%F %T %z'; }
log()  { printf '[%s] %s\n' "$(ts_now)" "$*" >&2; }

# ---------- adb 封装 ----------
# adb_cmd <adb 参数...>：自动带 -s 序列号
adb_cmd() {
  if [[ -n "$ADB_SERIAL" ]]; then
    "$ADB_BIN" -s "$ADB_SERIAL" "$@"
  else
    "$ADB_BIN" "$@"
  fi
}

# shell_cmd <命令字符串>：在设备 shell 执行，去掉 \r
shell_cmd() {
  adb_cmd shell "$1" </dev/null 2>&1 | tr -d '\r'
}

# run_as <命令字符串>：以宿主 App 身份执行（PRD 通用规则：/proc 核验统一经 run-as）
# 命令在 App 数据目录下执行，可用 files/... 相对路径
run_as() {
  adb_cmd shell "run-as $PKG sh -c $(printf '%q' "$1")" </dev/null 2>&1 | tr -d '\r'
}

# ---------- Guest 命令 ----------
# gsh_cmd <guest 命令>：经开发交付的 tools/ac/gsh.sh 在 Guest 命令行执行
# 若 gsh.sh 不存在：设置 GSH_FALLBACK=1 时尝试 QA 备用通道（非标准接口，结果标 REVIEW）；否则明确报错
gsh_cmd() {
  local gsh="$REPO/tools/ac/gsh.sh"
  if [[ -f "$gsh" ]]; then
    PKG="$PKG" ADB_SERIAL="$ADB_SERIAL" bash "$gsh" "$1" </dev/null 2>&1 | tr -d '\r'
    return "${PIPESTATUS[0]}"
  fi
  if [[ "${GSH_FALLBACK:-0}" == "1" ]]; then
    log "警告：缺少 ${gsh}，使用 QA 备用通道（非 ARCH 约定接口，结论需人工复核）"
    gsh_fallback "$1"
    return $?
  fi
  echo "GSH_MISSING: 未找到 ${gsh}（ARCH 6.2 约定的 Guest 命令入口）。如需尝试备用通道请设置 GSH_FALLBACK=1" >&2
  return 127
}

# 备用通道（假设，非约定）：把命令写入 files/run/qa_stdin，读取 files/logs/guest.log 新增部分
gsh_fallback() {
  local cmd="$1" before cur last stable=0 waited=0 timeout="${GSH_TIMEOUT:-60}"
  before="$(run_as 'wc -c < files/logs/guest.log 2>/dev/null' | tr -dc '0-9')"; before="${before:-0}"
  printf '%s\n' "$cmd" | adb_cmd shell "run-as $PKG sh -c 'cat > files/run/qa_stdin'" >/dev/null 2>&1 || true
  last="$before"
  while (( waited < timeout )); do
    sleep 1; waited=$((waited+1))
    cur="$(run_as 'wc -c < files/logs/guest.log 2>/dev/null' | tr -dc '0-9')"; cur="${cur:-0}"
    if [[ "$cur" != "$before" && "$cur" == "$last" ]]; then
      stable=$((stable+1)); (( stable >= 2 )) && break
    else
      stable=0
    fi
    last="$cur"
  done
  run_as "tail -c +$((before+1)) files/logs/guest.log 2>/dev/null"
}

# gsh_available：gsh 入口是否可用
gsh_available() { [[ -f "$REPO/tools/ac/gsh.sh" || "${GSH_FALLBACK:-0}" == "1" ]]; }

# ---------- 证据目录与元信息 ----------
# init_evidence <AC>：创建 evidence/<AC>/，并把本脚本输出同步写入 run.log
init_evidence() {
  AC_ID="$1"
  EVDIR="$EVIDENCE_ROOT/$AC_ID"
  mkdir -p "$EVDIR"
  : > "$EVDIR/checks.tsv"
  exec > >(tee "$EVDIR/run.log") 2>&1
  log "===== $AC_ID 开始，证据目录：$EVDIR ====="
}

# sha256_of <文件>：输出 SHA-256（兼容 Linux sha256sum 与 macOS shasum）
sha256_of() {
  if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | awk '{print $1}'
  else shasum -a 256 "$1" | awk '{print $1}'; fi
}

# now_epoch：当前时间（秒，带小数）；用 python3，避免 macOS date 不支持 %N
now_epoch() { python3 -c 'import time; print("%.3f" % time.time())'; }

# elapsed_since <起始秒>：距起始的秒数（保留 2 位）
elapsed_since() { python3 -c 'import time,sys; print("%.2f" % (time.time() - float(sys.argv[1])))' "$1"; }

# gt_num <a> <b>：a > b 返回 0
gt_num() { python3 -c 'import sys; sys.exit(0 if float(sys.argv[1]) > float(sys.argv[2]) else 1)' "$1" "$2"; }
# le_num <a> <b>：a <= b 返回 0
le_num() { python3 -c 'import sys; sys.exit(0 if float(sys.argv[1]) <= float(sys.argv[2]) else 1)' "$1" "$2"; }

# file_size <文件>：字节数（兼容 Linux stat -c 与 macOS stat -f）
file_size() { stat -c %s "$1" 2>/dev/null || stat -f %z "$1" 2>/dev/null || echo 0; }

# run_with_timeout <秒> <命令...>：兼容无 timeout 命令的 macOS
run_with_timeout() {
  local secs="$1"; shift
  if command -v timeout >/dev/null 2>&1; then timeout "$secs" "$@"
  elif command -v gtimeout >/dev/null 2>&1; then gtimeout "$secs" "$@"
  else
    "$@" &
    local pid=$! waited=0
    while kill -0 "$pid" 2>/dev/null; do
      if (( waited >= secs )); then kill "$pid" 2>/dev/null || true; wait "$pid" 2>/dev/null || true; return 124; fi
      sleep 1; waited=$((waited+1))
    done
    wait "$pid"
  fi
}

# find_apk：定位验收 APK（显式 APK 优先；否则在仓库构建产物中找最新）
find_apk() {
  if [[ -n "$APK" && -f "$APK" ]]; then printf '%s\n' "$APK"; return 0; fi
  local f
  f="$(find "$REPO/app/build/outputs" -type f -name '*.apk' -exec ls -t {} + 2>/dev/null | head -n1 || true)"
  [[ -n "$f" ]] && printf '%s\n' "$f"
  return 0
}

# collect_meta <dir>：记录设备、系统、页大小、APK 哈希、git HEAD、UTC+8 时间（ARCH 6.2 公共前置）
collect_meta() {
  local d="$1" apk sha head p
  apk="$(find_apk || true)"
  if [[ -n "$apk" ]]; then sha="$(sha256_of "$apk")"; else apk="(未找到)"; sha="(无)"; fi
  head="$(git -C "$REPO" rev-parse HEAD 2>/dev/null || echo '(非 git 仓库)')"
  {
    echo "qa_item=$AC_ID"
    echo "time_utc8=$(ts_now)"
    echo "pkg=$PKG"
    echo "adb_serial=${ADB_SERIAL:-<default>}"
    echo "adb_bin=${ADB_BIN:-<未找到>}"
    if [[ -n "$ADB_BIN" && -x "$ADB_BIN" ]] && [[ "$(adb_cmd get-state 2>/dev/null | tr -d '\r')" == "device" ]]; then
      echo "ro.product.model=$(shell_cmd 'getprop ro.product.model' || true)"
      echo "ro.soc.model=$(shell_cmd 'getprop ro.soc.model' || true)"
      echo "ro.build.fingerprint=$(shell_cmd 'getprop ro.build.fingerprint' || true)"
      echo "ro.build.version.release=$(shell_cmd 'getprop ro.build.version.release' || true)"
      echo "ro.build.version.sdk=$(shell_cmd 'getprop ro.build.version.sdk' || true)"
      echo "PAGE_SIZE=$(shell_cmd 'getconf PAGE_SIZE' || true)" # PC_ALLOW: QA 采集设备实际页大小
      echo "kernel=$(shell_cmd 'uname -r' || true)"
      # 已安装 APK 的哈希（与本地 APK 对照，防止装的不是交付包）
      p="$(shell_cmd "pm path $PKG" | sed -n 's/^package://p' | head -n1 || true)"
      echo "installed_apk_path=${p:-<未安装>}"
      if [[ -n "$p" ]]; then
        echo "installed_apk_sha256=$(shell_cmd "sha256sum '$p'" | awk '{print $1}')"
      fi
    else
      echo "adb=不可用或设备不在线"
    fi
    echo "local_apk=$apk"
    echo "local_apk_sha256=$sha"
    echo "repo=$REPO"
    echo "git_HEAD=$head"
    echo "git_status_short_begin"
    git -C "$REPO" status -s 2>/dev/null || true
    echo "git_status_short_end"
  } > "$d/meta.txt"
  # 机型核对：ARCH Step 0，若为骁龙 695（印度版 Z6）需停下找 Owner
  if grep -qiE 'SM6375|695' "$d/meta.txt"; then
    log "警告：SoC 疑似骁龙 695（ARCH Step 0：停下找 Owner 拍板）"
  fi
}

# ---------- 前置检查 ----------
# check_prereqs：adb 可用、设备在线、adb shell 非 root、包已安装、run-as 可用且非 uid 0
# 返回 0 通过；非 0 表示前置不满足（调用方应记 BLOCKED，不得判 PASS）
check_prereqs() {
  local ok=0 st idline raline
  if [[ -z "$ADB_BIN" || ! -x "$ADB_BIN" ]]; then
    log "前置失败：找不到 adb（可设置 ADB_BIN=/opt/homebrew/bin/adb）"; return 2
  fi
  st="$(adb_cmd get-state 2>&1 | tr -d '\r' || true)"
  if [[ "$st" != "device" ]]; then
    log "前置失败：设备不在线（adb get-state => ${st}）"; return 2
  fi
  idline="$(shell_cmd 'id' || true)"
  echo "$idline" > "${EVDIR:-/tmp}/prereq_adb_id.txt"
  if echo "$idline" | grep -q 'uid=0'; then
    log "前置失败：adb shell 为 root（${idline}），违反免 Root 验收"; ok=1
  fi
  if ! shell_cmd "pm path $PKG" | grep -q '^package:'; then
    log "前置失败：$PKG 未安装"; return 2
  fi
  raline="$(run_as 'id' || true)"
  echo "$raline" > "${EVDIR:-/tmp}/prereq_runas_id.txt"
  if ! echo "$raline" | grep -q 'uid='; then
    log "前置失败：run-as $PKG 不可用（OriginOS 可能禁用 run-as）：$raline"; return 2
  fi
  if echo "$raline" | grep -q 'uid=0'; then
    log "前置失败：run-as 返回 uid 0"; ok=1
  fi
  return $ok
}

# ---------- PID 读取 ----------
# get_pid_json <key>：读取 files/run/pids.json 中的宿主 PID
# key 取值：init（监督进程）/ binderd / guest_init（或 guest）/ app
# 兼容 {"init":123}、{"init_pid":123}、嵌套对象、对象数组等格式
get_pid_json() {
  local key="$1" json
  json="$(run_as 'cat files/run/pids.json 2>/dev/null' || true)"
  [[ -z "$json" ]] && return 1
  printf '%s' "$json" | python3 -c '
import json,sys
key=sys.argv[1]
try: d=json.loads(sys.stdin.read())
except Exception: sys.exit(1)
aliases={
 "init":["init","init_pid","supervisor","supervisor_pid","boot"],
 "binderd":["binderd","binderd_pid"],
 "guest_init":["guest_init","guest_init_pid","guest","guest_pid"],
 "guest":["guest","guest_pid","guest_init","guest_init_pid"],
 "app":["app","app_pid"],
}
names=aliases.get(key,[key])
def walk(o):
    if isinstance(o,dict):
        for n in names:
            if n in o and isinstance(o[n],(int,str)) and str(o[n]).isdigit():
                return int(o[n])
        for v in o.values():
            r=walk(v)
            if r is not None: return r
    if isinstance(o,list):
        for v in o:
            if isinstance(v,dict):
                nm=str(v.get("name",v.get("role","")))
                if nm in names:
                    for k in ("host_pid","pid"):
                        if k in v and str(v[k]).isdigit(): return int(v[k])
            r=walk(v)
            if r is not None: return r
    return None
r=walk(d)
if r is None or r<=0: sys.exit(1)
print(r)
' "$key"
}

# find_pid_by_exe <lib 名正则>：pids.json 缺失时兜底——遍历 run-as 可见进程，按 /proc/<pid>/exe 匹配
find_pid_by_exe() {
  local pat="$1"
  run_as 'for p in /proc/[0-9]*; do e=$(readlink $p/exe 2>/dev/null); [ -n "$e" ] && echo "${p#/proc/} $e"; done' \
    | awk -v pat="$pat" '$2 ~ pat {print $1; exit}'
}

# resolve_pid <key> <exe 正则>：先 pids.json，再 exe 兜底
resolve_pid() {
  local pid
  pid="$(get_pid_json "$1" 2>/dev/null || true)"
  if [[ -z "$pid" ]]; then pid="$(find_pid_by_exe "$2" || true)"; fi
  [[ -n "$pid" ]] && printf '%s\n' "$pid"
  return 0
}

# proc_exe <pid>
proc_exe() { run_as "readlink /proc/$1/exe 2>&1"; }

# status_field <pid> <字段名>：读 /proc/<pid>/status 字段值（第一列）
status_field() { run_as "cat /proc/$1/status 2>/dev/null" | awk -v k="$2:" '$1==k {print $2; exit}'; }

# fd_count <pid>
fd_count() { run_as "ls /proc/$1/fd 2>/dev/null | wc -l" | tr -dc '0-9'; }

# nofile_limits <pid>：输出 "soft hard"
nofile_limits() {
  run_as "cat /proc/$1/limits 2>/dev/null" | awk '/^Max open files/ {print $(NF-2), $(NF-1)}'
}

# dump_diag <init_pid>：向监督进程发 SIGUSR1 触发诊断落盘（ARCH：diag.c SIGUSR1 -> vpid.json / binderd.json / pids.json）
dump_diag() {
  local init_pid="$1"
  run_as "kill -USR1 $init_pid" >/dev/null 2>&1 || true
  sleep "${DIAG_WAIT:-1}"
}

# pull_app_file <相对 App 数据目录路径> <本地目标>
pull_app_file() {
  adb_cmd exec-out run-as "$PKG" cat "$1" > "$2" 2>/dev/null || true
  [[ -s "$2" ]]
}

# json_get <文件> <键>：读取 JSON 顶层或嵌套键
json_get() {
  python3 -c '
import json,sys
f,k=sys.argv[1],sys.argv[2]
try: d=json.load(open(f))
except Exception: sys.exit(1)
def walk(o):
    if isinstance(o,dict):
        if k in o and not isinstance(o[k],(dict,list)): return o[k]
        for v in o.values():
            r=walk(v)
            if r is not None: return r
    if isinstance(o,list):
        for v in o:
            r=walk(v)
            if r is not None: return r
    return None
r=walk(d)
if r is None: sys.exit(1)
print(r)
' "$1" "$2"
}

# ---------- 启停 ----------
app_force_stop() { shell_cmd "am force-stop $PKG" >/dev/null || true; sleep 1; }
app_start() {
  # 默认带 autostart（ARCH 6.2 AC-07）
  shell_cmd "am start -n $PKG/$MAIN_ACTIVITY --ez autostart true"
}

# wait_engine_pids <超时秒>：等待监督进程与 binderd 出现；成功输出 "<init_pid> <binderd_pid>"
wait_engine_pids() {
  local timeout="${1:-30}" t=0 ip bp
  while (( t < timeout )); do
    ip="$(resolve_pid init 'libphantom_init\.so' || true)"
    bp="$(resolve_pid binderd 'libphantom_binderd\.so' || true)"
    if [[ -n "$ip" && -n "$bp" ]]; then echo "$ip $bp"; return 0; fi
    sleep 1; t=$((t+1))
  done
  return 1
}

# residual_procs：列出 run-as 可见的 PhantomCore 引擎/Guest 进程（按 exe 或命令行）
residual_procs() {
  run_as 'for p in /proc/[0-9]*; do e=$(readlink $p/exe 2>/dev/null); c=$(tr "\0" " " < $p/cmdline 2>/dev/null); echo "${p#/proc/} | $e | $c"; done' \
    | grep -E 'libphantom_(init|binderd|ulx)\.so|guest_init|servicemanager|pc_(gfxdemo|testservice|bindertest)|/data/local/tmp/t_' || true
}

# save_logcat <文件> / clear_logcat
save_logcat() { adb_cmd logcat -b all -d > "$1" 2>&1 || true; }
clear_logcat() { adb_cmd logcat -b all -c >/dev/null 2>&1 || true; }

# screencap <本地 png>
screencap() { adb_cmd exec-out screencap -p > "$1" 2>/dev/null || true; [[ -s "$1" ]]; }

# ---------- 结果记录 ----------
# record_result <检查项> <PASS|FAIL|BLOCKED|INFO|REVIEW> <说明>
record_result() {
  local name="$1" st="$2" detail="${3:-}"
  QA_CHECKS=$((QA_CHECKS+1))
  case "$st" in
    FAIL) QA_FAILS=$((QA_FAILS+1)) ;;
    BLOCKED) QA_BLOCKS=$((QA_BLOCKS+1)) ;;
  esac
  printf '%s\t%s\t%s\t%s\n' "$AC_ID" "$name" "$st" "$(printf '%s' "$detail" | tr '\t\n' '  ')" >> "$EVDIR/checks.tsv"
  printf '  [%s] %s —— %s\n' "$st" "$name" "$detail"
}
pass()   { record_result "$1" PASS    "${2:-}"; }
fail()   { record_result "$1" FAIL    "${2:-}"; }
block()  { record_result "$1" BLOCKED "${2:-}"; }
review() { record_result "$1" REVIEW  "${2:-}"; }
info()   { record_result "$1" INFO    "${2:-}"; }

# check_eq <名称> <实际> <期望>
check_eq() {
  if [[ "$2" == "$3" ]]; then pass "$1" "实际=$2 期望=$3"; else fail "$1" "实际=${2:-<空>} 期望=$3"; fi
}

# finish_item：写本项结论并返回退出码（0=PASS，1=FAIL，2=BLOCKED，3=REVIEW 需人工复核）
finish_item() {
  local verdict rc
  if (( QA_FAILS > 0 )); then verdict=FAIL; rc=1
  elif (( QA_BLOCKS > 0 )); then verdict=BLOCKED; rc=2
  elif grep -q $'\tREVIEW\t' "$EVDIR/checks.tsv"; then verdict=REVIEW; rc=3
  else verdict=PASS; rc=0
  fi
  printf '%s\n' "$verdict" > "$EVDIR/verdict.txt"
  {
    echo "# $AC_ID 验收结果：$verdict"
    echo
    echo "- 时间（UTC+8）：$(ts_now)"
    echo "- 检查数：${QA_CHECKS}，FAIL：${QA_FAILS}，BLOCKED：${QA_BLOCKS}"
    echo
    echo "| 验收项 | 检查 | 结果 | 说明 |"
    echo "| :--- | :--- | :--- | :--- |"
    awk -F'\t' '{gsub(/\|/, "\\|", $4); printf "| %s | %s | %s | %s |\n", $1, $2, $3, $4}' "$EVDIR/checks.tsv"
  } > "$EVDIR/result.md"
  log "===== $AC_ID 结论：${verdict}（FAIL=$QA_FAILS BLOCKED=${QA_BLOCKS}） ====="
  sleep 0.3   # 等待 tee 刷盘
  exit $rc
}

# require_device：前置不满足时整项记 BLOCKED 并结束
require_device() {
  if ! check_prereqs; then
    block "前置检查（adb 在线 / 非 root / run-as 可用）" "前置不满足，详见 prereq_*.txt 与 run.log；本项未实测，不得判通过"
    finish_item
  fi
  pass "前置检查（adb 在线 / 非 root / run-as 可用）" "adb id=$(cat "$EVDIR/prereq_adb_id.txt" 2>/dev/null); run-as id=$(cat "$EVDIR/prereq_runas_id.txt" 2>/dev/null)"
}

# require_gsh：Guest 命令入口缺失时记 BLOCKED
require_gsh() {
  if gsh_available; then
    if [[ -f "$REPO/tools/ac/gsh.sh" ]]; then pass "Guest 命令入口 tools/ac/gsh.sh" "存在"
    else review "Guest 命令入口 tools/ac/gsh.sh" "缺失，已启用 GSH_FALLBACK 备用通道，结论需人工复核"; fi
  else
    block "Guest 命令入口 tools/ac/gsh.sh" "缺失：开发未交付 gsh.sh，无法在 Guest 内执行命令"
    finish_item
  fi
}

# start_fresh_engine <超时秒>：冷启动宿主并等待引擎进程出现；输出 "<init_pid> <binderd_pid>"
start_fresh_engine() {
  local timeout="${1:-30}"
  app_force_stop
  run_as 'rm -f files/run/pids.json' >/dev/null 2>&1 || true
  app_start > "$EVDIR/am_start.txt" 2>&1 || true
  wait_engine_pids "$timeout"
}
