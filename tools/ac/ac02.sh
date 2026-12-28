#!/usr/bin/env bash
# AC-02 ULX：gsh 执行 t_exec --loop 100 --fdcheck，并收集 avc 拒绝与宿主视角 fd 清单。
set -u; source "$(dirname "$0")/ac_common.sh"
D="$(evdir AC-02)"; meta "$D"
adb_s logcat -c </dev/null
gsh '/data/local/tmp/t_exec --loop 100 --fdcheck' > "$D/t_exec_output.txt"; RC=$?
cat "$D/t_exec_output.txt"; echo "gsh rc=$RC"
adb_s logcat -d </dev/null | grep -E 'avc:.*(execute|execmod)' > "$D/avc_exec.txt" || true
GP="$(run_as 'for p in /proc/[0-9]*; do e=$(readlink $p/exe 2>/dev/null); case "$e" in *libphantom_ulx.so*) echo ${p#/proc/};; esac; done' | head -n1)"
[ -n "$GP" ] && run_as "ls -l /proc/$GP/fd" > "$D/host_view_fd.txt"
exit "$RC"
