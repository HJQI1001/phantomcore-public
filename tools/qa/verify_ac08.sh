#!/usr/bin/env bash
# =============================================================================
# verify_ac08.sh —— AC-08 横切：页对齐、红线与 30 分钟稳定性（独立验收）
# 判据（PRD v1.1 AC-08 / ARCH 第 4 节、6.2、6.3）：
#   (a) 红线静态扫描：ARCH 6.2 正则 0 命中（白名单行须带 PC_ALLOW:原因，排除 tools/ac 与 redline_scan.sh）；
#       ARCH 6.3 N-01~N-09 关键词 ksu|zygisk|overlayfs|fastboot|coherence|gfxstream|gpu_probe 0 命中；
#       代码无 su 调用；运行时 run-as readlink /proc/<pid>/ns/mnt 与 App 进程相同
#   (b) APK 内 lib/arm64-v8a/*.so 与 assets 内本项目自编译 Guest 程序，readelf -lW 每个 LOAD 段 Align == 0x4000；
#       官方预编译 GSI 二进制豁免（记录其 Align，抽查应为 0x10000）
#   (c) 30 分钟（DURATION_SEC=1800）周期负载：每 1s 100 次 binder 事务（其中 5 次传 fd）、pc_gfxdemo 持续、
#       每 10s spawn/exit 10 个子进程、每 60s service list; dumpsys pc.test；每 60s 采 PSS 与 init/binderd FD 数。
#       通过：无 tombstone/crash/EMFILE/PPK/LMKD kill；txn_failed == 0；FD 不增；PSS 增长 <= 20%（1 分钟 vs 30 分钟）；
#       停止后 vpid 残留 == 0
# 可覆盖：DURATION_SEC、SKIP_SOAK=1（只做 a/b）、LOAD_DRIVER_CMD（Guest 内负载驱动命令）
# 回放模式：verify_ac08.sh --replay-txn-failed <证据目录或 csv> [summary 文件]（离线复核 H-02）
# 说明：(a)(b) 不依赖设备；(c) 需要 DEV-A 真机。兼容 Bash 3.2（macOS）。
# =============================================================================
set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

# eval_ac08_txn_failed <csv> [summary_file]：双源核验 txn_failed（H-02）
# 主来源：soak_timeseries.csv 第 7 列最大值；次来源：pc_soak: summary 行中的 txn_failed=
# 规则：两处都无 -> FAIL 取值失败（严禁当作 0）；两处都有且不等 -> FAIL 不一致；否则等于 0 才 PASS
eval_ac08_txn_failed() {
  local csv="$1" sumfile="${2:-}"
  local csv_val="" sum_val=""
  if [[ -f "$csv" ]]; then
    csv_val="$(tr -d '\r' < "$csv" | awk -F, 'BEGIN{m=0;seen=0} NR>1 && $7 ~ /^[0-9]+$/ {if ($7+0>m) m=$7+0; seen=1} END{if (seen) print m}')"
  fi
  if [[ -n "$sumfile" && -f "$sumfile" ]]; then
    sum_val="$(tr -d '\r' < "$sumfile" | grep -E '^pc_soak: summary ' | tail -n1 | sed -nE 's/.*txn_failed=([0-9]+).*/\1/p' || true)"
  fi
  if [[ -z "$csv_val" && -z "$sum_val" ]]; then
    printf 'FAIL\t取值失败：soak_timeseries.csv 第 7 列与 pc_soak: summary 均无 txn_failed 数值（禁止当作 0）\n'
    return 1
  fi
  if [[ -n "$csv_val" && -n "$sum_val" && "$csv_val" != "$sum_val" ]]; then
    printf 'FAIL\t不一致：soak_timeseries.csv(col7)=%s 与 pc_soak: summary=%s 不一致\n' "$csv_val" "$sum_val"
    return 1
  fi
  if [[ -n "$csv_val" ]]; then
    local src="来源=soak_timeseries.csv(col7)"
    if [[ -n "$sum_val" ]]; then src="${src}，且与 pc_soak: summary 一致"; fi
    if [[ "$csv_val" == "0" ]]; then
      printf 'PASS\ttxn_failed=0（%s）\n' "$src"
      return 0
    fi
    printf 'FAIL\ttxn_failed=%s（%s）\n' "$csv_val" "$src"
    return 1
  fi
  local src="来源=pc_soak: summary（soak_timeseries.csv 第 7 列无数字）"
  if [[ "$sum_val" == "0" ]]; then
    printf 'PASS\ttxn_failed=0（%s）\n' "$src"
    return 0
  fi
  printf 'FAIL\ttxn_failed=%s（%s）\n' "$sum_val" "$src"
  return 1
}

