#!/usr/bin/env bash
# =============================================================================
# tools/qa/run_matrix.sh —— PhantomCore 统一三机回归编排脚本（M5-3a / AC-506）
# 用法：
#   bash tools/qa/run_matrix.sh --device-tag DEV-A|DEV-B|DEV-C --out <dir> \
#     [--mode quick|full] [--soak-sec N] [--apk <path>] [--serial <serial>] \
#     [--skip-static]
# 产出（全部自动脱敏，零设备序列号、零宿主机绝对路径）：
#   <out>/meta.txt  <out>/verdict.tsv  <out>/summary.md  <out>/logs/  <out>/SHA256SUMS
# 退出码：0=已执行项全过；1=存在 FAIL；2=无 FAIL 但存在 BLOCKED
# 兼容 Bash 3.2（macOS）与 GNU/Linux。
# =============================================================================
set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
PKG="${PKG:-io.github.shtouq.phantomcore}"
MAIN_ACTIVITY="${MAIN_ACTIVITY:-.MainActivity}"
GSH="$REPO/tools/ac/gsh.sh"

DEVICE_TAG=""
OUT_DIR=""
MODE="quick"
SOAK_SEC=""
APK_PATH=""
SERIAL=""
SKIP_STATIC=0

usage() {
  cat <<'EOF'
Usage: run_matrix.sh --device-tag DEV-A|DEV-B|DEV-C --out <dir> [options]
  --mode quick|full    测试档位（默认 quick；full 默认启用 1800s soak 与 20 轮冷启）
  --soak-sec <N>       覆盖 pc_soak 时长（秒；0 表示跳过 soak）
  --apk <path>         指定待校验 APK（默认自动查找 app/build/outputs）
  --serial <serial>    指定 adb 设备序列号（绝不写入证据文件）
  --skip-static        跳过本地静态校验（profiles/redline/align）
  --help               显示本帮助
EOF
}

while [ "$#" -gt 0 ]; do
  case "$1" in
    --device-tag)
      [ "$#" -ge 2 ] || { echo "ERROR: --device-tag requires a value" >&2; exit 2; }
      DEVICE_TAG="$2"; shift 2 ;;
    --out)
      [ "$#" -ge 2 ] || { echo "ERROR: --out requires a path" >&2; exit 2; }
      OUT_DIR="$2"; shift 2 ;;
    --mode)
      [ "$#" -ge 2 ] || { echo "ERROR: --mode requires quick|full" >&2; exit 2; }
      MODE="$2"; shift 2 ;;
    --soak-sec)
      [ "$#" -ge 2 ] || { echo "ERROR: --soak-sec requires integer" >&2; exit 2; }
      SOAK_SEC="$2"; shift 2 ;;
    --apk)
      [ "$#" -ge 2 ] || { echo "ERROR: --apk requires a path" >&2; exit 2; }
      APK_PATH="$2"; shift 2 ;;
    --serial)
      [ "$#" -ge 2 ] || { echo "ERROR: --serial requires a value" >&2; exit 2; }
      SERIAL="$2"; shift 2 ;;
    --skip-static)
      SKIP_STATIC=1; shift ;;
    --help|-h)
      usage; exit 0 ;;
    *)
      echo "ERROR: unknown option: $1" >&2; usage >&2; exit 2 ;;
  esac
done

case "$DEVICE_TAG" in
  DEV-A|DEV-B|DEV-C) ;;
  *) echo "ERROR: --device-tag must be DEV-A, DEV-B, or DEV-C" >&2; exit 2 ;;
esac
case "$MODE" in
  quick|full) ;;
  *) echo "ERROR: --mode must be quick or full" >&2; exit 2 ;;
esac
[ -n "$OUT_DIR" ] || { echo "ERROR: --out is required" >&2; exit 2; }
if [ -z "$SOAK_SEC" ]; then
  if [ "$MODE" = "full" ]; then SOAK_SEC=1800; else SOAK_SEC=0; fi
fi
case "$SOAK_SEC" in
  ''|*[!0-9]*) echo "ERROR: --soak-sec must be non-negative integer" >&2; exit 2 ;;
esac

# 解析 adb 可执行文件
ADB_BIN="${ADB_BIN:-}"
if [ -z "$ADB_BIN" ]; then
  if command -v adb >/dev/null 2>&1; then
    ADB_BIN="$(command -v adb)"
  else
    for cand in /opt/homebrew/bin/adb /usr/local/bin/adb "$HOME/Library/Android/sdk/platform-tools/adb"; do
      if [ -x "$cand" ]; then ADB_BIN="$cand"; break; fi
    done
  fi
