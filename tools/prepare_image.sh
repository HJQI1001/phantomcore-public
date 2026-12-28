#!/usr/bin/env bash
# 在 Linux x86_64/arm64 电脑或 CI 上运行（不在手机上跑）。依赖: e2fsprogs(debugfs) [erofs-utils(fsck.erofs)] unzip curl sha256sum zstd tar
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
URL="${URL:-https://dl.google.com/developers/android/udc/images/gsi/aosp_arm64-exp-UP1A.231005.007-10754064-68dd726a.zip}"
SHA="${SHA:-68dd726a861678bb5abb251719e7b95632d9d05d4f097e63e094188a81346c29}"
EXPECT_SDK="${EXPECT_SDK:-34}"
PAGESIZE_AGNOSTIC="${PAGESIZE_AGNOSTIC:-0}"
MIN_PS="${MIN_PS:-0}"
RECIPE=""
REQUIRE_16K=0
PRINT_CONFIG=0

while [ "$#" -gt 0 ]; do
  case "$1" in
    --recipe)
      [ "$#" -ge 2 ] || { echo "ERROR: --recipe requires a path" >&2; exit 2; }
      RECIPE="$2"
      shift 2
      ;;
    --recipe=*)
      RECIPE="${1#--recipe=}"
      shift
      ;;
    --require-16k)
      REQUIRE_16K=1
      shift
      ;;
    --print-config)
      PRINT_CONFIG=1
      shift
      ;;
    --)
      shift
      break
      ;;
    -*)
      echo "ERROR: unknown option: $1" >&2
      exit 2
      ;;
    *)
      break
      ;;
  esac
done

# 若指定配方 JSON，则解析并校验字段合法性（防非 HTTPS 或错误哈希）
if [ -n "$RECIPE" ]; then
  if [ ! -f "$RECIPE" ]; then
    echo "ERROR: recipe not found: $RECIPE" >&2
    exit 1
  fi
  EVAL_LINES="$(python3 - "$RECIPE" <<'PY'
import json, re, shlex, sys
data = json.load(open(sys.argv[1], encoding="utf-8"))
url = str(data.get("url", ""))
sha = str(data.get("sha256", "")).lower()
sdk = data.get("expect_sdk")
agnostic = data.get("pagesize_agnostic")
min_ps = data.get("min_page_size", 16384 if agnostic == 1 else 0)
if not url.startswith("https://"):
    raise SystemExit("ERROR: recipe url must use https://")
if not re.fullmatch(r"[0-9a-f]{64}", sha):
    raise SystemExit("ERROR: recipe sha256 must be 64 lowercase hex chars")
if not isinstance(sdk, int) or isinstance(sdk, bool) or sdk < 34:
    raise SystemExit("ERROR: recipe expect_sdk must be integer >= 34")
if agnostic not in (0, 1) or isinstance(agnostic, bool):
    raise SystemExit("ERROR: recipe pagesize_agnostic must be 0 or 1")
allowed_ps = {0, 1 << 12, 1 << 14, 1 << 16}
if not isinstance(min_ps, int) or isinstance(min_ps, bool) or min_ps not in allowed_ps:
    raise SystemExit("ERROR: recipe min_page_size invalid")
print(f"URL={shlex.quote(url)}")
print(f"SHA={shlex.quote(sha)}")
print(f"EXPECT_SDK={shlex.quote(str(sdk))}")
print(f"PAGESIZE_AGNOSTIC={shlex.quote(str(agnostic))}")
print(f"MIN_PS={shlex.quote(str(min_ps))}")
PY
)"
  eval "$EVAL_LINES"
fi

if [ "$REQUIRE_16K" = "1" ]; then
  if [ "$PAGESIZE_AGNOSTIC" != "1" ] || [ "$MIN_PS" -lt 16384 ]; then
    echo "ERROR: --require-16k rejected non-16KB config (pagesize_agnostic=${PAGESIZE_AGNOSTIC} min_ps=${MIN_PS})" >&2
    exit 1
  fi
fi

if [ "$PRINT_CONFIG" = "1" ]; then
  printf 'URL=%s\nSHA=%s\nEXPECT_SDK=%s\nPAGESIZE_AGNOSTIC=%s\nMIN_PS=%s\n' \
    "$URL" "$SHA" "$EXPECT_SDK" "$PAGESIZE_AGNOSTIC" "$MIN_PS"
  exit 0
fi

W="${1:-image-work}"
mkdir -p "$W"
cd "$W"

img_kind() {
  local img="$1"
  local e4 er
  e4="$(od -A n -t x1 -j 1080 -N 2 "$img" | tr -d ' \n')"
  er="$(od -A n -t x1 -j 1024 -N 4 "$img" | tr -d ' \n')"
  if [ "$e4" = "53ef" ]; then
    echo "ext4"
  elif [ "$er" = "e2e1f5e0" ]; then
    echo "erofs"
  else
    echo "unknown(ext4=${e4:-none},erofs=${er:-none})"
  fi
}