if [[ "${1:-}" == "--replay-txn-failed" ]]; then
  [[ $# -ge 2 ]] || { echo "usage: $0 --replay-txn-failed <evidence_dir_or_csv> [summary_file]" >&2; exit 2; }
  R_ARG="$2"
  R_SUM="${3:-}"
  if [[ -d "$R_ARG" ]]; then
    R_CSV="$R_ARG/soak_timeseries.csv"
    if [[ -z "$R_SUM" ]]; then
      if [[ -s "$R_ARG/soak_summary.txt" ]]; then R_SUM="$R_ARG/soak_summary.txt"
      elif [[ -s "$R_ARG/soak_driver_output.txt" ]]; then R_SUM="$R_ARG/soak_driver_output.txt"; fi
    fi
  else
    R_CSV="$R_ARG"
  fi
  set +e
  REP_OUT="$(eval_ac08_txn_failed "$R_CSV" "$R_SUM")"
  REP_RC=$?
  set -e
  REP_ST="${REP_OUT%%$'\t'*}"
  REP_MSG="${REP_OUT#*$'\t'}"
  printf '[%s] %s\n' "$REP_ST" "$REP_MSG"
  exit "$REP_RC"
fi

DURATION_SEC="${DURATION_SEC:-1800}"
SKIP_SOAK="${SKIP_SOAK:-0}"

init_evidence AC-08
collect_meta "$EVDIR"

# ======================= (a) 红线静态扫描 =======================
if [[ ! -d "$REPO/native" && ! -d "$REPO/app/src" ]]; then
  block "(a) 红线静态扫描" "仓库中尚无 native/ 与 app/src/（开发未交付源码），无法扫描"
else
  # a1. ARCH 6.2 正则（与 tools/redline_scan.sh 同口径，独立实现）
  RE_62='\b4096\b|0x1000\b|PAGE_SIZE|io_uring|SECCOMP_RET_USER_NOTIF|SECCOMP_FILTER_FLAG_NEW_LISTENER|execmod|\bmount[[:space:]]*\(|\bunshare\b|CLONE_NEW|\bsetns\b|init_module|/dev/kvm|/dev/gunyah' # PC_ALLOW: QA AC-08 红线扫描
  ( cd "$REPO" && grep -rnE "$RE_62" app/src native tools --include='*.[chS]' --include='*.kt' --include='*.java' --include='*.xml' --include='*.cmake' --include='CMakeLists.txt' --include='*.txt' --include='*.sh' \
      --exclude=redline_scan.sh --exclude-dir=ac 2>/dev/null | grep -v 'PC_ALLOW:' ) > "$EVDIR/redline_scan_62.txt" || true
  if [[ -s "$EVDIR/redline_scan_62.txt" ]]; then fail "(a1) ARCH 6.2 红线正则 0 命中" "$(wc -l < "$EVDIR/redline_scan_62.txt") 处命中，见 redline_scan_62.txt"
  else pass "(a1) ARCH 6.2 红线正则 0 命中" "0 命中"; fi
  # 登记的白名单单独列出供人工核对原因
  ( cd "$REPO" && grep -rnE "$RE_62" app/src native tools --exclude-dir=ac 2>/dev/null | grep 'PC_ALLOW:' ) > "$EVDIR/redline_allowlist.txt" || true
  info "(a1) PC_ALLOW 白名单行数" "$(wc -l < "$EVDIR/redline_allowlist.txt")（见 redline_allowlist.txt，需人工确认每条原因成立）"

  # a2. ARCH 6.3 N-01~N-09 关键词
  ( cd "$REPO" && grep -rniIE 'ksu|zygisk|overlayfs|fastboot|coherence|gfxstream|gpu_probe' app native --exclude-dir=build --exclude-dir=.cxx 2>/dev/null ) > "$EVDIR/redline_n01_n09.txt" || true
  if [[ -s "$EVDIR/redline_n01_n09.txt" ]]; then fail "(a2) N-01~N-09 关键词 0 命中" "$(wc -l < "$EVDIR/redline_n01_n09.txt") 处命中，见 redline_n01_n09.txt"
  else pass "(a2) N-01~N-09 关键词 0 命中" "0 命中"; fi
  # 目录名检查
  ( cd "$REPO" && { git ls-files 2>/dev/null; find app native -type d 2>/dev/null; } ) | grep -iE '(^|/)(ksu|zygisk|overlay|overlayfs|fastboot|recovery|coherence|hal|gpu_probe)(/|$)' > "$EVDIR/redline_n_dirs.txt" || true
  if [[ -s "$EVDIR/redline_n_dirs.txt" ]]; then fail "(a2) 无 N-01~N-09 范围外目录" "见 redline_n_dirs.txt"; else pass "(a2) 无 N-01~N-09 范围外目录" "0 命中"; fi

  # a3. 代码无 su 调用（ARCH 6.3 Root 行）
  ( cd "$REPO" && grep -rnE '(/system/(xbin|bin)/su|"su"|exec.*\bsu\b)' app/src native --include='*.[chS]' --include='*.kt' --include='*.java' 2>/dev/null ) > "$EVDIR/redline_su.txt" || true
  if [[ -s "$EVDIR/redline_su.txt" ]]; then fail "(a3) 代码无 su 调用" "见 redline_su.txt"; else pass "(a3) 代码无 su 调用" "0 命中"; fi

  # a4. io_uring / USER_NOTIF / execmod 单独列出 # PC_ALLOW: QA AC-08 红线扫描
  ( cd "$REPO" && grep -rnE 'io_uring|SECCOMP_RET_USER_NOTIF|SECCOMP_FILTER_FLAG_NEW_LISTENER|execmod' app/src native --include='*.[chS]' --include='*.kt' 2>/dev/null | grep -v 'PC_ALLOW:' ) > "$EVDIR/redline_iouring_notif_execmod.txt" || true # PC_ALLOW: QA AC-08 红线扫描
  if [[ -s "$EVDIR/redline_iouring_notif_execmod.txt" ]]; then fail "(a4) io_uring / USER_NOTIF / execmod 0 命中" "见 redline_iouring_notif_execmod.txt"; else pass "(a4) io_uring / USER_NOTIF / execmod 0 命中" "0 命中"; fi # PC_ALLOW: QA AC-08 红线扫描
fi

# ======================= (b) ELF 对齐 =======================
APK_PATH="$(find_apk || true)"
READELF=""
if command -v llvm-readelf >/dev/null 2>&1; then READELF="llvm-readelf"
elif command -v readelf >/dev/null 2>&1; then READELF="readelf"; fi
# 本项目自编译 Guest 程序名单（ARCH 2.1 native/guest）
SELF_GUEST_RE='^(guest_init|pc_gfxdemo|pc_testservice|pc_bindertest|t_exec|t_exec_static|t_syscall|t_vpid|pc_soak)(\..*)?$'

if [[ -z "$APK_PATH" ]]; then
  block "(b) APK 原生产物 LOAD Align == 0x4000" "未找到 APK（请设置 APK=/path/to/app-qa.apk）"
elif [[ -z "$READELF" ]]; then
  block "(b) APK 原生产物 LOAD Align == 0x4000" "本机无 readelf / llvm-readelf"
else
  echo "apk=$APK_PATH" > "$EVDIR/align_check.txt"
  echo "apk_sha256=$(sha256_of "$APK_PATH")" >> "$EVDIR/align_check.txt"
  echo "readelf=$READELF" >> "$EVDIR/align_check.txt"
  XDIR="$EVDIR/apk_unpacked"; rm -rf "$XDIR"; mkdir -p "$XDIR"
  unzip -q -o "$APK_PATH" -d "$XDIR" || true
  # assets 内若有压缩包，展开以便查找 Guest 程序
  if [[ -d "$XDIR/assets" ]]; then
    find "$XDIR/assets" -type f \( -name '*.zip' -o -name '*.tar' -o -name '*.tar.zst' -o -name '*.zst' \) > "$EVDIR/assets_archives.txt" || true
    while IFS= read -r a; do
      [[ -n "$a" ]] || continue
      sub="$a.unpacked"; mkdir -p "$sub"
      case "$a" in
        *.zip) unzip -q -o "$a" -d "$sub" 2>/dev/null || true ;;
        *.tar) tar -xf "$a" -C "$sub" 2>/dev/null || true ;;
        *.zst) if command -v zstd >/dev/null 2>&1; then zstd -dc "$a" 2>/dev/null | tar -xf - -C "$sub" 2>/dev/null || true; fi ;;
      esac
    done < "$EVDIR/assets_archives.txt"
  fi
  CHECKED=0; BAD=0; EXEMPT=0; LIBN=0; GUESTN=0
  : > "$EVDIR/align_self_built.txt"; : > "$EVDIR/align_exempt_gsi.txt"
  # 判断是否 ELF
  is_elf() { [[ "$(head -c 4 "$1" 2>/dev/null | od -An -tx1 | tr -d ' \n')" == "7f454c46" ]]; }
  # 输出该 ELF 所有 LOAD 段 Align（最后一列）
  load_aligns() { "$READELF" -lW "$1" 2>/dev/null | awk '$1=="LOAD" {print $NF}'; }
  check_self() {
    local f="$1" al bad=0 x
    al="$(load_aligns "$f")"
    CHECKED=$((CHECKED+1))
    if [[ -z "$al" ]]; then echo "NO_LOAD  ${f#$XDIR/}" >> "$EVDIR/align_self_built.txt"; BAD=$((BAD+1)); return; fi
    for x in $al; do [[ "$x" == "0x4000" ]] || bad=1; done
    if (( bad )); then BAD=$((BAD+1)); echo "FAIL  ${f#$XDIR/}  aligns=$(echo $al | tr '\n' ' ')" >> "$EVDIR/align_self_built.txt"
    else echo "OK    ${f#$XDIR/}  aligns=$(echo $al | tr '\n' ' ')" >> "$EVDIR/align_self_built.txt"; fi
  }
  # b1. lib/*/*.so 全部视为本项目产物
  find "$XDIR/lib" -type f -name '*.so' 2>/dev/null | sort > "$EVDIR/apk_libs.txt" || true
  while IFS= read -r f; do
    [[ -f "$f" ]] || continue
    LIBN=$((LIBN+1)); check_self "$f"
  done < "$EVDIR/apk_libs.txt"
  # 4 个 libphantom_*.so 必须存在（ARCH 2.1 打包要点）
  for n in libphantom_init.so libphantom_binderd.so libphantom_ulx.so libphantom_jni.so; do
    if grep -q "/$n\$" "$EVDIR/apk_libs.txt"; then pass "(b) APK 含 $n" "存在"
    else fail "(b) APK 含 $n" "APK lib/ 下未找到 $n"; fi
  done
  # b2. assets 内文件：自编译 Guest 程序检查；其他 ELF 记为 GSI 豁免
  find "$XDIR/assets" -type f 2>/dev/null | sort > "$EVDIR/apk_assets.txt" || true
  while IFS= read -r f; do
    [[ -f "$f" ]] || continue
    is_elf "$f" || continue
    bn="$(basename "$f")"
    if [[ "$bn" =~ $SELF_GUEST_RE ]]; then GUESTN=$((GUESTN+1)); check_self "$f"
    else EXEMPT=$((EXEMPT+1)); echo "EXEMPT  ${f#$XDIR/}  aligns=$(load_aligns "$f" | tr '\n' ' ')" >> "$EVDIR/align_exempt_gsi.txt"; fi
  done < "$EVDIR/apk_assets.txt"
  echo "lib_so=$LIBN self_guest=$GUESTN checked=$CHECKED bad=$BAD exempt=$EXEMPT" >> "$EVDIR/align_check.txt"
  if (( LIBN == 0 )); then fail "(b) APK 原生产物 LOAD Align == 0x4000" "APK 内没有 lib/*.so"
  elif (( BAD > 0 )); then fail "(b) 本项目自编译产物 LOAD Align == 0x4000" "检查 $CHECKED 个，不合格 $BAD 个，见 align_self_built.txt"
  else pass "(b) 本项目自编译产物 LOAD Align == 0x4000" "检查 $CHECKED 个全部 0x4000（lib=$LIBN guest=${GUESTN}），GSI 豁免 $EXEMPT 个"; fi
  if (( GUESTN == 0 )); then review "(b) assets 内自编译 Guest 程序对齐" "assets 中未按名字找到 guest_init/pc_*/t_* 程序；若 Guest 程序以其他方式部署，请人工核对"; fi