fi

# 自动定位 APK（仅在记录时保留文件名 basename）
if [ -z "$APK_PATH" ]; then
  APK_PATH="$(find "$REPO/app/build/outputs/apk" -type f -name '*.apk' 2>/dev/null | head -n 1 || true)"
fi

mkdir -p "$OUT_DIR/logs"
VERDICT_TSV="$OUT_DIR/verdict.tsv"
META_TXT="$OUT_DIR/meta.txt"
SUMMARY_MD="$OUT_DIR/summary.md"
: > "$VERDICT_TSV"

FAIL_CNT=0
BLOCK_CNT=0
PASS_CNT=0
SKIP_CNT=0

ts_now() { TZ=Asia/Shanghai date '+%F %T %z'; }

sha256_file() {
  local f="$1"
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$f" | awk '{print $1}'
  else
    shasum -a 256 "$f" | awk '{print $1}'
  fi
}

# 对文本做严格脱敏，剔除设备序列号与宿主机绝对路径（使用 -c 避免 heredoc 吞掉 stdin）
sanitize_stream() {
  PC_SAN_SERIAL="$SERIAL" PC_SAN_REPO="$REPO" PC_SAN_HOME="$HOME" python3 -c '
import os, re, sys
txt = sys.stdin.read()
ser = os.environ.get("PC_SAN_SERIAL", "")
repo = os.environ.get("PC_SAN_REPO", "")
home = os.environ.get("PC_SAN_HOME", "")
if ser:
    txt = txt.replace(ser, "<serial>")
if repo:
    txt = txt.replace(repo, "<repo>")
if home:
    txt = txt.replace(home, "<host_home>")
txt = re.sub(r"/(?:Users|workspace|home|cursor)/[^\s\"'\''`,:)]*", "<host_path>", txt)
sys.stdout.write(txt)
'
}

sanitize_file_inplace() {
  local f="$1"
  [ -f "$f" ] || return 0
  local tmp="${f}.san"
  sanitize_stream < "$f" > "$tmp" && mv "$tmp" "$f"
}

record_item() {
  local id="$1" st="$2" detail="$3"
  local clean_detail
  clean_detail="$(printf '%s' "$detail" | tr '\t\r\n' '   ' | sanitize_stream)"
  printf '%s\t%s\t%s\n' "$id" "$st" "$clean_detail" >> "$VERDICT_TSV"
  case "$st" in
    PASS) PASS_CNT=$((PASS_CNT + 1)) ;;
    FAIL) FAIL_CNT=$((FAIL_CNT + 1)) ;;
    BLOCKED) BLOCK_CNT=$((BLOCK_CNT + 1)) ;;
    SKIPPED) SKIP_CNT=$((SKIP_CNT + 1)) ;;
  esac
  printf '[%s] %s: %s\n' "$st" "$id" "$clean_detail"
}

adb_s() {
  if [ -n "$SERIAL" ]; then "$ADB_BIN" -s "$SERIAL" "$@"; else "$ADB_BIN" "$@"; fi
}
shell_c() { adb_s shell "$1" </dev/null 2>&1 | tr -d '\r'; }
run_as() { adb_s shell "run-as $PKG sh -c $(printf '%q' "$1")" </dev/null 2>&1 | tr -d '\r'; }
gsh_c() { PKG="$PKG" ADB_BIN="$ADB_BIN" ADB_SERIAL="$SERIAL" bash "$GSH" "$1" </dev/null 2>&1 | tr -d '\r'; }

mem_tier_for_kb() {
  local kb="$1"
  case "$kb" in
    ''|*[!0-9]*) echo "unknown"; return ;;
  esac
  local mb=$((kb / 1024))
  if [ "$mb" -le 6144 ]; then echo "low_6g"
  elif [ "$mb" -le 10240 ]; then echo "balanced_8g"
  else echo "flagship_12g"
  fi
}

