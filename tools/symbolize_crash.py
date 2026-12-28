#!/usr/bin/env python3
"""PhantomCore M3-2e: 纯 GitHub 崩溃堆栈解析与 llvm-symbolizer 还原工具（无网络、无 shell=True）。"""

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
import tarfile
import tempfile

SHA_RE = re.compile(r"gitCommitSha\s*[:=]\s*([0-9a-f]{7,40})")
FRAME_RE = re.compile(r"\b(lib[A-Za-z0-9_.-]+\.so)\+0x([0-9a-fA-F]{1,12})\b")
HOST_PREFIX_RE = re.compile(r"/(?:Users|workspace|home|cursor)/[^\s:]+")


def parse_issue_text(text: str):
    """从脱敏 Issue 正文中严格校验提取 gitCommitSha 与堆栈帧列表。"""
    m = SHA_RE.search(text)
    sha = m.group(1) if m else ""
    frames = []
    for fm in FRAME_RE.finditer(text):
        lib_name, off_hex = fm.group(1), fm.group(2)
        if ".." in lib_name or "/" in lib_name or "\\" in lib_name:
            continue
        frames.append({"lib": lib_name, "offset": f"0x{off_hex.lower()}"})
        if len(frames) >= 32:
            break
    return sha, frames


def sanitize_source_path(src: str) -> str:
    """剔除构建机绝对路径前缀，仅保留仓库相对路径或文件名。"""
    s = src.strip()
    for marker in ("/native/", "/app/src/", "/third_party/"):
        idx = s.find(marker)
        if idx >= 0:
            return s[idx + 1:]
    if HOST_PREFIX_RE.search(s):
        return os.path.basename(s)
    return os.path.basename(s) if s.startswith("/") else s