fi

# ======================= (c) 30 分钟稳定性 =======================
if [[ "$SKIP_SOAK" == "1" ]]; then
  block "(c) 30 分钟周期负载稳定性" "SKIP_SOAK=1，未执行"
  finish_item
fi
require_device
require_gsh

if PIDS="$(start_fresh_engine 30)"; then
  INIT_PID="${PIDS%% *}"; BINDERD_PID="${PIDS##* }"
  pass "(c) 冷启动引擎" "init_pid=$INIT_PID binderd_pid=$BINDERD_PID"
else
  fail "(c) 冷启动引擎" "30s 内未出现监督进程与 binderd"; finish_item
fi
sleep 3
clear_logcat

# 基线 vpid（空闲命令行）
dump_diag "$INIT_PID"
pull_app_file files/diag/vpid.json "$EVDIR/vpid_soak_before.json" || true
LIVE_BASE="$(json_get "$EVDIR/vpid_soak_before.json" live 2>/dev/null || echo NA)"

# pc_gfxdemo 由 pc_soak 自己 fork 并在结束时 SIGTERM（native/guest/pc_soak.c），这里不再单独启动，避免两个绘制进程并发写帧缓冲

# 负载驱动：优先 LOAD_DRIVER_CMD；否则若 Guest 内存在 pc_soak 则用之；否则 QA 用基础命令组合模拟周期负载
DRIVER="${LOAD_DRIVER_CMD:-}"
if [[ -z "$DRIVER" ]]; then
  set +e; HAS_SOAK="$(gsh_cmd 'ls /data/local/tmp/pc_soak 2>/dev/null')"; set -e
  if echo "$HAS_SOAK" | grep -q 'pc_soak'; then DRIVER="/data/local/tmp/pc_soak --duration $DURATION_SEC"; fi
