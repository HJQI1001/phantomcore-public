#!/usr/bin/env bash
set -u
cd "$(dirname "$0")/.."
RE='\b4096\b|0x1000\b|PAGE_SIZE|io_uring|SECCOMP_RET_USER_NOTIF|SECCOMP_FILTER_FLAG_NEW_LISTENER|execmod|\bmount[[:space:]]*\(|\bptrace[[:space:]]*\(|\bunshare\b|CLONE_NEW|\bsetns\b|init_module|/dev/kvm|/dev/gunyah'
OUT=$(grep -rnE "$RE" app/src native tools --include='*.[chS]' --include='*.kt' --include='*.xml' --include='*.cmake' --include='*.txt' --include='*.sh' \
      --exclude=redline_scan.sh --exclude-dir=ac | grep -v 'PC_ALLOW:' || true)
[ -z "$OUT" ] && echo "REDLINE PASS" || { echo "$OUT"; exit 1; }