def extract_needed_sos(archive_path: str, needed_libs: set, out_dir: str) -> dict:
    """使用 zstd 流式安全解压符号包中命中的 .so 文件（仅允许普通文件，防路径穿越）。"""
    extracted = {}
    proc = subprocess.Popen(
        ["zstd", "-dc", archive_path],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    try:
        assert proc.stdout is not None
        with tarfile.open(fileobj=proc.stdout, mode="r|") as tf:
            for member in tf:
                if not member.isfile():
                    continue
                if member.name.startswith("/") or ".." in member.name.split("/"):
                    continue
                base = os.path.basename(member.name)
                if base not in needed_libs or base in extracted:
                    continue
                if not re.fullmatch(r"lib[A-Za-z0-9_.-]+\.so", base):
                    continue
                src_f = tf.extractfile(member)
                if src_f is None:
                    continue
                dst_path = os.path.join(out_dir, base)
                with open(dst_path, "wb") as out_f:
                    while True:
                        chunk = src_f.read(65536)
                        if not chunk:
                            break
                        out_f.write(chunk)
                extracted[base] = dst_path
        _, stderr = proc.communicate(timeout=60)
        if proc.returncode != 0:
            raise RuntimeError(f"zstd failed: {stderr.decode('utf-8', 'replace').strip()}")
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
    return extracted


def find_readelf(symbolizer: str, explicit: str) -> str:
    """定位 llvm-readelf 或 readelf 用于核验符号包是否未 strip。"""
    cands = []
    if explicit:
        cands.append(explicit)
    sym_dir = os.path.dirname(symbolizer)
    if sym_dir:
        cands.append(os.path.join(sym_dir, "llvm-readelf"))
    cands.extend(["llvm-readelf", "readelf"])
    for c in cands:
        if os.path.isfile(c) and os.access(c, os.X_OK):
            return c
        r = subprocess.run(["which", c], capture_output=True, text=True, check=False)
        if r.returncode == 0 and r.stdout.strip():
            return r.stdout.strip()
    return ""


def verify_unstripped(so_path: str, readelf_bin: str) -> bool:
    """严格检查 ELF 是否包含 .debug_info；已 strip 符号必须拒绝并显式失败。"""
    if not readelf_bin:
        return False
    res = subprocess.run(
        [readelf_bin, "-S", so_path],
        capture_output=True,
        text=True,
        timeout=30,
        check=False,
    )
    return res.returncode == 0 and (".debug_info" in res.stdout)


def run_symbolizer(symbolizer: str, so_path: str, offset: str) -> dict:
    """调用 llvm-symbolizer 还原函数名与源码行号。"""
    res = subprocess.run(
        [symbolizer, "--inlining=false", "--demangle", f"--obj={so_path}", offset],
        capture_output=True,
        text=True,
        timeout=30,
        check=False,
    )
    lines = [ln.strip() for ln in res.stdout.splitlines() if ln.strip()]
    func = lines[0] if lines else "??"
    loc = sanitize_source_path(lines[1]) if len(lines) > 1 else "??:0"
    return {"function": func, "location": loc, "returncode": res.returncode}


def compute_fingerprint(resolved_frames: list) -> str:
    """由还原后的前 8 个函数名与位置计算去重指纹（16 位 hex）。"""
    basis = "\n".join(
        f"{f['lib']}:{f['function']}:{f['location'].split(':')[0]}"
        for f in resolved_frames[:8]
    )
    if not basis:
        return "no-frames"
    return hashlib.sha256(basis.encode("utf-8")).hexdigest()[:16]


def render_markdown(payload: dict) -> str:
    """渲染可回贴 GitHub Issue 的脱敏符号化结果（附隐藏指纹标记供去重）。"""
    lines = [
        f"<!-- pc-symbolize-fp:{payload['symbolizedFingerprint']} -->",
        f"### Crash Symbolization (`{payload['gitCommitSha']}`)",
        "",
        f"- **Fingerprint**: `{payload['symbolizedFingerprint']}`",
        f"- **Frames resolved**: {payload['resolvedCount']}/{len(payload['frames'])}",
        "",
        "```text",
    ]
    for i, f in enumerate(payload["frames"]):
        lines.append(f"#{i:02d} {f['lib']}+{f['offset']} -> {f['function']} at {f['location']}")
    lines.append("```")
    return "\n".join(lines) + "\n"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--issue", required=True, help="Issue 正文文本文件路径（或传 '-' 从 stdin 读）")
    ap.add_argument("--parse-issue", action="store_true", help="仅校验提取 gitCommitSha 与堆栈帧")
    ap.add_argument("--archive", help="phantomcore-symbols-<sha>.tar.zst 路径")
    ap.add_argument("--symbolizer", default="llvm-symbolizer", help="llvm-symbolizer 可执行路径")
    ap.add_argument("--readelf", default="", help="llvm-readelf/readelf 可执行路径")
    ap.add_argument("--out-json", help="输出 JSON 文件路径")
    ap.add_argument("--out-md", help="输出 Markdown 文件路径")
    args = ap.parse_args()

    text = sys.stdin.read() if args.issue == "-" else open(args.issue, "r", encoding="utf-8").read()
    sha, frames = parse_issue_text(text)
    if not sha or not re.fullmatch(r"[0-9a-f]{7,40}", sha):
        print("ERROR: missing or invalid gitCommitSha", file=sys.stderr)
        return 2
    if not frames:
        print("ERROR: no valid native frames found", file=sys.stderr)
        return 2

    if args.parse_issue:
        out = {"gitCommitSha": sha, "frames": frames}
        js = json.dumps(out, indent=2)
        if args.out_json:
            with open(args.out_json, "w", encoding="utf-8") as f:
                f.write(js + "\n")
        else:
            print(js)
        return 0

    if not args.archive or not os.path.isfile(args.archive):
        print("ERROR: missing symbol archive", file=sys.stderr)
        return 2

    readelf_bin = find_readelf(args.symbolizer, args.readelf)
    if not readelf_bin:
        print("ERROR: llvm-readelf/readelf not found for stripped verification", file=sys.stderr)
        return 3

    needed = {f["lib"] for f in frames}
    resolved = []
    resolved_cnt = 0
    with tempfile.TemporaryDirectory(prefix="pc_sym_") as td:
        so_map = extract_needed_sos(args.archive, needed, td)
        for lib_name, so_path in so_map.items():
            if not verify_unstripped(so_path, readelf_bin):
                print(f"ERROR: stripped symbol archive (missing .debug_info): {lib_name}", file=sys.stderr)
                return 3
        for fr in frames:
            so_path = so_map.get(fr["lib"])
            if not so_path:
                resolved.append({**fr, "function": "??", "location": "missing_so:0"})
                continue
            sr = run_symbolizer(args.symbolizer, so_path, fr["offset"])
            if sr["function"] != "??":
                resolved_cnt += 1
            resolved.append({**fr, "function": sr["function"], "location": sr["location"]})

    if resolved_cnt == 0:
        print("ERROR: no frames could be symbolized (archive may be stripped or mismatched)", file=sys.stderr)
        return 3

    fp = compute_fingerprint(resolved)
    payload = {
        "gitCommitSha": sha,
        "symbolizedFingerprint": fp,
        "resolvedCount": resolved_cnt,
        "frames": resolved,
    }
    md = render_markdown(payload)
    js = json.dumps(payload, indent=2)
    if args.out_json:
        with open(args.out_json, "w", encoding="utf-8") as f:
            f.write(js + "\n")
    if args.out_md:
        with open(args.out_md, "w", encoding="utf-8") as f:
            f.write(md)
    if not args.out_json and not args.out_md:
        print(md)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