fi
DRIVER_MODE=fallback
DRIVER_PID=""
if [[ -n "$DRIVER" ]]; then
  DRIVER_MODE=driver
  ( set +e; gsh_cmd "$DRIVER" > "$EVDIR/soak_driver_output.txt" 2>&1 ) &
  DRIVER_PID=$!
  info "(c) 负载驱动" "$DRIVER"
else
  review "(c) 负载模型" "未提供 LOAD_DRIVER_CMD 且 Guest 无 pc_soak：QA 以 gsh 组合命令模拟（每轮 service check、每 10 轮 10 个子进程、每 60 轮 service list/dumpsys），负载强度与 ARCH 6.2 的每 1s 100 次事务(5 次传 fd)不完全等价，需开发交付负载驱动后复测"
fi

echo "t_sec,pss_kb,init_fd,binderd_fd,guest_fd_total,txn_total,txn_failed,vpid_live,engine_alive" > "$EVDIR/soak_timeseries.csv"
pss_of() { shell_cmd "dumpsys meminfo $PKG" | awk '/TOTAL PSS:/ {print $3; exit} /^ *TOTAL / {print $2; exit}'; }
sample() {
  local t="$1" pss ifd bfd gfd tt tf vl alive=1 bj
  pss="$(pss_of)"; ifd="$(fd_count "$INIT_PID")"; bfd="$(fd_count "$BINDERD_PID")"
  gfd="$(run_as 'n=0; for p in /proc/[0-9]*; do e=$(readlink $p/exe 2>/dev/null); case "$e" in *libphantom_ulx.so*) c=$(ls $p/fd 2>/dev/null | wc -l); n=$((n+c));; esac; done; echo $n' | tr -dc '0-9')"
  dump_diag "$INIT_PID"
  bj="$EVDIR/binderd_t${t}.json"; pull_app_file files/diag/binderd.json "$bj" || true
  pull_app_file files/diag/vpid.json "$EVDIR/vpid_t${t}.json" || true
  tt="$(json_get "$bj" txn_total 2>/dev/null || echo NA)"; tf="$(json_get "$bj" txn_failed 2>/dev/null || echo NA)"
  vl="$(json_get "$EVDIR/vpid_t${t}.json" live 2>/dev/null || echo NA)"
  proc_exe "$INIT_PID" | grep -q libphantom_init || alive=0
  echo "$t,${pss:-NA},${ifd:-NA},${bfd:-NA},${gfd:-NA},$tt,$tf,$vl,$alive" >> "$EVDIR/soak_timeseries.csv"
}