[ -f gsi.zip ] || curl -fL --retry 3 -o gsi.zip "$URL"
echo "$SHA  gsi.zip" | sha256sum -c -
unzip -o -q gsi.zip system.img

DBG="$(command -v debugfs || echo /usr/sbin/debugfs)"
FSCK_EROFS="$(command -v fsck.erofs || true)"
SYS_KIND="$(img_kind system.img)"
rm -rf rootfs apex_tmp sys_tmp
mkdir -p rootfs/system rootfs/apex apex_tmp

rd() { "$DBG" -R "rdump \"$1\" \"$2\"" "$3" >/dev/null 2>>rdump.log; }

if [ "$SYS_KIND" = "ext4" ]; then
  for d in bin lib64 etc usr apex; do rd "/system/$d" rootfs/system system.img; done
  "$DBG" -R "dump /system/build.prop rootfs/system/build.prop" system.img 2>>rdump.log
elif [ "$SYS_KIND" = "erofs" ]; then
  [ -n "$FSCK_EROFS" ] || { echo "ERROR: system.img is erofs but fsck.erofs not found" >&2; exit 1; }
  mkdir -p sys_tmp
  "$FSCK_EROFS" --extract=sys_tmp system.img >/dev/null
  for d in bin lib64 etc usr apex; do
    [ -d "sys_tmp/system/$d" ] && cp -a "sys_tmp/system/$d" rootfs/system/
  done
  cp -a sys_tmp/system/build.prop rootfs/system/build.prop
  rm -rf sys_tmp
else
  echo "ERROR: system.img format unsupported: $SYS_KIND" >&2
  exit 1
fi

# APEX：支持 flattened 目录、.apex 与 .capex（先取 original_apex），兼容 ext4 与 erofs 载荷
shopt -s nullglob
for n in runtime i18n art; do
  apex_dir="rootfs/system/apex/com.android.$n"
  apex_file=""
  for cand in "rootfs/system/apex/com.android.$n.apex" "rootfs/system/apex/com.android.$n.capex"; do
    if [ -f "$cand" ]; then
      apex_file="$cand"
      break
    fi
  done
  if [ -z "$apex_file" ]; then
    matches=("rootfs/system/apex/com.android.$n".*apex)
    if [ "${#matches[@]}" -gt 0 ]; then
      apex_file="${matches[0]}"
    fi
  fi
  if [ -z "$apex_file" ] && [ -d "$apex_dir" ]; then
    cp -a "$apex_dir" "rootfs/apex/com.android.$n"
    continue
  fi
  if [ -z "$apex_file" ]; then
    echo "ERROR: missing APEX for com.android.$n" >&2
    exit 1
  fi
  t="apex_tmp/$n"
  mkdir -p "$t"
  f="$apex_file"
  if unzip -l "$f" | grep -q ' original_apex$'; then
    unzip -o -q "$f" original_apex -d "$t"
    f="$t/original_apex"
  fi
  unzip -o -q "$f" apex_payload.img -d "$t"
  pkind="$(img_kind "$t/apex_payload.img")"
  mkdir -p "rootfs/apex/com.android.$n"
  if [ "$pkind" = "ext4" ]; then
    rd / "rootfs/apex/com.android.$n" "$t/apex_payload.img"
  elif [ "$pkind" = "erofs" ]; then
    [ -n "$FSCK_EROFS" ] || { echo "ERROR: apex $n payload is erofs but fsck.erofs not found" >&2; exit 1; }
    rm -rf "rootfs/apex/com.android.$n"
    "$FSCK_EROFS" --extract="rootfs/apex/com.android.$n" "$t/apex_payload.img" >/dev/null
  else
    echo "ERROR: apex $n payload format unsupported: $pkind" >&2
    exit 1
  fi
done
shopt -u nullglob

# 裁剪
rm -rf rootfs/system/apex rootfs/apex/*/lost+found rootfs/apex/com.android.art/javalib
mkdir -p rootfs/{dev/socket,proc,sys,data/local/tmp,linkerconfig}
ln -s system/bin rootfs/bin
ln -s system/etc rootfs/etc
test "$(grep -c "^ro.build.version.sdk=${EXPECT_SDK}\$" rootfs/system/build.prop)" = 1
{
  echo "sdk=${EXPECT_SDK}"
  echo "pagesize_agnostic=${PAGESIZE_AGNOSTIC}"
  echo "gsi_sha256=${SHA}"
  if [ "$PAGESIZE_AGNOSTIC" = "1" ]; then
    echo "min_page_size=${MIN_PS}"
  fi
} > rootfs.profile
if [ -f "$SCRIPT_DIR/closure.py" ]; then
  python3 "$SCRIPT_DIR/closure.py" --list rootfs > rootfs.required
fi
(cd rootfs && find . -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum) > rootfs.files.sha256
tar --sort=name --owner=0 --group=0 --numeric-owner -C rootfs -cf - . | zstd -q -T0 -f -o rootfs.tar.zst
sha256sum rootfs.tar.zst | tee rootfs.tar.zst.sha256
du -sh rootfs rootfs.tar.zst
