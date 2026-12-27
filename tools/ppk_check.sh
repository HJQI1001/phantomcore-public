#!/usr/bin/env bash
# tools/ppk_check.sh —— 经 adb 读取 PPK（Phantom Process Killer）相关设置，判定并回写 ppk.json。
# 用法：[ADB_SERIAL=xxx] [PKG=io.github.shtouq.phantomcore] tools/ppk_check.sh
# 判 LIFTED：settings_enable_monitor_phantom_procs=false 且 max_phantom_processes=2147483647；否则 NOT_LIFTED。
# 回写：run-as $PKG files/diag/ppk.json（监督进程 probe.json 读取该文件）。
set -u
PKG="${PKG:-io.github.shtouq.phantomcore}"
ADB="${ADB_BIN:-adb}"
adb_s() { if [ -n "${ADB_SERIAL:-}" ]; then "$ADB" -s "$ADB_SERIAL" "$@"; else "$ADB" "$@"; fi; }
MON="$(adb_s shell settings get global settings_enable_monitor_phantom_procs </dev/null 2>&1 | tr -d '\r' | head -n1)"
MAX="$(adb_s shell /system/bin/device_config get activity_manager max_phantom_processes </dev/null 2>&1 | tr -d '\r' | head -n1)"
if [ "$MON" = "false" ] && [ "$MAX" = "2147483647" ]; then STATE=LIFTED; else STATE=NOT_LIFTED; fi
TS="$(TZ=Asia/Shanghai date '+%F %T %z')"
JSON="{\"ppk_state\":\"$STATE\",\"settings_enable_monitor_phantom_procs\":\"$MON\",\"max_phantom_processes\":\"$MAX\",\"source\":\"ppk_check.sh\",\"checked_at\":\"$TS\"}"
echo "$JSON"
if adb_s shell "run-as $PKG sh -c 'mkdir -p files/diag && cat > files/diag/ppk.json'" <<EOF2 >/dev/null 2>&1
$JSON
EOF2
then echo "ppk.json written to $PKG files/diag/ppk.json"; else echo "warning: cannot write ppk.json via run-as"; fi
echo "PC_PPK state=$STATE source=ppk_check.sh"
[ "$STATE" = LIFTED ]
