#!/usr/bin/env bash
# PhantomCore M2-3a: 生成确定性 1280x720 30fps 35s（1050 帧）Annex-B 测试码流与逐帧 NV12 SHA-256 参考清单
set -euo pipefail

OUT_DIR="${1:-$HOME/phantomcore-dev/media-vectors}"
W=1280
H=720
FPS=30
DUR=35
FRAMES=$((FPS * DUR))

mkdir -p "$OUT_DIR"
ffmpeg -version | head -n 2 > "$OUT_DIR/meta.txt"
echo "resolution=${W}x${H} fps=${FPS} duration_s=${DUR} frames=${FRAMES}" >> "$OUT_DIR/meta.txt"

hash_nv12() {
  local in_file="$1" out_sha="$2"
  local frame_bytes=$((W * H * 3 / 2))
  ffmpeg -nostdin -loglevel error -i "$in_file" -f rawvideo -pix_fmt nv12 - | \
    python3 -c '
import hashlib, sys
fb = int(sys.argv[1])
out_path = sys.argv[2]
idx = 0
kf_hashes = set()
with open(out_path, "w", encoding="utf-8") as f:
    while True:
        chunk = sys.stdin.buffer.read(fb)
        if not chunk:
            break
        if len(chunk) != fb:
            raise SystemExit(f"truncated frame {idx}: {len(chunk)} != {fb}")
        h = hashlib.sha256(chunk).hexdigest()
        f.write(f"{idx} {h}\n")
        if idx % 30 == 0:
            kf_hashes.add(h)
        idx += 1
print(f"frames={idx} unique_keyframes={len(kf_hashes)}")
' "$frame_bytes" "$out_sha"
}

echo "[1/2] Generating H.264 Annex-B (libx264)..."
ffmpeg -nostdin -y -loglevel error \
  -f lavfi -i "testsrc2=size=${W}x${H}:rate=${FPS}:duration=${DUR}" \
  -c:v libx264 -profile:v main -level 3.1 -pix_fmt yuv420p -bf 0 -g 30 -keyint_min 30 \
  -x264-params "slices=1:annexb=1:repeat-headers=1" \
  -f h264 "$OUT_DIR/test_1280x720_30fps.h264"
echo "h264_sha256=$(shasum -a 256 "$OUT_DIR/test_1280x720_30fps.h264" | awk '{print $1}')" >> "$OUT_DIR/meta.txt"
hash_nv12 "$OUT_DIR/test_1280x720_30fps.h264" "$OUT_DIR/test_1280x720_30fps.h264.ref.sha256" | tee -a "$OUT_DIR/meta.txt"

echo "[2/2] Generating HEVC Annex-B (libx265)..."
ffmpeg -nostdin -y -loglevel error \
  -f lavfi -i "testsrc2=size=${W}x${H}:rate=${FPS}:duration=${DUR}" \
  -c:v libx265 -pix_fmt yuv420p -x265-params "bframes=0:keyint=30:min-keyint=30:repeat-headers=1:log-level=error" \
  -f hevc "$OUT_DIR/test_1280x720_30fps.hevc"
echo "hevc_sha256=$(shasum -a 256 "$OUT_DIR/test_1280x720_30fps.hevc" | awk '{print $1}')" >> "$OUT_DIR/meta.txt"
hash_nv12 "$OUT_DIR/test_1280x720_30fps.hevc" "$OUT_DIR/test_1280x720_30fps.hevc.ref.sha256" | tee -a "$OUT_DIR/meta.txt"

echo "Done: $OUT_DIR"
cat "$OUT_DIR/meta.txt"
