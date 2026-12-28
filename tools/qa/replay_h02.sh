#!/usr/bin/env bash
# =============================================================================
# replay_h02.sh —— 回放验证 H-02（AC-08 txn_failed 双源核验与空值报错）
# 用法：tools/qa/replay_h02.sh [AC-08 证据目录]
# 默认读取：$HOME/phantomcore-qa/evidence_20261226/AC-08
# =============================================================================
set -euo pipefail
QA_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
EV="${1:-$HOME/phantomcore-qa/evidence_20261226/AC-08}"
if [[ ! -d "$EV" ]]; then
  echo "H-02 REPLAY ERROR: 找不到 AC-08 证据目录：$EV" >&2
  exit 2
fi
TMPD="$(mktemp -d)"
trap 'rm -rf "$TMPD"' EXIT

FAILS=0
echo "=== 1. R1 原始证据回放（预期 PASS） ==="
if bash "$QA_DIR/verify_ac08.sh" --replay-txn-failed "$EV"; then
  echo "CASE1_OK"
else
  echo "CASE1_UNEXPECTED_FAIL" >&2; FAILS=$((FAILS+1))
fi

echo "=== 2. 清空 col7、保留 summary（预期 PASS，来源=summary） ==="
awk -F, -v OFS=, 'NR==1{print; next} {$7="NA"; print}' "$EV/soak_timeseries.csv" > "$TMPD/no_col7.csv"
SUM_SRC="$EV/soak_summary.txt"
[[ -s "$SUM_SRC" ]] || SUM_SRC="$EV/soak_driver_output.txt"
OUT2="$(bash "$QA_DIR/verify_ac08.sh" --replay-txn-failed "$TMPD/no_col7.csv" "$SUM_SRC" 2>&1)" && RC2=0 || RC2=$?
echo "$OUT2"
if (( RC2 == 0 )) && echo "$OUT2" | grep -q 'summary'; then
  echo "CASE2_OK"
else
  echo "CASE2_UNEXPECTED_RESULT rc=$RC2" >&2; FAILS=$((FAILS+1))
fi

echo "=== 3. 清空 col7 且移除 summary（预期 FAIL 且报「取值失败」） ==="
: > "$TMPD/empty_summary.txt"
OUT3="$(bash "$QA_DIR/verify_ac08.sh" --replay-txn-failed "$TMPD/no_col7.csv" "$TMPD/empty_summary.txt" 2>&1)" && RC3=0 || RC3=$?
echo "$OUT3"
if (( RC3 != 0 )) && echo "$OUT3" | grep -q '取值失败'; then
  echo "CASE3_OK"
else
  echo "CASE3_UNEXPECTED_RESULT rc=$RC3" >&2; FAILS=$((FAILS+1))
fi

echo "=== 4. col7=0 与 summary=1 不一致（预期 FAIL 且报「不一致」） ==="
printf 'pc_soak: summary duration=1800 txn_ok=100 txn_failed=1 failed=1 result=FAIL\n' > "$TMPD/mismatch_summary.txt"
OUT4="$(bash "$QA_DIR/verify_ac08.sh" --replay-txn-failed "$EV/soak_timeseries.csv" "$TMPD/mismatch_summary.txt" 2>&1)" && RC4=0 || RC4=$?
echo "$OUT4"
if (( RC4 != 0 )) && echo "$OUT4" | grep -q '不一致'; then
  echo "CASE4_OK"
else
  echo "CASE4_UNEXPECTED_RESULT rc=$RC4" >&2; FAILS=$((FAILS+1))
fi

if (( FAILS == 0 )); then
  echo "H-02 REPLAY PASS (4/4)"
  exit 0
else
  echo "H-02 REPLAY FAIL ($FAILS failed)" >&2
  exit 1
fi