# ----------------------- 1. 静态校验（不依赖真机） -----------------------
if [ "$SKIP_STATIC" -eq 0 ]; then
  if python3 "$REPO/tools/validate_profiles.py" --check-docs > "$OUT_DIR/logs/validate_profiles.log" 2>&1; then
    record_item "M5_PROFILES" "PASS" "$(tail -n 1 "$OUT_DIR/logs/validate_profiles.log")"
  else
    record_item "M5_PROFILES" "FAIL" "$(tail -n 1 "$OUT_DIR/logs/validate_profiles.log")"
  fi
  sanitize_file_inplace "$OUT_DIR/logs/validate_profiles.log"

  if bash "$REPO/tools/redline_scan.sh" > "$OUT_DIR/logs/redline_scan.log" 2>&1; then
    record_item "G2_REDLINE" "PASS" "REDLINE PASS"
  else
    record_item "G2_REDLINE" "FAIL" "redline_scan.sh reported violations"
  fi
  sanitize_file_inplace "$OUT_DIR/logs/redline_scan.log"

  if [ -n "$APK_PATH" ] && [ -f "$APK_PATH" ]; then
    if bash "$REPO/tools/check_align.sh" "$APK_PATH" > "$OUT_DIR/logs/check_align.log" 2>&1; then
      record_item "G1_ALIGN" "PASS" "$(tail -n 1 "$OUT_DIR/logs/check_align.log")"
    else
      record_item "G1_ALIGN" "FAIL" "$(tail -n 1 "$OUT_DIR/logs/check_align.log")"
    fi
    sanitize_file_inplace "$OUT_DIR/logs/check_align.log"
  else
    record_item "G1_ALIGN" "BLOCKED" "no APK provided or found"
  fi
fi

# ----------------------- 2. 设备状态与元信息采集 -----------------------
GIT_HEAD="$(git -C "$REPO" rev-parse HEAD 2>/dev/null || echo unknown)"
APK_NAME="none"
APK_SHA="none"
if [ -n "$APK_PATH" ] && [ -f "$APK_PATH" ]; then
  APK_NAME="$(basename "$APK_PATH")"
  APK_SHA="$(sha256_file "$APK_PATH")"
fi

DEVICE_ONLINE=0
HOST_PS=""
INSTALLED_SHA="none"
MODEL="unknown"
SOC="unknown"
REL="unknown"
SDK="unknown"
KERNEL="unknown"
MEM_KB="unknown"
REC_TIER="unknown"

if [ -n "$ADB_BIN" ] && [ -x "$ADB_BIN" ]; then
  ST="$(adb_s get-state </dev/null 2>/dev/null | tr -d '\r' || true)"
  if [ "$ST" = "device" ]; then
    DEVICE_ONLINE=1
  fi
fi

if [ "$DEVICE_ONLINE" -eq 1 ]; then
  MODEL="$(shell_c 'getprop ro.product.model')"
  SOC="$(shell_c 'getprop ro.soc.model')"
  REL="$(shell_c 'getprop ro.build.version.release')"
  SDK="$(shell_c 'getprop ro.build.version.sdk')"
  HOST_PS="$(shell_c 'getconf PAGE_SIZE')" # PC_ALLOW: QA 矩阵采集设备实际页大小
  KERNEL="$(shell_c 'uname -r')"
  MEM_KB="$(shell_c "awk '/^MemTotal:/ {print \$2}' /proc/meminfo" | tr -dc '0-9')"
  REC_TIER="$(mem_tier_for_kb "$MEM_KB")"
  P_REM="$(shell_c "pm path $PKG" | sed -n 's/^package://p' | head -n 1 || true)"
  if [ -n "$P_REM" ]; then
    INSTALLED_SHA="$(shell_c "sha256sum '$P_REM'" | awk '{print $1}')"
  fi
fi

{
  echo "device_tag=$DEVICE_TAG"
  echo "mode=$MODE"
  echo "soak_sec=$SOAK_SEC"
  echo "time_utc8=$(ts_now)"
  echo "git_head=$GIT_HEAD"
  echo "pkg=$PKG"
  echo "apk_name=$APK_NAME"
  echo "apk_sha256=$APK_SHA"
  echo "installed_apk_sha256=$INSTALLED_SHA"
  echo "device_online=$([ "$DEVICE_ONLINE" -eq 1 ] && echo true || echo false)"
  echo "ro.product.model=$MODEL"
  echo "ro.soc.model=$SOC"
  echo "ro.build.version.release=$REL"
  echo "ro.build.version.sdk=$SDK"
  echo "host_page_size=${HOST_PS:-unknown}"
  echo "kernel=$KERNEL"
  echo "mem_total_kb=${MEM_KB:-unknown}"
  echo "recommended_mem_tier=$REC_TIER"
} | sanitize_stream > "$META_TXT"

mark_device_blocked() {
  local reason="$1"
  for item in \
    PREREQ_NONROOT AC-01_BOOT AC-02_ULX AC-03_SECCOMP AC-04_BINDERD \
    AC-05_VPID AC-06_GFX AC-07_BOOT_SMOKE AC-08_SOAK \
    P4_BRIDGE_STACK P5_PROC_NET LOGCAT_ALERTS CLEAN_STOP; do
    record_item "$item" "BLOCKED" "$reason"
  done
}

