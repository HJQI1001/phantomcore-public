#!/usr/bin/env bash
# =============================================================================
# replay_h01.sh —— 回放验证 H-01（AC-02 负对照判定语义修正）
# 用法：tools/qa/replay_h01.sh [neg_direct_exec.txt 路径]
# 默认读取：$HOME/phantomcore-qa/evidence_20261226_r3/AC-02/neg_direct_exec.txt
# =============================================================================
set -euo pipefail
QA_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NEG_FILE="${1:-$HOME/phantomcore-qa/evidence_20261226_r3/AC-02/neg_direct_exec.txt}"
if [[ ! -f "$NEG_FILE" ]]; then
  echo "H-01 REPLAY ERROR: 找不到负对照证据文件：$NEG_FILE" >&2
  exit 2
fi
echo "=== H-01 回放：$NEG_FILE ==="
bash "$QA_DIR/verify_ac02.sh" --replay-neg "$NEG_FILE"
