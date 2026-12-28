#!/usr/bin/env python3
# PhantomCore: 离线扫描受控 rootfs 内全部 ELF 的 PT_LOAD 对齐（R1/R2/R3/R5，§4.4）
import argparse
import io
import json
import os
import struct
import subprocess
import sys
import tarfile

PT_LOAD = 1
PF_X, PF_W, PF_R = 1, 2, 4
MAX_LOAD_ALIGN = 2 << 20
BASELINE_BINS = {
    "system/bin/sh",
    "system/bin/toybox",
    "system/bin/toolbox",
    "system/bin/servicemanager",
    "system/bin/service",
    "system/bin/dumpsys",
    "system/bin/cmd",
    "system/bin/linker64",
    "apex/com.android.runtime/bin/linker64",
}


def is_pow2(v: int) -> bool:
    return v == 0 or (v & (v - 1)) == 0


def is_default_required(rel: str) -> bool:
    bn = os.path.basename(rel)
    if "asan" in bn or "hwasan" in bn:
        return False
    if rel in BASELINE_BINS:
        return True
    if rel.startswith("system/lib64/") and rel.endswith(".so"):
        return True
    if rel.startswith("apex/com.android.runtime/lib64/bionic/") and rel.endswith(".so"):
        return True
    if rel.startswith("data/local/tmp/"):
        return True
    return False


def check_elf_bytes(data: bytes, page_size: int):
    if len(data) < 52 or data[:4] != b"\x7fELF":
        return None
    ei_class = data[4]
    ei_data = data[5]
    if ei_class == 1:
        return ("elf32", 0, "skip32")
    if ei_class != 2 or ei_data != 1 or len(data) < 64:
        return ("elf64", 0, "FAIL:invalid_ehdr")
    e_phoff = struct.unpack_from("<Q", data, 32)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 54)
    if e_phentsize < 56 or e_phnum == 0 or e_phoff + e_phentsize * e_phnum > len(data):
        return ("elf64", 0, "FAIL:invalid_phdr")

    loads = []
    min_align = None
    reason = None
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type, p_flags, p_offset, p_vaddr, _, _, p_memsz, p_align = struct.unpack_from("<IIQQQQQQ", data, off)
        if p_type != PT_LOAD:
            continue
        loads.append((p_flags & (PF_R | PF_W | PF_X), p_vaddr, p_memsz, p_offset, p_align))
        if not is_pow2(p_align) or p_align > MAX_LOAD_ALIGN:
            reason = f"R1_bad_align({hex(p_align)})"
        eff_al = 1 if p_align == 0 else p_align
        min_align = eff_al if min_align is None else min(min_align, eff_al)
        if reason is None and eff_al < page_size:
            reason = f"R1_align_lt_ps({hex(eff_al)})"
        if reason is None and page_size > 4096 and ((p_vaddr - p_offset) & (page_size - 1)) != 0:  # PC_ALLOW: 仅页大小 > 4KB 时检查模同余
            reason = "R2_offset_mismatch"

    if not loads:
        return ("elf64", 0, "FAIL:no_pt_load")
    if reason is None:
        mask = page_size - 1
        for i in range(len(loads)):
            fi, vi, mi, _, _ = loads[i]
            si = vi & ~mask
            ei = (vi + mi + mask) & ~mask
            if (fi & PF_W) and (fi & PF_X):
                reason = "F3_wx_segment"
                break
            for j in range(i + 1, len(loads)):
                fj, vj, mj, _, _ = loads[j]
                sj = vj & ~mask
                ej = (vj + mj + mask) & ~mask
                if sj < ei and si < ej:
                    comb = fi | fj
                    if (comb & PF_W) and (comb & PF_X):
                        reason = "F3_shared_page_wx"
                        break
                    if fi != fj:
                        reason = "R3_shared_page_diff_flags"
                        break
            if reason is not None:
                break

    return ("elf64", min_align or 0, "OK" if reason is None else reason)


