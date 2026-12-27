#!/usr/bin/env bash
# AC-03 拦截：gsh 执行 t_syscall，运行期间读取 Guest 进程 status。
set -u; source "$(dirname "$0")/ac_common.sh"
D="$(evdir AC-03)"; meta "$D"
adb_s logcat -c </dev/null
( gsh '/data/local/tmp/t_syscall --all --sigsys-abuse --threads 8' > "$D/t_syscall_output.txt"; echo "gsh rc=$?" >> "$D/t_syscall_output.txt" ) &
P=$!
sleep 5
: > "$D/guest_status.txt"
for gp in $(run_as 'for p in /proc/[0-9]*; do e=$(readlink $p/exe 2>/dev/null); case "$e" in *libphantom_ulx.so*) echo ${p#/proc/};; esac; done'); do
  echo "== /proc/$gp/status" >> "$D/guest_status.txt"; run_as "grep -E '^(Name|Seccomp|TracerPid):' /proc/$gp/status" >> "$D/guest_status.txt"
done
wait $P
cat "$D/t_syscall_output.txt"; cat "$D/guest_status.txt"
adb_s logcat -d </dev/null > "$D/logcat_all.txt"
