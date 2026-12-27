#!/usr/bin/env bash
# AC-04 binder：服务查询 + pc_bindertest 压测，前后记录 binderd fd 数与 binderd.json。
set -u; source "$(dirname "$0")/ac_common.sh"
D="$(evdir AC-04)"; meta "$D"
adb_s logcat -c </dev/null
gsh 'service list; service check pc.test; dumpsys pc.test' | tee "$D/service_query.txt"
BP="$(binderd_pid)"; IP="$(init_pid)"
run_as "ls /proc/$BP/fd | wc -l" > "$D/binderd_fd_before.txt"
run_as "kill -USR1 $BP" ; sleep 1; run_as 'cat files/diag/binderd.json' > "$D/binderd_before.json"
gsh '/data/local/tmp/pc_bindertest --iters 100000 --threads 4 --fd-every 10 --oneway 10000 --reentry 1000 --death 100' | tee "$D/bindertest_output.txt"
run_as "ls /proc/$BP/fd | wc -l" > "$D/binderd_fd_after.txt"
run_as "kill -USR1 $BP"; sleep 1; run_as 'cat files/diag/binderd.json' > "$D/binderd_after.json"
echo "binderd fd before=$(cat "$D/binderd_fd_before.txt") after=$(cat "$D/binderd_fd_after.txt") init_pid=$IP"
adb_s logcat -d </dev/null > "$D/logcat_all.txt"