# ----------------------- 3. 真机矩阵执行 -----------------------
if [ "$DEVICE_ONLINE" -ne 1 ]; then
  mark_device_blocked "device offline or adb unavailable"
else
  ADB_ID="$(shell_c 'id')"
  RUNAS_ID="$(run_as 'id')"
  PM_OK="$(shell_c "pm path $PKG" | grep -c '^package:' || true)"
  if [ "$PM_OK" -lt 1 ]; then
    mark_device_blocked "package not installed on device"
  elif echo "$ADB_ID" | grep -q 'uid=0' || echo "$RUNAS_ID" | grep -q 'uid=0'; then
    record_item "PREREQ_NONROOT" "FAIL" "unexpected uid=0 context"
    mark_device_blocked "non-root prerequisite failed"
  elif ! echo "$RUNAS_ID" | grep -q 'uid='; then
    mark_device_blocked "run-as unavailable on device"
  else
    record_item "PREREQ_NONROOT" "PASS" "adb and run-as both non-root"

    # 干净冷启并等待 Guest 就绪
    adb_s shell am force-stop "$PKG" </dev/null >/dev/null 2>&1 || true
    sleep 1
    adb_s shell "svc power stayon usb" </dev/null >/dev/null 2>&1 || true
    adb_s shell "input keyevent KEYCODE_WAKEUP" </dev/null >/dev/null 2>&1 || true
    adb_s shell "wm dismiss-keyguard" </dev/null >/dev/null 2>&1 || true
    adb_s logcat -c </dev/null >/dev/null 2>&1 || true
    adb_s shell "run-as $PKG rm -f files/diag/backend.json files/diag/gpu_backend.json files/diag/gpu_slot_stats.json files/diag/frames.csv" </dev/null >/dev/null 2>&1 || true
    adb_s shell am start -n "$PKG/$MAIN_ACTIVITY" --ez autostart true </dev/null >/dev/null 2>&1 || true

    BOOT_OK=0
    BOOT_SEC=0
    for i in $(seq 1 45); do
      if adb_s logcat -d </dev/null 2>/dev/null | grep -q "PC_INIT : start guest rc=0 nonce="; then
        if gsh_c "echo GUEST_OK" | grep -q "^GUEST_OK$"; then
          BOOT_OK=1
          BOOT_SEC="$i"
          break
        fi
      fi
      sleep 1
    done

    if [ "$BOOT_OK" -ne 1 ]; then
      adb_s logcat -d </dev/null > "$OUT_DIR/logs/boot_timeout.log" 2>&1 || true
      sanitize_file_inplace "$OUT_DIR/logs/boot_timeout.log"
      record_item "AC-01_BOOT" "FAIL" "guest boot timed out after 45s"
      for item in AC-02_ULX AC-03_SECCOMP AC-04_BINDERD AC-05_VPID AC-06_GFX AC-07_BOOT_SMOKE AC-08_SOAK P4_BRIDGE_STACK P5_PROC_NET LOGCAT_ALERTS; do
        record_item "$item" "BLOCKED" "skipped because AC-01_BOOT failed"
      done
    else
      # AC-01_BOOT
      PIDS_JSON="$(run_as 'cat files/run/pids.json' || true)"
      INIT_PID="$(printf '%s' "$PIDS_JSON" | grep -oE '"init_pid"[: ]*[0-9]+' | grep -oE '[0-9]+$' | head -n 1 || true)"
      BINDERD_PID="$(printf '%s' "$PIDS_JSON" | grep -oE '"binderd_pid"[: ]*[0-9]+' | grep -oE '[0-9]+$' | head -n 1 || true)"
      INIT_EXE=""
      BINDERD_EXE=""
      [ -n "$INIT_PID" ] && INIT_EXE="$(run_as "readlink /proc/$INIT_PID/exe" || true)"
      [ -n "$BINDERD_PID" ] && BINDERD_EXE="$(run_as "readlink /proc/$BINDERD_PID/exe" || true)"
      run_as 'cat files/diag/backend.json' > "$OUT_DIR/logs/backend.json" 2>&1 || true
      run_as 'cat files/diag/probe.json' > "$OUT_DIR/logs/probe.json" 2>&1 || true
      run_as 'cat files/diag/ppk.json' > "$OUT_DIR/logs/ppk.json" 2>&1 || true
      {
        echo "boot_wait_sec=$BOOT_SEC"
        echo "init_pid=${INIT_PID:-missing} init_exe=$INIT_EXE"
        echo "binderd_pid=${BINDERD_PID:-missing} binderd_exe=$BINDERD_EXE"
      } > "$OUT_DIR/logs/ac01_boot.log"
      sanitize_file_inplace "$OUT_DIR/logs/ac01_boot.log"
      sanitize_file_inplace "$OUT_DIR/logs/backend.json"
      sanitize_file_inplace "$OUT_DIR/logs/probe.json"
      sanitize_file_inplace "$OUT_DIR/logs/ppk.json"
      if printf '%s' "$INIT_EXE" | grep -q 'lib/arm64/libphantom_init.so' && \
         printf '%s' "$BINDERD_EXE" | grep -q 'lib/arm64/libphantom_binderd.so'; then
        record_item "AC-01_BOOT" "PASS" "boot=${BOOT_SEC}s init/binderd exe ok host_ps=${HOST_PS}"
      else
        record_item "AC-01_BOOT" "FAIL" "unexpected init/binderd exe paths"
      fi

      # AC-02_ULX
      gsh_c '/data/local/tmp/t_exec --loop 100 --fdcheck' > "$OUT_DIR/logs/ac02_t_exec.log"
      AC02_RC=$?
      sanitize_file_inplace "$OUT_DIR/logs/ac02_t_exec.log"
      AT_VAL="$(grep -oE 'AT_PAGESZ=[0-9]+' "$OUT_DIR/logs/ac02_t_exec.log" | sed 's/AT_PAGESZ=//' | sort -u | tr '\n' ' ' | sed 's/ *$//' || true)"
      if [ "$AC02_RC" -eq 0 ] && grep -q 't_exec: summary PASS failed=0' "$OUT_DIR/logs/ac02_t_exec.log" && [ "$AT_VAL" = "$HOST_PS" ]; then
        record_item "AC-02_ULX" "PASS" "dynamic 100/100 failed=0 AT_PAGESZ=$AT_VAL"
      else
        record_item "AC-02_ULX" "FAIL" "rc=$AC02_RC AT_PAGESZ=${AT_VAL:-missing} expect=$HOST_PS"
      fi

      # AC-03_SECCOMP
      gsh_c '/data/local/tmp/t_syscall --all --sigsys-abuse --threads 8' > "$OUT_DIR/logs/ac03_t_syscall.log"
      AC03_RC=$?
      sanitize_file_inplace "$OUT_DIR/logs/ac03_t_syscall.log"
      if [ "$AC03_RC" -eq 0 ] && grep -q 'failed=0' "$OUT_DIR/logs/ac03_t_syscall.log" && grep -q 'result=PASS' "$OUT_DIR/logs/ac03_t_syscall.log"; then
        record_item "AC-03_SECCOMP" "PASS" "$(grep -E 'summary' "$OUT_DIR/logs/ac03_t_syscall.log" | tail -n 1)"
      else
        record_item "AC-03_SECCOMP" "FAIL" "rc=$AC03_RC $(tail -n 2 "$OUT_DIR/logs/ac03_t_syscall.log" | tr '\n' ' ')"
      fi

      # AC-04_BINDERD
      gsh_c '/data/local/tmp/pc_bindertest quick' > "$OUT_DIR/logs/ac04_binder.log"
      AC04_RC=$?
      sanitize_file_inplace "$OUT_DIR/logs/ac04_binder.log"
      if [ "$AC04_RC" -eq 0 ] && grep -q 'summary failed=0' "$OUT_DIR/logs/ac04_binder.log" && grep -q 'result=PASS' "$OUT_DIR/logs/ac04_binder.log"; then
        record_item "AC-04_BINDERD" "PASS" "$(grep -E 'summary ' "$OUT_DIR/logs/ac04_binder.log" | tail -n 1)"
      else
        record_item "AC-04_BINDERD" "FAIL" "rc=$AC04_RC $(tail -n 2 "$OUT_DIR/logs/ac04_binder.log" | tr '\n' ' ')"
      fi

      # AC-05_VPID
      gsh_c 'ps -A' > "$OUT_DIR/logs/ac05_ps.log"
      gsh_c '/data/local/tmp/t_vpid --n 1000' > "$OUT_DIR/logs/ac05_vpid.log"
      AC05_RC=$?
      sanitize_file_inplace "$OUT_DIR/logs/ac05_ps.log"
      sanitize_file_inplace "$OUT_DIR/logs/ac05_vpid.log"
      HAS_PID1="$(grep -E '[[:space:]]1[[:space:]].*guest_init' "$OUT_DIR/logs/ac05_ps.log" | wc -l | tr -dc '0-9')"
      if [ "$AC05_RC" -eq 0 ] && grep -q 'ok=1000' "$OUT_DIR/logs/ac05_vpid.log" && [ "${HAS_PID1:-0}" -ge 1 ]; then
        record_item "AC-05_VPID" "PASS" "guest_init=PID1 $(grep -E 'summary' "$OUT_DIR/logs/ac05_vpid.log" | tail -n 1)"
      else
        record_item "AC-05_VPID" "FAIL" "rc=$AC05_RC pid1=${HAS_PID1:-0}"
      fi

      # AC-06_GFX
      DISP_OK=0
      for i in $(seq 1 10); do
        if run_as 'cat files/diag/gpu_backend.json' 2>/dev/null | grep -q '"sink_mode": "display"'; then
          DISP_OK=1
          break
        fi
        sleep 1
      done
      if [ "$DISP_OK" -ne 1 ]; then
        record_item "AC-06_GFX" "BLOCKED" "screen locked or sink_mode != display after 10s"
      else
        if [ "$MODE" = "full" ]; then GFX_SEC=60; GFX_FPS=120; else GFX_SEC=10; GFX_FPS=30; fi
        gsh_c "/data/local/tmp/pc_gfxdemo --sec $GFX_SEC --fps $GFX_FPS" > "$OUT_DIR/logs/ac06_gfxdemo.log"
        GFX_RC=$?
        sleep 2
        run_as 'cat files/diag/gpu_backend.json' > "$OUT_DIR/logs/gpu_backend.json" 2>&1 || true
        run_as 'cat files/diag/gpu_slot_stats.json' > "$OUT_DIR/logs/gpu_slot_stats.json" 2>&1 || true
        run_as 'cat files/diag/frames.csv' > "$OUT_DIR/logs/frames.csv" 2>&1 || true
        sanitize_file_inplace "$OUT_DIR/logs/ac06_gfxdemo.log"
        sanitize_file_inplace "$OUT_DIR/logs/gpu_backend.json"
        sanitize_file_inplace "$OUT_DIR/logs/gpu_slot_stats.json"
        GFX_SUMMARY="$(python3 - "$OUT_DIR/logs" "$GFX_RC" "$GFX_FPS" <<'PY'