T0="$(now_epoch)"
NEXT_SAMPLE=60
sample 0
LOAD_CALLS=0
while :; do
  EL="$(elapsed_since "$T0")"
  if ! gt_num "$DURATION_SEC" "$EL"; then break; fi
  if [[ "$DRIVER_MODE" == fallback ]]; then
    # 每轮约 1s：小批 binder 查询
    set +e; gsh_cmd 'service check pc.test' >/dev/null 2>&1; set -e
    LOAD_CALLS=$((LOAD_CALLS+1))
    if (( LOAD_CALLS % 10 == 0 )); then
      set +e; gsh_cmd 'i=0; while [ $i -lt 10 ]; do sh -c "exit 0" & i=$((i+1)); done; wait' >/dev/null 2>&1; set -e
    fi
    if (( LOAD_CALLS % 60 == 0 )); then
      set +e; gsh_cmd 'service list; dumpsys pc.test' >> "$EVDIR/soak_periodic_service.txt" 2>&1; set -e
    fi
  else
    sleep 1
  fi
  EL="$(elapsed_since "$T0")"; T_INT="${EL%%.*}"
  if (( T_INT >= NEXT_SAMPLE )); then
    sample "$NEXT_SAMPLE"
    NEXT_SAMPLE=$((NEXT_SAMPLE+60))
  fi
