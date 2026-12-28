#!/usr/bin/env python3
"""编译期多态头文件与清单生成器（仅派生运行时 IPC 标识符，不改动磁盘持久化或 UAPI 常量）。"""

import argparse
import hashlib
import json
import os
import sys
import tempfile

# 默认基线值（未传种子或传 default 时使用，保持向后兼容与单测独立编译）
DEFAULT_MAGICS = {
    "ctl": 0x4C544350,
    "gpu": 0x55504750,
    "hw": 0x57484350,
    "ring": 0x474E5250,
    "vpid": 0x44495056,
    "bw": 0x52444250,
    "fb": 0x31424650,
}

DEFAULT_SOCKETS = {
    "ctl": "ctl.sock",
    "binderd": "binderd.sock",
    "gpu_out": "gpu_out.sock",
    "gpu": "pc_gpu",
    "hw": "pc_hw",
}

DEFAULT_CLOAK_DYNAMIC = 8
DEFAULT_ENV_NONCE = "PC_NONCE"
DEFAULT_FINGERPRINT = "default000000000"

# 冻结的磁盘持久化与外部 UAPI/KSU 常量（严禁随构建种子变化）
FROZEN_MAGICS = {
    "meta_wal": 0x50434D57,
    "meta_db": 0x50434D44,
    "sparse": 0xED26FF3A,
    "erofs": 0xE0F5E1E2,
    "ksu_super1": 0xFEE1DEAD,
    "ksu_super2": 0x28121969,
    "ksu_ioctl": ord("K"),
}

# 禁止与派生运行时魔数冲突的值（含测试反例、冻结魔数及全部默认魔数）
FORBIDDEN_MAGICS = {
    0x00000000,
    0xFFFFFFFF,
    0x12345678,
    0xDEADBEEF,
    0xFEE1DEAD,
    0x28121969,
    0x50434D57,
    0x50434D44,
    0xED26FF3A,
    0xE0F5E1E2,
    0x53585247,
    0x4C544350,
    0x55504750,
    0x57484350,
    0x474E5250,
    0x44495056,
    0x52444250,
    0x31424650,
}

MAGIC_NAMES = ("ctl", "gpu", "hw", "ring", "vpid", "bw", "fb")


def digest_tag(seed_value: str, tag: str) -> bytes:
    """基于域名分离标签计算 SHA-256 摘要，不落盘原始种子字符串。"""
    payload = f"pc-poly-v1:{seed_value}:{tag}".encode("utf-8")
    return hashlib.sha256(payload).digest()


def derive_manifest(seed_arg: str) -> dict:
    """根据构建种子派生运行时多态清单。"""
    raw = (seed_arg or "").strip()
    if raw == "" or raw.lower() == "default":
        magics = dict(DEFAULT_MAGICS)
        sockets = dict(DEFAULT_SOCKETS)
        cloak_dynamic = DEFAULT_CLOAK_DYNAMIC
        env_nonce = DEFAULT_ENV_NONCE
        fingerprint = DEFAULT_FINGERPRINT
        generated = 0
    else:
        if raw.lower() == "random":
            actual_seed = "rand:" + os.urandom(16).hex()
        else:
            actual_seed = raw
        generated = 1
        fingerprint = digest_tag(actual_seed, "fp").hex()[:16]
        used = set(FORBIDDEN_MAGICS)
        magics = {}
        for name in MAGIC_NAMES:
            ctr = 0
            while True:
                val = int.from_bytes(
                    digest_tag(actual_seed, f"magic:{name}:{ctr}")[:4], "little"
                )
                if val not in used:
                    magics[name] = val
                    used.add(val)
                    break
                ctr += 1
        sockets = {
            "ctl": f"c_{digest_tag(actual_seed, 'sock:ctl').hex()[:8]}.sock",
            "binderd": f"b_{digest_tag(actual_seed, 'sock:binderd').hex()[:8]}.sock",
            "gpu_out": f"go_{digest_tag(actual_seed, 'sock:gpu_out').hex()[:8]}.sock",
            "gpu": f"g_{digest_tag(actual_seed, 'sock:gpu').hex()[:8]}",
            "hw": f"h_{digest_tag(actual_seed, 'sock:hw').hex()[:8]}",
        }
        cloak_dynamic = 8 + (
            int.from_bytes(digest_tag(actual_seed, "cloak_dyn")[:4], "little") % 121
        )
        env_nonce = f"PC_N_{digest_tag(actual_seed, 'env:nonce').hex()[:8].upper()}"

    return {
        "generated": generated,
        "fingerprint": fingerprint,
        "magics": {k: f"0x{v:08x}" for k, v in magics.items()},
        "magics_u32": magics,
        "sockets": sockets,
        "cloak_dynamic": cloak_dynamic,
        "env_nonce": env_nonce,
        "frozen": {k: f"0x{v:08x}" for k, v in FROZEN_MAGICS.items()},
    }


