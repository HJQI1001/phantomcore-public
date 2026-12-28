#!/usr/bin/env bash
# =============================================================================
# verify_ac02.sh —— AC-02 M2 ARM64 ULX 用户态 ELF 加载器（独立验收）
# 判据（PRD v1.1 AC-02 / ARCH 6.2）：
#   - 负对照：宿主直接 execve 可写目录 Guest 二进制 -> Permission denied / EACCES
#   - 经 ULX：t_exec --loop 100 --fdcheck 连续 100 次成功率 100%，退出码/输出正确
#   - 动态、静态、#!（2 层）、嵌套 execve 3 层都通过
#   - AT_PAGESZ == 4096 # PC_ALLOW: QA AC-02 验收断言
#   - FD_CLOEXEC：带 CLOEXEC 的 fd execve 后 EBADF，不带的仍可读出原 token
#   - Cloaked FD：新镜像内仍有效（FDMAP_DUMP）；Guest ls /proc/self/fd 看不到；close 返回 EBADF
#   - 宿主视角 run-as ls -l /proc/<guest_pid>/fd 能看到高槽位 fd
#   - logcat -b all 无针对目标的 avc execute/execmod 拒绝 # PC_ALLOW: QA AC-02 验收断言
# 可覆盖：T_EXEC_OUT（Guest 内 t_exec 输出文件路径，若 t_exec 支持 --loop 常驻则用于抓 fd 视角）
# 回放模式：verify_ac02.sh --replay-neg <neg_direct_exec.txt>（离线复核 H-01 负对照判定，无需 adb）
# =============================================================================
set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

# eval_ac02_neg_file <file>：依据 __RC、summary 行与 dynamic ok/total 判定负对照（H-01）
# 输出：<PASS|FAIL>\t<说明>（说明中必含 target_started=yes/no）；返回 0=负对照成立，1=FAIL/取值失败
eval_ac02_neg_file() {
  local f="$1"
  if [[ ! -f "$f" ]]; then
    printf 'FAIL\t取值失败：文件不存在：%s target_started=no\n' "$f"
    return 1
  fi
  local rc target_started dyn_pair dyn_ok dyn_total
  rc="$(tr -d '\r' < "$f" | sed -n 's/^__RC=\([0-9][0-9]*\)$/\1/p' | tail -n1 || true)"
  if [[ ! "$rc" =~ ^[0-9]+$ ]]; then
    printf 'FAIL\t取值失败：输出缺少 __RC 退出码行\n'
    return 1
  fi
  if tr -d '\r' < "$f" | grep -q 't_exec: summary'; then
    target_started="yes"
  else
    target_started="no"
  fi
  dyn_pair="$(tr -d '\r' < "$f" | grep -oE 'dynamic[[:space:]]+[0-9]+/[0-9]+' | tail -n1 || true)"
  if [[ -n "$dyn_pair" ]]; then
    dyn_ok="$(printf '%s' "$dyn_pair" | sed -E 's/^dynamic[[:space:]]+([0-9]+)\/([0-9]+)$/\1/')"
    dyn_total="$(printf '%s' "$dyn_pair" | sed -E 's/^dynamic[[:space:]]+([0-9]+)\/([0-9]+)$/\2/')"
    if (( dyn_ok > 0 )); then
      printf 'FAIL\t负对照不成立：直接执行 dynamic 成功 %s/%s > 0，rc=%s target_started=%s\n' "$dyn_ok" "$dyn_total" "$rc" "$target_started"
      return 1
    elif (( rc == 0 )); then
      printf 'FAIL\t负对照不成立：退出码为 0，dynamic=%s/%s target_started=%s\n' "$dyn_ok" "$dyn_total" "$target_started"
      return 1
    elif (( dyn_total > 0 )); then
      printf 'PASS\t负对照成立（链路不可用）：rc=%s dynamic=%s/%s target_started=%s\n' "$rc" "$dyn_ok" "$dyn_total" "$target_started"
      return 0
    fi
  fi
  if [[ "$rc" == "126" && "$target_started" == "no" ]]; then
    printf 'PASS\t负对照成立（目标无法执行）：rc=126 target_started=no\n'
    return 0
  elif [[ "$rc" == "0" ]]; then
    printf 'FAIL\t负对照不成立：rc=0 target_started=%s\n' "$target_started"
    return 1
  fi
  printf 'FAIL\t取值失败：rc=%s target_started=%s 且缺少 dynamic ok/total 行\n' "$rc" "$target_started"
  return 1
}