done
sample "$DURATION_SEC"
if [[ -n "$DRIVER_PID" ]]; then wait "$DRIVER_PID" 2>/dev/null || true; fi
if [[ "$DRIVER_MODE" == driver && -s "$EVDIR/soak_driver_output.txt" ]]; then
  # 交付约定：pc_soak 结束输出 "pc_soak: summary duration=<s> txn_ok=.. txn_failed=.. fd_ok=.. fd_failed=.. spawn_ok=.. spawn_failed=.. failed=.. result=PASS|FAIL"
  SOAK_SUM="$(grep -E '^pc_soak: summary ' "$EVDIR/soak_driver_output.txt" | tail -n1 || true)"
  echo "${SOAK_SUM:-<无 summary 行>}" > "$EVDIR/soak_summary.txt"
  if [[ -z "$SOAK_SUM" ]]; then fail "(c) pc_soak 输出 summary" "驱动输出中无 'pc_soak: summary' 行，见 soak_driver_output.txt"
  elif echo "$SOAK_SUM" | grep -q 'failed=0' && echo "$SOAK_SUM" | grep -q 'result=PASS'; then pass "(c) pc_soak summary failed=0 result=PASS" "$SOAK_SUM"
  else fail "(c) pc_soak summary failed=0 result=PASS" "$SOAK_SUM"; fi
  if grep -q 'GSH_ERROR:' "$EVDIR/soak_driver_output.txt"; then fail "(c) pc_soak 经 gsh 执行无入口错误" "$(grep 'GSH_ERROR:' "$EVDIR/soak_driver_output.txt" | head -n1)"; fi
fi
cat "$EVDIR/soak_timeseries.csv"

# ---------- 停止前抓日志 ----------
save_logcat "$EVDIR/logcat_soak.txt"
pull_app_file files/logs/guest.log "$EVDIR/guest_soak.log" || true
pull_app_file files/diag/frames.csv "$EVDIR/frames_soak.csv" || true

