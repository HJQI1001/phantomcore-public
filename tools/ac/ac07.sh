#!/usr/bin/env bash
# AC-07 冷启动：ROUNDS 次（默认 20）force-stop -> 启动 -> 等待就绪 nonce，再跑 id / ps -A / getprop。
set -u; source "$(dirname "$0")/ac_common.sh"
ROUNDS="${ROUNDS:-20}"; BOOT_TIMEOUT="${BOOT_TIMEOUT:-30}"
D="$(evdir AC-07)"; meta "$D"
echo "round,elapsed_sec,status,nonce" > "$D/boot.csv"
for r in $(seq 1 "$ROUNDS"); do
  stop_app
  for i in $(seq 1 20); do run_as 'ps -A' | grep -q libphantom && sleep 0.5 || break; done
  run_as 'rm -f files/logs/guest.log'
  T0=$(date +%s%N)
  start_app
  status=FAIL; nonce=""
  while :; do
    EL=$(( ($(date +%s%N) - T0) / 1000000 ))
    line="$(run_as 'grep "PC_READY nonce=" files/logs/guest.log' | tail -n1)"
    if [ -n "$line" ]; then nonce="$(echo "$line" | sed -E 's/.*nonce=([^ ,;]+).*/\1/')"; status=OK; break; fi
    [ "$EL" -ge $((BOOT_TIMEOUT*1000)) ] && break
    sleep 0.5
  done
  EL=$(( ($(date +%s%N) - T0) / 1000000 ))
  RD="$D/round_$r"; mkdir -p "$RD"
  sleep 1
  gsh 'id' > "$RD/id.txt"
  gsh 'ps -A' > "$RD/ps.txt"
  gsh 'getprop ro.build.version.sdk' > "$RD/sdk.txt"
  grep -q 'uid=2000(shell)' "$RD/id.txt" || status=FAIL
  echo "$r,$((EL/1000)).$(printf '%03d' $((EL%1000))),$status,$nonce" >> "$D/boot.csv"
done
cat "$D/boot.csv"
echo "ok_rounds=$(grep -c ',OK,' "$D/boot.csv")/$ROUNDS"