if [[ "${1:-}" == "--replay-neg" ]]; then
  [[ $# -ge 2 ]] || { echo "usage: $0 --replay-neg <neg_direct_exec.txt>" >&2; exit 2; }
  set +e
  REP_OUT="$(eval_ac02_neg_file "$2")"
  REP_RC=$?
  set -e
  REP_ST="${REP_OUT%%$'\t'*}"
  REP_MSG="${REP_OUT#*$'\t'}"
  printf '[%s] %s\n' "$REP_ST" "$REP_MSG"
  exit "$REP_RC"
fi

init_evidence AC-02
collect_meta "$EVDIR"
require_device
require_gsh

# ---------- 1. 冷启动 ----------
if PIDS="$(start_fresh_engine 30)"; then
  INIT_PID="${PIDS%% *}"; BINDERD_PID="${PIDS##* }"
  pass "冷启动引擎" "init_pid=$INIT_PID binderd_pid=$BINDERD_PID"
else
  fail "冷启动引擎" "30s 内未出现监督进程与 binderd"; finish_item
fi
sleep 3

# ---------- 2. 负对照：宿主 W^X ----------
TBIN=files/guest/rootfs/data/local/tmp/t_exec
LS_T="$(run_as "ls -l $TBIN 2>&1")"; echo "$LS_T" > "$EVDIR/neg_target_ls.txt"
if ! echo "$LS_T" | grep -q 't_exec'; then
  fail "负对照目标文件存在" "$TBIN 不存在：$LS_T"
else
  # 直接让 run-as shell exec 该文件；同时记录文件类型（静态/动态）
  NEG="$(adb_cmd shell "run-as $PKG sh -c $(printf '%q' "$TBIN --help; echo __RC=\$?")" </dev/null 2>&1 | tr -d '\r' || true)"
  printf '%s\n' "$NEG" > "$EVDIR/neg_direct_exec.txt"
  set +e
  NEG_RES="$(eval_ac02_neg_file "$EVDIR/neg_direct_exec.txt")"
  NEG_EVAL_RC=$?
  set -e
  NEG_MSG="${NEG_RES#*$'\t'}"
  if (( NEG_EVAL_RC == 0 )); then
    pass "负对照：宿主直接 execve 可写目录 t_exec 判定（H-01）" "$NEG_MSG"
  else
    fail "负对照：宿主直接 execve 可写目录 t_exec 判定（H-01）" "${NEG_MSG}；输出见 neg_direct_exec.txt"
  fi
fi

# ---------- 3. 正对照：经 ULX 100 次 ----------
clear_logcat
GUEST_PID_BEFORE="$(resolve_pid guest_init 'libphantom_ulx\.so' || true)"
set +e
OUT="$(gsh_cmd '/data/local/tmp/t_exec --loop 100 --fdcheck')"; GSH_RC=$?
set -e
printf '%s\n' "$OUT" > "$EVDIR/t_exec_output.txt"
save_logcat "$EVDIR/logcat_all.txt"
if (( GSH_RC == 127 )) && grep -q GSH_MISSING "$EVDIR/t_exec_output.txt"; then
  block "t_exec 执行" "gsh 入口缺失"; finish_item
fi

# 3.1 100/100：优先匹配 100/100，其次匹配 pass=100 / 100 passed 等
if grep -Eq '(^|[^0-9])100[[:space:]]*/[[:space:]]*100([^0-9]|$)' "$EVDIR/t_exec_output.txt"; then
  pass "ULX 连续 100 次成功率 100/100" "$(grep -E '100[[:space:]]*/[[:space:]]*100' "$EVDIR/t_exec_output.txt" | head -n1)"
else
  fail "ULX 连续 100 次成功率 100/100" "输出中未找到 100/100 汇总（gsh rc=${GSH_RC}），见 t_exec_output.txt"
fi
if grep -qiE '(^|[^a-z])(FAIL|FAILED)([^a-z]|$)' "$EVDIR/t_exec_output.txt" && ! grep -qiE 'fail(ed)?[=: ]+0([^0-9]|$)' "$EVDIR/t_exec_output.txt"; then
  fail "t_exec 输出无 FAIL" "输出含 FAIL，见 t_exec_output.txt"
else
  pass "t_exec 输出无 FAIL" "未见失败标记"
fi

# 3.2 动态 / 静态 / #! 2 层 / 嵌套 execve 3 层
check_kw() {
  local name="$1" re="$2"
  local line
  line="$(grep -iE "$re" "$EVDIR/t_exec_output.txt" | head -n3 | tr '\n' ' ' || true)"
  if [[ -z "$line" ]]; then
    fail "$name" "输出中没有对应记录（正则 ${re}），无法证明该项已测"
  elif echo "$line" | grep -qiE 'fail|error|✗'; then
    fail "$name" "$line"
  else
    pass "$name" "$line"
  fi
}
check_kw "动态链接 ELF 经 ULX 加载" 'dynamic|dyn|动态'
check_kw "静态链接 ELF 经 ULX 加载" 'static|静态'
check_kw "#! 脚本 2 层递归加载" 'shebang|#!|脚本'
check_kw "嵌套 execve 3 层" 'nest|嵌套'

# 3.3 AT_PAGESZ
AT="$(grep -oE 'AT_PAGESZ[=: ]+[0-9]+' "$EVDIR/t_exec_output.txt" | grep -oE '[0-9]+$' | sort -u | tr '\n' ' ' | sed 's/ $//' || true)"
if [[ "$AT" == "4096" ]]; then pass "AT_PAGESZ == 4096" "AT_PAGESZ=$AT" # PC_ALLOW: QA AC-02 验收断言
else fail "AT_PAGESZ == 4096" "输出中 AT_PAGESZ=${AT:-<未出现>}"; fi # PC_ALLOW: QA AC-02 验收断言

# 3.4 FD_CLOEXEC 与 Cloaked FD
check_kw "FD_CLOEXEC：带 CLOEXEC 的 fd 在 execve 后 EBADF" 'cloexec'
check_kw "Cloaked FD：新镜像内仍有效" 'cloak|FDMAP_DUMP'
if grep -qiE 'cloak' "$EVDIR/t_exec_output.txt"; then
  if grep -iE 'cloak' "$EVDIR/t_exec_output.txt" | grep -qiE 'hidden|invisible|不可见|not (listed|visible)|EBADF'; then
    pass "Cloaked FD 对 Guest 隐藏且 close 返回 EBADF" "$(grep -iE 'cloak' "$EVDIR/t_exec_output.txt" | grep -iE 'hidden|invisible|不可见|not (listed|visible)|EBADF' | head -n2 | tr '\n' ' ')"
  else
    review "Cloaked FD 对 Guest 隐藏且 close 返回 EBADF" "有 cloak 记录但未见 hidden/EBADF 关键字，需人工核对 t_exec_output.txt"
  fi
fi

# ---------- 4. fd 两视角 ----------
# 宿主视角：找到 Guest 进程（guest_init 或 t_exec），列出 /proc/<pid>/fd
GP="$(resolve_pid guest_init 'libphantom_ulx\.so' || true)"
if [[ -z "$GP" ]]; then GP="$(find_pid_by_exe 't_exec' || true)"; fi
if [[ -n "$GP" ]]; then
  run_as "ls -l /proc/$GP/fd" > "$EVDIR/host_view_guest_fd.txt" 2>&1 || true
  run_as "cat /proc/$GP/limits" > "$EVDIR/guest_limits.txt" 2>&1 || true
  HARD="$(nofile_limits "$GP" | awk '{print $2}')"
  # Cloaked 区间 [hard-256, hard)，统计落在高槽位的 fd
  HIGH="$(run_as "ls /proc/$GP/fd" | awk -v h="${HARD:-0}" 'h>0 && $1+0 >= h-256 {c++} END{print c+0}')"
  echo "nofile_hard=${HARD:-?} high_slot_fd_count=$HIGH" > "$EVDIR/host_view_high_slot.txt"
  if (( HIGH > 0 )); then pass "宿主视角可见高槽位（cloaked 区间）fd" "guest_pid=$GP hard=$HARD 高槽位 fd 数=$HIGH"
  else fail "宿主视角可见高槽位（cloaked 区间）fd" "guest_pid=$GP hard=${HARD:-?} 高槽位 fd 数=0，见 host_view_guest_fd.txt"; fi
else
  fail "宿主视角 Guest 进程 fd 清单" "找不到 Guest 进程 PID"
fi
set +e
gsh_cmd 'ls -l /proc/self/fd' > "$EVDIR/guest_view_self_fd.txt" 2>&1
set -e
review "Guest 视角 ls /proc/self/fd 看不到 cloaked fd" "对照 host_view_guest_fd.txt 与 guest_view_self_fd.txt 人工确认；注意该列表是 sh 自身而非 t_exec"

# ---------- 5. SELinux 拒绝 ----------
grep -E 'avc:.*(execute|execmod)' "$EVDIR/logcat_all.txt" > "$EVDIR/avc_exec.txt" || true # PC_ALLOW: QA AC-02 验收断言
grep -E 'avc:.*(execute|execmod)' "$EVDIR/avc_exec.txt" | grep -E "$PKG|t_exec|phantom|data_app" > "$EVDIR/avc_exec_target.txt" || true # PC_ALLOW: QA AC-02 验收断言
if [[ ! -s "$EVDIR/avc_exec_target.txt" ]]; then
  if [[ -s "$EVDIR/avc_exec.txt" ]]; then
    review "logcat 无针对目标的 avc execute/execmod 拒绝" "有 execute/execmod 拒绝但不属于本包，见 avc_exec.txt，需人工确认" # PC_ALLOW: QA AC-02 验收断言
  else
    pass "logcat 无针对目标的 avc execute/execmod 拒绝" "过滤结果为空" # PC_ALLOW: QA AC-02 验收断言
  fi
else
  fail "logcat 无针对目标的 avc execute/execmod 拒绝" "$(wc -l < "$EVDIR/avc_exec_target.txt") 条命中，见 avc_exec_target.txt" # PC_ALLOW: QA AC-02 验收断言
fi
finish_item
