#!/usr/bin/env bash
# AC-06 上屏：启动 pc_gfxdemo，两张相隔 10s 截图，60s 录屏，导出 frames.csv。
set -u; source "$(dirname "$0")/ac_common.sh"
D="$(evdir AC-06)"; meta "$D"
gsh '/data/local/tmp/pc_gfxdemo &' > "$D/gfxdemo_start.txt"
sleep 2
adb_s exec-out screencap -p > "$D/t0.png"
sleep 10
adb_s exec-out screencap -p > "$D/t10.png"
adb_s shell screenrecord --time-limit 60 /sdcard/ac06.mp4 </dev/null
adb_s pull /sdcard/ac06.mp4 "$D/ac06.mp4" >/dev/null 2>&1
run_as 'cat files/diag/frames.csv' > "$D/frames.csv"
shell_c 'dumpsys SurfaceFlinger --list' > "$D/sf_list.txt"
wc -l "$D/frames.csv"; ls -l "$D"