def render_header(manifest: dict) -> str:
    """渲染 C17 头文件内容（置于构建目录，不入库）。"""
    m = manifest["magics_u32"]
    s = manifest["sockets"]
    lines = [
        "/* 自动生成的编译期多态配置头文件（构建产物，请勿手工修改或提交仓库）。 */",
        "#ifndef PC_BUILD_POLY_H",
        "#define PC_BUILD_POLY_H",
        "",
        f"#define PC_POLY_GENERATED     {manifest['generated']}",
        f'#define PC_POLY_FINGERPRINT   "{manifest["fingerprint"]}"',
        "",
        f"#define PC_POLY_CTL_MAGIC     0x{m['ctl']:08X}u",
        f"#define PC_POLY_GPU_MAGIC     0x{m['gpu']:08X}u",
        f"#define PC_POLY_HW_MAGIC      0x{m['hw']:08X}u",
        f"#define PC_POLY_RING_MAGIC    0x{m['ring']:08X}u",
        f"#define PC_POLY_VPID_MAGIC    0x{m['vpid']:08X}u",
        f"#define PC_POLY_BW_MAGIC      0x{m['bw']:08X}u",
        f"#define PC_POLY_FB_MAGIC      0x{m['fb']:08X}u",
        "",
        f'#define PC_POLY_SOCK_CTL      "{s["ctl"]}"',
        f'#define PC_POLY_SOCK_BINDERD  "{s["binderd"]}"',
        f'#define PC_POLY_SOCK_GPU_OUT  "{s["gpu_out"]}"',
        f'#define PC_POLY_SOCK_GPU      "{s["gpu"]}"',
        f'#define PC_POLY_SOCK_HW       "{s["hw"]}"',
        "",
        f"#define PC_POLY_CLOAK_DYNAMIC {manifest['cloak_dynamic']}",
        f'#define PC_POLY_ENV_NONCE     "{manifest["env_nonce"]}"',
        "",
        "#endif",
        "",
    ]
    return "\n".join(lines)


def write_if_changed(path: str, content: str) -> None:
    """仅在目标缺失或内容变化时原子覆写，兼顾增量编译速度与种子切换重编。"""
    data = content.encode("utf-8")
    parent = os.path.dirname(os.path.abspath(path))
    os.makedirs(parent, exist_ok=True)
    if os.path.isfile(path):
        try:
            with open(path, "rb") as f:
                if f.read() == data:
                    return
        except OSError:
            pass
    fd, tmp_path = tempfile.mkstemp(prefix=".pc_poly_", dir=parent)
    try:
        with os.fdopen(fd, "wb") as tf:
            tf.write(data)
        os.chmod(tmp_path, 0o644)
        os.replace(tmp_path, path)
    except Exception:
        try:
            os.unlink(tmp_path)
        except OSError:
            pass
        raise


def main() -> int:
    parser = argparse.ArgumentParser(description="生成 PhantomCore 编译期多态头文件与 JSON 清单")
    parser.add_argument("--seed", default="", help="构建种子；空或 default 使用基线，random 生成随机种子")
    parser.add_argument("--out-header", default="", help="输出 pc_build_poly.h 路径")
    parser.add_argument("--out-json", default="", help="输出 poly_manifest.json 路径")
    parser.add_argument("--print-json", action="store_true", help="向标准输出打印 JSON 清单")
    args = parser.parse_args()

    manifest = derive_manifest(args.seed)
    json_text = json.dumps(manifest, indent=2, sort_keys=True) + "\n"

    if args.out_header:
        write_if_changed(args.out_header, render_header(manifest))
    if args.out_json:
        write_if_changed(args.out_json, json_text)
    if args.print_json:
        sys.stdout.write(json_text)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
