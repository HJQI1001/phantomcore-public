#!/usr/bin/env bash
# AC-08 页对齐与稳定性。
# 用法：tools/ac/ac08.sh [DURATION_SEC]，默认 1800。
# 步骤：redline_scan + check_align -> 冷启动 -> 在 Guest 内启动负载驱动
#       /data/local/tmp/pc_soak --duration <DURATION_SEC>
#       （每 1s 100 次 binder 事务，其中 5 次传 fd；pc_gfxdemo 持续绘制；
#         每 10s spawn/exit 10 个子进程；每 60s service list; dumpsys pc.test）
#       每 60s 采样 meminfo / fd / binderd.json / vpid.json -> soak_timeseries.csv
set -u; source "$(dirname "$0")/ac_common.sh"
DURATION_SEC="${1:-1800}"
D="$(evdir AC-08)"; meta "$D"
bash "$REPO/tools/redline_scan.sh" > "$D/redline_scan.txt" 2>&1; echo "redline rc=$?"
APK="$(ls "$REPO"/app/build/outputs/apk/qa/*.apk 2>/dev/null | head -n1)"
[ -n "$APK" ] && bash "$REPO/tools/check_align.sh" "$APK" > "$D/check_align.txt" 2>&1
stop_app; sleep 2
adb_s logcat -c </dev/null
start_app
for i in $(seq 1 30); do run_as 'grep -q "PC_READY nonce=" files/logs/guest.log' && break; sleep 1; done
sleep 3
IP="$(init_pid)"; BP="$(binderd_pid)"
echo "init_pid=$IP binderd_pid=$BP"
DRIVER="${LOAD_DRIVER_CMD:-/data/local/tmp/pc_soak --duration $DURATION_SEC}"
( gsh "$DRIVER" > "$D/soak_driver_output.txt" 2>&1 ) &
DP=$!
echo "t_sec,pss_kb,init_fd,binderd_fd,guest_fd_total,txn_total,txn_failed,vpid_live,engine_alive" > "$D/soak_timeseries.csv"
sample() {
  local t="$1" pss ifd bfd gfd tt tf vl alive=1
  pss="$(shell_c "dumpsys meminfo $PKG" | awk '/TOTAL PSS:/ {print $3; exit} /^ *TOTAL / {print $2; exit}')"
  ifd="$(run_as "ls /proc/$IP/fd | wc -l" | tr -dc '0-9')"; bfd="$(run_as "ls /proc/$BP/fd | wc -l" | tr -dc '0-9')"
  gfd="$(run_as 'n=0; for p in /proc/[0-9]*; do e=$(readlink $p/exe 2>/dev/null); case "$e" in *libphantom_ulx.so*) c=$(ls $p/fd 2>/dev/null | wc -l); n=$((n+c));; esac; done; echo $n' | tr -dc '0-9')"
  run_as "kill -USR1 $BP; kill -USR1 $IP"; sleep 1
  tt="$(run_as 'cat files/diag/binderd.json' | grep -oE '"txn_total"[: ]*[0-9]+' | grep -oE '[0-9]+$')"
  tf="$(run_as 'cat files/diag/binderd.json' | grep -oE '"txn_failed"[: ]*[0-9]+' | grep -oE '[0-9]+$')"
  vl="$(run_as 'cat files/diag/vpid.json' | grep -oE '"live"[: ]*[0-9]+' | grep -oE '[0-9]+$')"
  run_as "readlink /proc/$IP/exe" | grep -q libphantom_init || alive=0
  echo "$t,${pss:-NA},${ifd:-NA},${bfd:-NA},${gfd:-NA},${tt:-NA},${tf:-NA},${vl:-NA},$alive" >> "$D/soak_timeseries.csv"
}
T0=$(date +%s)
sample 0
while :; do
  EL=$(( $(date +%s) - T0 ))
  [ "$EL" -ge "$DURATION_SEC" ] && break
  sleep 60
  sample $(( $(date +%s) - T0 ))
done
wait $DP
tail -5 "$D/soak_driver_output.txt"
adb_s logcat -d </dev/null > "$D/logcat_all.txt"
cat "$D/soak_timeseries.csv"