import csv, json, pathlib, re, sys
d = pathlib.Path(sys.argv[1])
rc = int(sys.argv[2])
target_fps = int(sys.argv[3])
gb = json.loads((d / "gpu_backend.json").read_text())
st = json.loads((d / "gpu_slot_stats.json").read_text())
rows = list(csv.DictReader((d / "frames.csv").open()))
seqs = [int(r["seq"]) for r in rows]
strict_inc = len(seqs) > 0 and all(seqs[i] > seqs[i - 1] for i in range(1, len(seqs)))
demo = (d / "ac06_gfxdemo.log").read_text()
m = re.search(r"avg_fps=([0-9.]+)", demo)
fps = float(m.group(1)) if m else 0.0
rendered = int(st.get("frames_rendered", 0))
dropped = int(st.get("frames_dropped", 0))
total = rendered + dropped
drop_pct = (dropped * 100.0 / total) if total > 0 else 100.0
timing_keys = ["max_acquire_wait_us", "max_render_us", "max_fence_wait_us", "max_send_us"]
has_timing = all(k in st for k in timing_keys)
min_fps = 114.0 if target_fps >= 120 else 24.0
ok = (
    rc == 0
    and gb.get("zero_copy") is True
    and gb.get("cpu_copy_bytes") == 0
    and gb.get("crc_bad") == 0
    and strict_inc is True
    and has_timing is True
    and fps >= min_fps
    and drop_pct < 1.0
)
print(f"{'PASS' if ok else 'FAIL'}|fps={fps} drop={dropped}({drop_pct:.2f}%) rows={len(rows)} strict_inc={strict_inc} crc_bad={gb.get('crc_bad')} zero_copy={gb.get('zero_copy')} timing={has_timing}")
PY
)"
        GFX_ST="${GFX_SUMMARY%%|*}"
        GFX_MSG="${GFX_SUMMARY#*|}"
        record_item "AC-06_GFX" "$GFX_ST" "$GFX_MSG"
      fi

      # P4_BRIDGE_STACK
      P4_OK=1
      P4_MSG=""
      for spec in "pc_sink_test --mode=proto|pass=9 fail=0" "pc_ime_test --mode=proto|pass=23 fail=0" "pc_bridge_test --mode=proto|pass=24 fail=0"; do
        cmd_part="${spec%%|*}"
        exp_part="${spec#*|}"
        log_name="p4_${cmd_part%% *}.log"
        gsh_c "/data/local/tmp/$cmd_part" > "$OUT_DIR/logs/$log_name"
        rc=$?
        sanitize_file_inplace "$OUT_DIR/logs/$log_name"
        if [ "$rc" -eq 0 ] && grep -q "$exp_part" "$OUT_DIR/logs/$log_name"; then
          P4_MSG="$P4_MSG ${cmd_part%% *}=OK"
        else
          P4_OK=0
          P4_MSG="$P4_MSG ${cmd_part%% *}=FAIL(rc=$rc)"
        fi
      done
      record_item "P4_BRIDGE_STACK" "$([ "$P4_OK" -eq 1 ] && echo PASS || echo FAIL)" "${P4_MSG# }"

      # P5_PROC_NET
      P5_OK=1
      P5_MSG=""
      for spec in "pc_proc_test|pass=10 fail=0" "pc_net_test|pass=9 fail=0"; do
        cmd_part="${spec%%|*}"
        exp_part="${spec#*|}"
        log_name="p5_${cmd_part}.log"
        gsh_c "/data/local/tmp/$cmd_part" > "$OUT_DIR/logs/$log_name"
        rc=$?
        sanitize_file_inplace "$OUT_DIR/logs/$log_name"
        if [ "$rc" -eq 0 ] && grep -q "$exp_part" "$OUT_DIR/logs/$log_name"; then
          P5_MSG="$P5_MSG ${cmd_part}=OK"
        else
          P5_OK=0
          P5_MSG="$P5_MSG ${cmd_part}=FAIL(rc=$rc)"
        fi
      done
      record_item "P5_PROC_NET" "$([ "$P5_OK" -eq 1 ] && echo PASS || echo FAIL)" "${P5_MSG# }"

      # AC-08_SOAK
      if [ "$SOAK_SEC" -gt 0 ]; then
        gsh_c "/data/local/tmp/pc_soak --duration $SOAK_SEC" > "$OUT_DIR/logs/ac08_soak.log"
        SOAK_RC=$?
        sanitize_file_inplace "$OUT_DIR/logs/ac08_soak.log"
        SOAK_LINE="$(grep -E '^pc_soak: summary ' "$OUT_DIR/logs/ac08_soak.log" | tail -n 1 || true)"
        if [ "$SOAK_RC" -eq 0 ] && printf '%s' "$SOAK_LINE" | grep -q 'txn_failed=0' && printf '%s' "$SOAK_LINE" | grep -q 'failed=0' && printf '%s' "$SOAK_LINE" | grep -q 'result=PASS'; then
          record_item "AC-08_SOAK" "PASS" "$SOAK_LINE"
        else
          record_item "AC-08_SOAK" "FAIL" "rc=$SOAK_RC ${SOAK_LINE:-no summary}"
        fi
      else
        record_item "AC-08_SOAK" "SKIPPED" "soak_sec=0 in mode=$MODE"
      fi

      # AC-07_BOOT_SMOKE
      if [ "$MODE" = "full" ]; then
        BOOT_ROUNDS=20
        OK_ROUNDS=0
        : > "$OUT_DIR/logs/ac07_boot.csv"
        echo "round,status" >> "$OUT_DIR/logs/ac07_boot.csv"
        for r in $(seq 1 "$BOOT_ROUNDS"); do
          adb_s shell am force-stop "$PKG" </dev/null >/dev/null 2>&1 || true
          sleep 1
          adb_s logcat -c </dev/null >/dev/null 2>&1 || true
          adb_s shell am start -n "$PKG/$MAIN_ACTIVITY" --ez autostart true </dev/null >/dev/null 2>&1 || true
          r_ok=0
          for w in $(seq 1 30); do
            if adb_s logcat -d </dev/null 2>/dev/null | grep -q "PC_INIT : start guest rc=0 nonce=" && \
               gsh_c "id" | grep -q "uid=2000(shell)"; then
              r_ok=1
              break
            fi
            sleep 1
          done
          if [ "$r_ok" -eq 1 ]; then
            OK_ROUNDS=$((OK_ROUNDS + 1))
            echo "$r,OK" >> "$OUT_DIR/logs/ac07_boot.csv"
          else
            echo "$r,FAIL" >> "$OUT_DIR/logs/ac07_boot.csv"
          fi
        done
        if [ "$OK_ROUNDS" -ge 19 ]; then
          record_item "AC-07_BOOT_SMOKE" "PASS" "cold_boot=${OK_ROUNDS}/${BOOT_ROUNDS}"
        else
          record_item "AC-07_BOOT_SMOKE" "FAIL" "cold_boot=${OK_ROUNDS}/${BOOT_ROUNDS}"
        fi
      else
        gsh_c 'id; getprop ro.build.version.sdk; service list' > "$OUT_DIR/logs/ac07_smoke.log"
        S_RC=$?
        sanitize_file_inplace "$OUT_DIR/logs/ac07_smoke.log"
        if [ "$S_RC" -eq 0 ] && grep -q 'uid=2000(shell)' "$OUT_DIR/logs/ac07_smoke.log" && grep -q 'pc.test' "$OUT_DIR/logs/ac07_smoke.log"; then
          record_item "AC-07_BOOT_SMOKE" "PASS" "quick smoke id=shell service=pc.test ok"
        else
          record_item "AC-07_BOOT_SMOKE" "FAIL" "rc=$S_RC smoke missing uid=2000 or pc.test"
        fi
      fi

      # LOGCAT_ALERTS
      adb_s logcat -d </dev/null > "$OUT_DIR/logs/logcat_full.log" 2>&1 || true
      ALERTS="$(grep -cE 'FATAL EXCEPTION|ANR in|SIGSEGV|SIGABRT|EMFILE|Too many open files|lowmemorykiller' "$OUT_DIR/logs/logcat_full.log" || true)"
      sanitize_file_inplace "$OUT_DIR/logs/logcat_full.log"
      if [ "${ALERTS:-0}" -eq 0 ]; then
        record_item "LOGCAT_ALERTS" "PASS" "alerts=0"
      else
        record_item "LOGCAT_ALERTS" "FAIL" "alerts=$ALERTS"
      fi
    fi

    # CLEAN_STOP
    adb_s shell am force-stop "$PKG" </dev/null >/dev/null 2>&1 || true
    sleep 2
    RESID="$(shell_c "ps -ef | grep phantomcore | grep -v grep" || true)"
    if [ -z "$RESID" ]; then
      record_item "CLEAN_STOP" "PASS" "residual_procs=0"
    else
      record_item "CLEAN_STOP" "FAIL" "residual processes remain after force-stop"
    fi
  fi
