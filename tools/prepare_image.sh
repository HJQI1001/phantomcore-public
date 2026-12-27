#!/usr/bin/env bash
# 在 Linux x86_64/arm64 电脑或 CI 上运行（不在手机上跑）。依赖: e2fsprogs(debugfs) unzip curl sha256sum zstd tar
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
URL="${URL:-https://dl.google.com/developers/android/udc/images/gsi/aosp_arm64-exp-UP1A.231005.007-10754064-68dd726a.zip}"
SHA="${SHA:-68dd726a861678bb5abb251719e7b95632d9d05d4f097e63e094188a81346c29}"
EXPECT_SDK="${EXPECT_SDK:-34}"
PAGESIZE_AGNOSTIC="${PAGESIZE_AGNOSTIC:-0}"
W=${1:-image-work}; mkdir -p "$W"; cd "$W"
[ -f gsi.zip ] || curl -fL --retry 3 -o gsi.zip "$URL"
echo "$SHA  gsi.zip" | sha256sum -c -
unzip -o -q gsi.zip system.img
DBG=$(command -v debugfs || echo /usr/sbin/debugfs)
rm -rf rootfs apex_tmp; mkdir -p rootfs/system rootfs/apex apex_tmp
rd() { "$DBG" -R "rdump \"$1\" \"$2\"" "$3" >/dev/null 2>>rdump.log; }
for d in bin lib64 etc usr apex; do rd "/system/$d" rootfs/system system.img; done
"$DBG" -R "dump /system/build.prop rootfs/system/build.prop" system.img 2>>rdump.log
# APEX：.apex 直接解；.capex 先取 original_apex
for n in runtime i18n art; do
  f=$(ls rootfs/system/apex/com.android.$n.*apex | head -1); t=apex_tmp/$n; mkdir -p "$t"
  if unzip -l "$f" | grep -q ' original_apex$'; then unzip -o -q "$f" original_apex -d "$t"; f="$t/original_apex"; fi
  unzip -o -q "$f" apex_payload.img -d "$t"
  magic=$(od -A n -t x1 -j 1080 -N 2 "$t/apex_payload.img" | tr -d ' ')
  [ "$magic" = 53ef ] || { echo "apex $n payload 不是 ext4，停止"; exit 1; }
  mkdir -p rootfs/apex/com.android.$n; rd / rootfs/apex/com.android.$n "$t/apex_payload.img"
done
# 裁剪
rm -rf rootfs/system/apex rootfs/apex/*/lost+found rootfs/apex/com.android.art/javalib
mkdir -p rootfs/{dev/socket,proc,sys,data/local/tmp,linkerconfig}
ln -s system/bin rootfs/bin; ln -s system/etc rootfs/etc
test "$(grep -c "^ro.build.version.sdk=${EXPECT_SDK}\$" rootfs/system/build.prop)" = 1
cat > rootfs.profile <<EOF
sdk=${EXPECT_SDK}
pagesize_agnostic=${PAGESIZE_AGNOSTIC}
gsi_sha256=${SHA}
EOF
if [ -f "$SCRIPT_DIR/closure.py" ]; then
  python3 "$SCRIPT_DIR/closure.py" --list rootfs > rootfs.required
fi
(cd rootfs && find . -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum) > rootfs.files.sha256
tar --sort=name --owner=0 --group=0 --numeric-owner -C rootfs -cf - . | zstd -q -T0 -f -o rootfs.tar.zst
sha256sum rootfs.tar.zst | tee rootfs.tar.zst.sha256
du -sh rootfs rootfs.tar.zst
