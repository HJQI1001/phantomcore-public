#!/usr/bin/env bash
# AC-05 vpid：echo $$ / ps -A 对照，t_vpid --n 1000 前后导出 vpid.json。
set -u; source "$(dirname "$0")/ac_common.sh"
D="$(evdir AC-05)"; meta "$D"
gsh 'echo $$; ps -A' | tee "$D/guest_ps.txt"
run_as 'ps -A' > "$D/host_ps.txt"
IP="$(init_pid)"
run_as "kill -USR1 $IP"; sleep 1; run_as 'cat files/diag/vpid.json' > "$D/vpid_before.json"
gsh '/data/local/tmp/t_vpid --n 1000' | tee "$D/t_vpid_output.txt"
sleep 2
run_as "kill -USR1 $IP"; sleep 1; run_as 'cat files/diag/vpid.json' > "$D/vpid_after.json"
echo "== before"; cat "$D/vpid_before.json"; echo; echo "== after"; cat "$D/vpid_after.json"; echo