fi

# ----------------------- 4. 生成 summary.md 与脱敏自检 -----------------------
{
  echo "# PhantomCore Regression Matrix Summary ($DEVICE_TAG)"
  echo
  echo "- Mode: \`$MODE\` (soak_sec=\`$SOAK_SEC\`)"
  echo "- Counts: PASS=\`$PASS_CNT\`, FAIL=\`$FAIL_CNT\`, BLOCKED=\`$BLOCK_CNT\`, SKIPPED=\`$SKIP_CNT\`"
  echo
  echo "| Item | Status | Detail |"
  echo "| :--- | :--- | :--- |"
  awk -F'\t' '{gsub(/\|/, "\\|", $3); printf "| `%s` | **%s** | %s |\n", $1, $2, $3}' "$VERDICT_TSV"
} | sanitize_stream > "$SUMMARY_MD"

# 脱敏硬断言：meta.txt / verdict.tsv / summary.md 中严禁出现序列号与宿主机绝对路径
PC_SAN_SERIAL="$SERIAL" python3 - "$META_TXT" "$VERDICT_TSV" "$SUMMARY_MD" <<'PY' || { echo "ERROR: sanitization leak detected" >&2; exit 1; }
import os, pathlib, re, sys
pat = re.compile(r"/(?:Users|workspace|home|cursor)/")
ser = os.environ.get("PC_SAN_SERIAL", "")
for arg in sys.argv[1:]:
    txt = pathlib.Path(arg).read_text(encoding="utf-8")
    if pat.search(txt):
        raise SystemExit(f"host path leaked in {arg}")
    if ser and ser in txt:
        raise SystemExit(f"device serial leaked in {arg}")
PY

# ----------------------- 5. 生成 SHA256SUMS -----------------------
(
  cd "$OUT_DIR"
  rm -f SHA256SUMS
  if command -v sha256sum >/dev/null 2>&1; then
    find . -type f ! -name 'SHA256SUMS' | LC_ALL=C sort | sed 's|^\./||' | xargs sha256sum > SHA256SUMS
  else
    find . -type f ! -name 'SHA256SUMS' | LC_ALL=C sort | sed 's|^\./||' | xargs shasum -a 256 > SHA256SUMS
  fi
)

echo "MATRIX_DONE device_tag=$DEVICE_TAG pass=$PASS_CNT fail=$FAIL_CNT blocked=$BLOCK_CNT skipped=$SKIP_CNT"
if [ "$FAIL_CNT" -gt 0 ]; then
  exit 1
elif [ "$BLOCK_CNT" -gt 0 ]; then
  exit 2
fi
exit 0