# ---------- 挂载命名空间一致性（ARCH 6.3），停止前检查 ----------
APP_PID="$(shell_cmd "pidof $PKG" | awk '{print $1}')"
NS_INIT="$(run_as "readlink /proc/$INIT_PID/ns/mnt")"
NS_APP=""
if [[ -n "$APP_PID" ]]; then NS_APP="$(run_as "readlink /proc/$APP_PID/ns/mnt" 2>/dev/null || true)"; fi
{ echo "app_pid=${APP_PID:-?} ns_app=$NS_APP"; echo "init_pid=$INIT_PID ns_init=$NS_INIT"; } > "$EVDIR/mnt_ns.txt"
if [[ "$NS_INIT" == mnt:* && "$NS_INIT" == "$NS_APP" ]]; then pass "(a) 监督进程 mnt namespace 与 App 进程相同" "$NS_INIT"
elif [[ "$NS_APP" != mnt:* ]]; then review "(a) 监督进程 mnt namespace 与 App 进程相同" "读不到 App 进程 ns（app_pid=${APP_PID:-?}），见 mnt_ns.txt"
else fail "(a) 监督进程 mnt namespace 与 App 进程相同" "init=$NS_INIT app=$NS_APP"; fi

# ---------- 停止并检查残留 ----------
app_force_stop
sleep 2
residual_procs > "$EVDIR/residual_after_stop.txt" || true

# ---------- 判定 ----------
LOGS="$EVDIR/soak_issues.txt"; : > "$LOGS"
grep -nE 'Fatal signal|FATAL EXCEPTION|SIGSEGV|SIGABRT|ANR in|beginning of crash' "$EVDIR/logcat_soak.txt" >> "$LOGS" || true
grep -nE 'EMFILE|Too many open files' "$EVDIR/logcat_soak.txt" >> "$LOGS" || true
[[ -s "$EVDIR/guest_soak.log" ]] && grep -nE 'EMFILE|Too many open files' "$EVDIR/guest_soak.log" >> "$LOGS" || true
grep -nE "PhantomProcessRecord|am_kill.*phantom|lowmemorykiller|lmkd.*(kill|Kill)|Killing .*$PKG|am_proc_died.*$PKG" "$EVDIR/logcat_soak.txt" >> "$LOGS" || true
grep -nE 'tombstone|Tombstone written' "$EVDIR/logcat_soak.txt" >> "$LOGS" || true
if [[ -s "$LOGS" ]]; then fail "(c) 无 tombstone/crash/EMFILE/PPK/LMKD kill" "$(wc -l < "$LOGS") 条可疑记录，见 soak_issues.txt"
else pass "(c) 无 tombstone/crash/EMFILE/PPK/LMKD kill" "0 条"; fi
grep -E 'avc:.*execmod' "$EVDIR/logcat_soak.txt" > "$EVDIR/execmod_lines.txt" || true # PC_ALLOW: QA AC-08 红线扫描
if [[ -s "$EVDIR/execmod_lines.txt" ]]; then fail "(a) logcat 无 execmod" "见 execmod_lines.txt"; else pass "(a) logcat 无 execmod" "0 条"; fi # PC_ALLOW: QA AC-08 红线扫描

DEAD="$(awk -F, 'NR>1 && $9==0 {c++} END{print c+0}' "$EVDIR/soak_timeseries.csv")"
check_eq "(c) 全程监督进程存活" "$DEAD" "0"