def iter_files(src: str):
    if os.path.isdir(src):
        for root, dirs, files in os.walk(src, followlinks=False):
            dirs.sort()
            for fn in sorted(files):
                full = os.path.join(root, fn)
                if os.path.islink(full):
                    continue
                rel = os.path.relpath(full, src).replace(os.sep, "/")
                with open(full, "rb") as f:
                    yield rel, f.read()
    elif src.endswith(".tar.zst") or src.endswith(".zst"):
        proc = subprocess.Popen(["zstd", "-dc", src], stdout=subprocess.PIPE)
        assert proc.stdout is not None
        with tarfile.open(fileobj=proc.stdout, mode="r|") as tf:
            for m in tf:
                if not m.isfile():
                    continue
                rel = m.name.lstrip("./")
                fobj = tf.extractfile(m)
                if fobj is not None:
                    yield rel, fobj.read()
        rc = proc.wait()
        if rc != 0:
            raise RuntimeError(f"zstd exit {rc}")
    else:
        with tarfile.open(src, mode="r:*") as tf:
            for m in tf.getmembers():
                if not m.isfile():
                    continue
                rel = m.name.lstrip("./")
                fobj = tf.extractfile(m)
                if fobj is not None:
                    yield rel, fobj.read()


def main() -> int:
    ap = argparse.ArgumentParser(description="Scan rootfs ELF alignment (R1/R2/R3/R5)")
    ap.add_argument("rootfs", help="rootfs directory or tar/tar.zst archive")
    ap.add_argument("--page-size", type=int, default=16384)
    ap.add_argument("--required", default=None, help="optional rootfs.required file")
    ap.add_argument("--min-elf64", type=int, default=0, help="fail if scanned ELF64 count is below threshold")
    ap.add_argument("--tsv", default=None)
    ap.add_argument("--json", default=None)
    args = ap.parse_args()

    req_set = None
    if args.required:
        with open(args.required, "r", encoding="utf-8") as rf:
            req_set = {ln.strip().lstrip("./") for ln in rf if ln.strip() and not ln.startswith("#")}

    rows = []
    total_elf64 = total_elf32 = req_fail = warn = ok = 0
    first_fail = ""
    for rel, data in iter_files(args.rootfs):
        res = check_elf_bytes(data, args.page_size)
        if res is None:
            continue
        kind, min_al, status = res
        req = (rel in req_set) if req_set is not None else is_default_required(rel)
        if kind == "elf32":
            total_elf32 += 1
            verdict = "skip32"
        else:
            total_elf64 += 1
            if status == "OK":
                ok += 1
                verdict = "OK"
            elif req:
                req_fail += 1
                verdict = f"FAIL:{status}"
                if not first_fail:
                    first_fail = rel
            else:
                warn += 1
                verdict = f"WARN:{status}"
        rows.append((rel, kind, hex(min_al) if min_al else "0x0", verdict))

    tsv_buf = io.StringIO()
    tsv_buf.write("path\tkind\tmin_align\tverdict\n")
    for r in rows:
        tsv_buf.write("\t".join(r) + "\n")
    if args.tsv:
        with open(args.tsv, "w", encoding="utf-8") as tf:
            tf.write(tsv_buf.getvalue())

    if args.min_elf64 > 0 and total_elf64 < args.min_elf64:
        first_fail = first_fail or f"FAIL:too_few_elf64({total_elf64}<{args.min_elf64})"
    summary = {
        "page_size": args.page_size,
        "total_elf64": total_elf64,
        "total_elf32": total_elf32,
        "ok": ok,
        "warn": warn,
        "required_fail": req_fail,
        "first_fail": first_fail,
    }
    if args.min_elf64 > 0:
        summary["min_elf64"] = args.min_elf64
    if args.json:
        with open(args.json, "w", encoding="utf-8") as jf:
            json.dump(summary, jf, indent=2)
            jf.write("\n")
    print(json.dumps(summary))
    return 0 if (req_fail == 0 and total_elf64 >= args.min_elf64) else 1


if __name__ == "__main__":
    sys.exit(main())
