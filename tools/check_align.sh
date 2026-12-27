#!/usr/bin/env bash
# tools/check_align.sh —— 检查本项目自编译产物的 LOAD 段对齐是否全部为 0x4000（16KB）。
# 用法：tools/check_align.sh <app-qa.apk | 目录 | ELF 文件...>
#   APK：检查 lib/**/*.so 与 assets/ 下的 Guest 程序（ELF）。
# 退出码：0 全部通过；1 存在未对齐或没有找到任何 ELF。
set -u
READELF="${LLVM_READELF:-}"
if [ -z "$READELF" ]; then
  for c in llvm-readelf \
           "${ANDROID_NDK_HOME:-/nonexistent}/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-readelf" \
           "${ANDROID_NDK_HOME:-/nonexistent}/toolchains/llvm/prebuilt/darwin-x86_64/bin/llvm-readelf" \
           readelf \
           /opt/homebrew/opt/binutils/bin/readelf; do
    if command -v "$c" >/dev/null 2>&1; then READELF="$c"; break; fi
  done
fi
[ -n "$READELF" ] || { echo "ALIGN FAIL: readelf not found"; exit 1; }
[ $# -ge 1 ] || { echo "usage: $0 <apk|dir|elf...>"; exit 1; }

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
LIST="$TMP/list"
: > "$LIST"
add_elf() {
  if [ "$(od -An -tx1 -N4 "$1" 2>/dev/null | tr -d ' \n')" = "7f454c46" ]; then echo "$2|$1" >> "$LIST"; fi
}
for a in "$@"; do
  if [ -d "$a" ]; then
    while IFS= read -r f; do add_elf "$f" "$f"; done < <(find "$a" -type f ! -path "*/CMakeFiles/*" ! -name "*.o" ! -name "*.a")
  elif [[ "$a" == *.apk ]]; then
    d="$TMP/apk"; mkdir -p "$d"
    unzip -o -q "$a" 'lib/*' 'assets/*' -d "$d" || true
    while IFS= read -r f; do add_elf "$f" "${f#$d/}"; done < <(find "$d" -type f)
  else
    add_elf "$a" "$a"
  fi
done

total=0; bad=0
while IFS='|' read -r name f; do
  [ -n "$f" ] || continue
  total=$((total+1))
  aligns="$("$READELF" -lW "$f" | awk '$1=="LOAD"{print $NF}' | sort -u | tr '\n' ' ')"
  if [ "$aligns" = "0x4000 " ]; then
    echo "OK   $name  LOAD Align: ${aligns% }"
  else
    echo "BAD  $name  LOAD Align: ${aligns:-none}"
    bad=$((bad+1))
  fi
done < "$LIST"
if [ "$total" -eq 0 ]; then echo "ALIGN FAIL: no ELF found"; exit 1; fi
if [ "$bad" -eq 0 ]; then echo "ALIGN PASS: $total ELF, all LOAD Align=0x4000"; exit 0; fi
echo "ALIGN FAIL: $bad/$total ELF not 16KB aligned"
exit 1
