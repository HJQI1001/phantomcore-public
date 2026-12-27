#!/usr/bin/env bash
# AC-01 引导与探针：收集 exe、页大小、probe.json、limits、PPK 日志。
set -u; source "$(dirname "$0")/ac_common.sh"
D="$(evdir AC-01)"; meta "$D"
start_app; sleep 8
IP="$(init_pid)"; BP="$(binderd_pid)"
{
  echo "== getconf PAGE_SIZE"; shell_c 'getconf PAGE_SIZE'
  echo "== uname -r"; shell_c 'uname -r'
  echo "== init exe ($IP)"; run_as "readlink /proc/$IP/exe"
  echo "== binderd exe ($BP)"; run_as "readlink /proc/$BP/exe"
  echo "== init limits"; run_as "cat /proc/$IP/limits"
  echo "== binderd limits"; run_as "cat /proc/$BP/limits"
  echo "== probe.json"; run_as 'cat files/diag/probe.json'
} | tee "$D/ac01_output.txt"
adb_s logcat -d -s PC_PPK </dev/null > "$D/logcat_ppk.txt" 2>&1
echo "evidence: $D"