SUM_SRC=""
if [[ -s "$EVDIR/soak_summary.txt" ]]; then SUM_SRC="$EVDIR/soak_summary.txt"
elif [[ -s "$EVDIR/soak_driver_output.txt" ]]; then SUM_SRC="$EVDIR/soak_driver_output.txt"; fi
set +e
TF_RES="$(eval_ac08_txn_failed "$EVDIR/soak_timeseries.csv" "$SUM_SRC")"
TF_RC=$?
set -e
TF_MSG="${TF_RES#*$'\t'}"
if (( TF_RC == 0 )); then pass "(c) txn_failed == 0（H-02 双源核验）" "$TF_MSG"
else fail "(c) txn_failed == 0（H-02 双源核验）" "$TF_MSG"; fi
TT_FIRST="$(awk -F, 'NR==2 {print $6}' "$EVDIR/soak_timeseries.csv")"; TT_LAST="$(awk -F, 'END {print $6}' "$EVDIR/soak_timeseries.csv")"
if [[ "$TT_FIRST" =~ ^[0-9]+$ && "$TT_LAST" =~ ^[0-9]+$ ]] && (( TT_LAST > TT_FIRST )); then pass "(c) 负载非空转（txn_total 持续增长）" "txn_total $TT_FIRST -> $TT_LAST"
else fail "(c) 负载非空转（txn_total 持续增长）" "txn_total ${TT_FIRST} -> ${TT_LAST}"; fi

# FD 不增：取 1 分钟样本与最后一个样本比较
fd_cmp() {
  local col="$1" name="$2" a b
  a="$(awk -F, -v c="$col" 'NR>1 && $1+0>=60 {print $c; exit}' "$EVDIR/soak_timeseries.csv")"
  b="$(awk -F, -v c="$col" 'END {print $c}' "$EVDIR/soak_timeseries.csv")"
  if [[ "$a" =~ ^[0-9]+$ && "$b" =~ ^[0-9]+$ ]]; then
    if (( b <= a )); then pass "(c) $name FD 不增（1 分钟 vs 结束）" "$a -> $b"; else fail "(c) $name FD 不增（1 分钟 vs 结束）" "$a -> $b"; fi
  else fail "(c) $name FD 不增（1 分钟 vs 结束）" "采样缺失：$a -> $b"; fi
}
fd_cmp 3 监督进程
fd_cmp 4 binderd

# PSS 增长 <= 20%
P1="$(awk -F, 'NR>1 && $1+0>=60 {print $2; exit}' "$EVDIR/soak_timeseries.csv")"; P2="$(awk -F, 'END {print $2}' "$EVDIR/soak_timeseries.csv")"
if [[ "$P1" =~ ^[0-9]+$ && "$P2" =~ ^[0-9]+$ && "$P1" != 0 ]]; then
  GROWTH="$(python3 -c "print(round(($P2-$P1)*100.0/$P1, 2))")"
  if python3 -c "import sys; sys.exit(0 if $GROWTH <= 20 else 1)"; then pass "(c) PSS 增长 <= 20%（1 分钟 vs 结束）" "PSS $P1 -> $P2 KB，增长 ${GROWTH}%"
  else fail "(c) PSS 增长 <= 20%（1 分钟 vs 结束）" "PSS $P1 -> $P2 KB，增长 ${GROWTH}%"; fi
else
  fail "(c) PSS 增长 <= 20%（1 分钟 vs 结束）" "PSS 采样缺失：${P1:-NA} -> ${P2:-NA}（非 root 下 dumpsys meminfo 可能受限）"
fi

# 停止后 vpid 残留：以结束时 live 与基线比较
LIVE_END="$(awk -F, 'END {print $8}' "$EVDIR/soak_timeseries.csv")"
if [[ "$LIVE_BASE" =~ ^[0-9]+$ && "$LIVE_END" =~ ^[0-9]+$ ]]; then
  check_eq "(c) 结束时 vpid live == 基线（无残留）" "$LIVE_END" "$LIVE_BASE"
else
  fail "(c) 结束时 vpid live == 基线（无残留）" "基线=$LIVE_BASE 结束=$LIVE_END"
fi
if [[ -s "$EVDIR/residual_after_stop.txt" ]]; then fail "(c) force-stop 后无 PhantomCore 残留进程" "$(wc -l < "$EVDIR/residual_after_stop.txt") 个残留，见 residual_after_stop.txt"
else pass "(c) force-stop 后无 PhantomCore 残留进程" "0 个"; fi

# 时长确认
if (( DURATION_SEC >= 1800 )); then info "(c) 运行时长" "${DURATION_SEC}s"; else review "(c) 运行时长" "DURATION_SEC=$DURATION_SEC < 1800，不能作为正式 30 分钟验收"; fi
finish_item
