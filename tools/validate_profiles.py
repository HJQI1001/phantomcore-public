#!/usr/bin/env python3
"""
PhantomCore 声明式配置与文档链接校验器（M5-3a，零外部依赖，仅使用 Python 标准库）。

校验范围：
  1. profiles/device-quirks.json（pc-device-quirks-v1，MIT，兼容 QuirksMatcher.kt）
  2. profiles/mem_tier/*.json（pc-mem-tier-v1，必填 low_6g / balanced_8g / flagship_12g，区间连续不重叠）
  3. profiles/gpu_quirks/*.json（pc-gpu-quirks-v1，覆盖 device-quirks.json 中的全部 rule_id）
  4. recipes/*.json（必填 android14_4k_gsi / android15_16k_gsi，HTTPS + 64 位小写 SHA-256 + 16KB 约束）
  5. 可选 --check-docs：校验 README.md、AGENTS.md、docs/USER_GUIDE.md（及 --doc 追加文件）相对 Markdown 链接无断链
  6. 可选 --self-test：构造临时非法样例验证负例均能显式报错（防止门禁假绿）
"""

from __future__ import annotations

import argparse
import json
import re
import sys
import tempfile
from pathlib import Path
from typing import Dict, List, Set, Tuple

ALLOWED_ACTIONS: Set[str] = {
    "FORCE_SAFE_BACKEND",
    "FORCE_GLES_TRANSLATE",
    "DISABLE_HIGH_REFRESH",
}
ALLOWED_BACKENDS: Set[str] = {"auto", "gles", "vk"}
ALLOWED_PAGE_SIZES: Set[int] = {0, 1 << 12, 1 << 14, 1 << 16}
REQUIRED_MEM_TIERS: Set[str] = {"low_6g", "balanced_8g", "flagship_12g"}
REQUIRED_RECIPES: Set[str] = {"android14_4k_gsi", "android15_16k_gsi"}
DEFAULT_DOCS: Tuple[str, ...] = ("README.md", "AGENTS.md", "docs/USER_GUIDE.md")

SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
MD_LINK_RE = re.compile(r"!?\[[^\]]*\]\(([^)]+)\)")


def is_strict_int(val: object) -> bool:
    """判断值是否为整数且不是布尔值。"""
    return isinstance(val, int) and not isinstance(val, bool)


def load_json_object(path: Path, errors: List[str]) -> Dict[str, object] | None:
    """读取 JSON 文件并确认根节点为对象。"""
    if not path.is_file():
        errors.append(f"缺失文件: {path}")
        return None
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except Exception as exc:
        errors.append(f"JSON 解析失败 ({path}): {exc}")
        return None
    if not isinstance(data, dict):
        errors.append(f"根节点必须为 JSON 对象 ({path})")
        return None
    return data


def validate_rules(
    rules: object,
    source: Path,
    errors: List[str],
    seen_ids: Set[str],
) -> List[str]:
    """校验与 QuirksMatcher.kt 一致的怪癖规则数组。"""
    if not isinstance(rules, list):
        errors.append(f"rules 必须为数组 ({source})")
        return []
    found_ids: List[str] = []
    for idx, entry in enumerate(rules):
        ctx = f"{source}:rules[{idx}]"
        if not isinstance(entry, dict):
            errors.append(f"{ctx} 必须为对象")
            continue
        rule_id = str(entry.get("rule_id", "")).strip()
        if not rule_id:
            errors.append(f"{ctx} 缺少 rule_id")
            continue
        if rule_id in seen_ids:
            errors.append(f"{ctx} rule_id 重复: {rule_id}")
        seen_ids.add(rule_id)
        found_ids.append(rule_id)

        action = str(entry.get("action", "")).strip()
        if action not in ALLOWED_ACTIONS:
            errors.append(f"{ctx} action 非法: {action!r}")

        kp = str(entry.get("match_kernel_prefix", "")).strip()
        sr = str(entry.get("match_soc_regex", "")).strip()
        gr = str(entry.get("match_gl_renderer_regex", "")).strip()
        if not (kp or sr or gr):
            errors.append(f"{ctx} 至少需要一个非空匹配条件")

        for field_name, expr in (("match_soc_regex", sr), ("match_gl_renderer_regex", gr)):
            if expr:
                try:
                    re.compile(expr)
                except re.error as exc:
                    errors.append(f"{ctx} {field_name} 正则非法 ({expr!r}): {exc}")

        notice = str(entry.get("user_notice_key", "")).strip()
        if not notice:
            errors.append(f"{ctx} 缺少 user_notice_key")
    return found_ids


def validate_device_quirks(path: Path, errors: List[str]) -> Set[str]:
    """校验 profiles/device-quirks.json 并返回其中的 rule_id 集合。"""
    data = load_json_object(path, errors)
    if data is None:
        return set()
    if data.get("schema") != "pc-device-quirks-v1":
        errors.append(f"{path} schema 必须为 pc-device-quirks-v1")
    if data.get("license") != "MIT":
        errors.append(f"{path} license 必须为 MIT")
    seen: Set[str] = set()
    ids = validate_rules(data.get("rules"), path, errors, seen)
    return set(ids)


def validate_mem_tiers(mem_dir: Path, errors: List[str]) -> int:
    """校验 profiles/mem_tier/*.json 并检查内存区间连续且不重叠。"""
    if not mem_dir.is_dir():
        errors.append(f"缺失目录: {mem_dir}")
        return 0
    files = sorted(mem_dir.glob("*.json"))
    if not files:
        errors.append(f"目录为空: {mem_dir}")
        return 0

    seen_ids: Set[str] = set()
    ranges: List[Tuple[int, int, str]] = []
    for path in files:
        data = load_json_object(path, errors)
        if data is None:
            continue
        if data.get("schema") != "pc-mem-tier-v1":
            errors.append(f"{path} schema 必须为 pc-mem-tier-v1")
        if data.get("schema_version") != 1 or not is_strict_int(data.get("schema_version")):
            errors.append(f"{path} schema_version 必须为整数 1")
        if data.get("license") != "MIT":
            errors.append(f"{path} license 必须为 MIT")

        tier_id = str(data.get("id", "")).strip()
        if not tier_id:
            errors.append(f"{path} 缺少 id")
        elif tier_id in seen_ids:
            errors.append(f"{path} id 重复: {tier_id}")
        else:
            seen_ids.add(tier_id)

        if not str(data.get("name", "")).strip():
            errors.append(f"{path} 缺少 name")
        if not str(data.get("reference_device", "")).strip():
            errors.append(f"{path} 缺少 reference_device")

        rmin = data.get("ram_min_mb")
        rmax = data.get("ram_max_mb")
        if not (is_strict_int(rmin) and is_strict_int(rmax)) or rmin < 0 or rmax <= rmin:
            errors.append(f"{path} ram_min_mb/ram_max_mb 范围非法: {rmin}..{rmax}")
        else:
            ranges.append((int(rmin), int(rmax), tier_id or path.name))

        checks = (
            ("freeze_idle_sec", 5, 300),
            ("offscreen_max_bg_hz", 1, 5),
            ("max_fusion_sessions", 1, 4),
            ("gpu_target_hz_cap", 30, 185),
            ("art_heap_max_mb", 128, 2048),
        )
        for key, lo, hi in checks:
            val = data.get(key)
            if not is_strict_int(val) or not (lo <= val <= hi):
                errors.append(f"{path} {key} 必须为 [{lo}, {hi}] 内整数，实际={val!r}")

        slots = data.get("gpu_ahb_slots")
        if not is_strict_int(slots) or slots != 3:
            errors.append(f"{path} gpu_ahb_slots 必须为 3，实际={slots!r}")

        prealloc = data.get("prealloc_16k_pool")
        if not isinstance(prealloc, bool):
            errors.append(f"{path} prealloc_16k_pool 必须为布尔值")

    missing = sorted(REQUIRED_MEM_TIERS - seen_ids)
    if missing:
        errors.append(f"{mem_dir} 缺失必备档位: {missing}")

    ranges.sort(key=lambda item: item[0])
    for idx in range(1, len(ranges)):
        prev_min, prev_max, prev_id = ranges[idx - 1]
        cur_min, _, cur_id = ranges[idx]
        if cur_min <= prev_max:
            errors.append(
                f"mem_tier 区间重叠: {prev_id}({prev_min}..{prev_max}) 与 {cur_id}({cur_min}..)"
            )
        elif cur_min != prev_max + 1:
            errors.append(
                f"mem_tier 区间不连续: {prev_id} 止于 {prev_max}, {cur_id} 始于 {cur_min}"
            )
    return len(files)


def validate_gpu_quirks(
    gpu_dir: Path,
    required_rule_ids: Set[str],
    errors: List[str],
) -> int:
    """校验 profiles/gpu_quirks/*.json 并核对既有 device-quirks 规则全覆盖。"""
    if not gpu_dir.is_dir():
        errors.append(f"缺失目录: {gpu_dir}")
        return 0
    files = sorted(gpu_dir.glob("*.json"))
    if not files:
        errors.append(f"目录为空: {gpu_dir}")
        return 0

    seen_ids: Set[str] = set()
    seen_rules: Set[str] = set()
    for path in files:
        data = load_json_object(path, errors)
        if data is None:
            continue
        if data.get("schema") != "pc-gpu-quirks-v1":
            errors.append(f"{path} schema 必须为 pc-gpu-quirks-v1")
        if data.get("schema_version") != 1 or not is_strict_int(data.get("schema_version")):
            errors.append(f"{path} schema_version 必须为整数 1")
        if data.get("license") != "MIT":
            errors.append(f"{path} license 必须为 MIT")

        qid = str(data.get("id", "")).strip()
        if not qid:
            errors.append(f"{path} 缺少 id")
        elif qid in seen_ids:
            errors.append(f"{path} id 重复: {qid}")
        else:
            seen_ids.add(qid)

        for text_key in ("vendor", "family", "notes"):
            if not str(data.get(text_key, "")).strip():
                errors.append(f"{path} 缺少 {text_key}")

        pref = data.get("preferred_backend")
        if pref not in ALLOWED_BACKENDS:
            errors.append(f"{path} preferred_backend 非法: {pref!r}")

        hz = data.get("max_safe_refresh_hz")
        if not is_strict_int(hz) or not (30 <= hz <= 185):
            errors.append(f"{path} max_safe_refresh_hz 必须为 [30, 185] 内整数，实际={hz!r}")

        missing_exts = data.get("known_missing_extensions")
        if not isinstance(missing_exts, list) or not all(isinstance(x, str) for x in missing_exts):
            errors.append(f"{path} known_missing_extensions 必须为字符串数组")

        validate_rules(data.get("rules"), path, errors, seen_rules)

    uncovered = sorted(required_rule_ids - seen_rules)
    if uncovered:
        errors.append(f"profiles/gpu_quirks 未覆盖 device-quirks.json 规则: {uncovered}")
    return len(files)


def validate_recipes(recipes_dir: Path, errors: List[str]) -> int:
    """校验 recipes/*.json 的协议、哈希、SDK 与 16KB 页约束。"""
    if not recipes_dir.is_dir():
        errors.append(f"缺失目录: {recipes_dir}")
        return 0
    files = sorted(recipes_dir.glob("*.json"))
    if not files:
        errors.append(f"目录为空: {recipes_dir}")
        return 0

    seen_ids: Set[str] = set()
    for path in files:
        data = load_json_object(path, errors)
        if data is None:
            continue
        if data.get("schema_version") != 1 or not is_strict_int(data.get("schema_version")):
            errors.append(f"{path} schema_version 必须为整数 1")

        rid = str(data.get("id", "")).strip()
        if not rid:
            errors.append(f"{path} 缺少 id")
        elif rid in seen_ids:
            errors.append(f"{path} id 重复: {rid}")
        else:
            seen_ids.add(rid)

        for req_str in ("name", "source", "build_id", "android_version", "license_note"):
            if not str(data.get(req_str, "")).strip():
                errors.append(f"{path} 缺少 {req_str}")

        if data.get("abi") != "arm64-v8a":
            errors.append(f"{path} abi 必须为 arm64-v8a，实际={data.get('abi')!r}")

        sdk = data.get("expect_sdk")
        if not is_strict_int(sdk) or sdk < 34:
            errors.append(f"{path} expect_sdk 必须为 >=34 的整数，实际={sdk!r}")

        agnostic = data.get("pagesize_agnostic")
        if not is_strict_int(agnostic) or agnostic not in (0, 1):
            errors.append(f"{path} pagesize_agnostic 必须为 0 或 1，实际={agnostic!r}")

        min_ps = data.get("min_page_size")
        if not is_strict_int(min_ps) or min_ps not in ALLOWED_PAGE_SIZES:
            errors.append(f"{path} min_page_size 非法: {min_ps!r}")
        elif agnostic == 1 and min_ps < (1 << 14):
            errors.append(f"{path} pagesize_agnostic=1 时 min_page_size 必须 >= 16384，实际={min_ps}")

        url = str(data.get("url", ""))
        if not url.startswith("https://"):
            errors.append(f"{path} url 必须使用 https://")

        sha = str(data.get("sha256", ""))
        if not SHA256_RE.match(sha):
            errors.append(f"{path} sha256 必须为 64 位小写十六进制")

        if "size_bytes" in data:
            sb = data.get("size_bytes")
            if not is_strict_int(sb) or sb <= 0:
                errors.append(f"{path} size_bytes 必须为正整数，实际={sb!r}")

    missing = sorted(REQUIRED_RECIPES - seen_ids)
    if missing:
        errors.append(f"{recipes_dir} 缺失必备配方: {missing}")
    return len(files)


def strip_fenced_code_blocks(text: str) -> str:
    """剔除 Markdown 代码围栏内容，避免误把示例代码里的正则当成链接。"""
    out: List[str] = []
    in_fence = False
    for line in text.splitlines():
        if line.lstrip().startswith("```"):
            in_fence = not in_fence
            continue
        if not in_fence:
            out.append(line)
    return "\n".join(out)


def validate_doc_links(doc_paths: List[Path], errors: List[str]) -> int:
    """校验 Markdown 文档中的相对文件链接是否全部存在。"""
    checked = 0
    for doc in doc_paths:
        if not doc.is_file():
            errors.append(f"文档不存在: {doc}")
            continue
        body = strip_fenced_code_blocks(doc.read_text(encoding="utf-8"))
        for match in MD_LINK_RE.finditer(body):
            raw_target = match.group(1).strip()
            if not raw_target:
                continue
            target = raw_target.split()[0].strip("<>")
            if (
                target.startswith(("http://", "https://", "mailto:", "file://", "#"))
                or target.startswith("data:")
            ):
                continue
            path_part = target.split("#", 1)[0]
            if not path_part:
                continue
            checked += 1
            resolved = (doc.parent / path_part).resolve()
            if not resolved.exists():
                errors.append(f"断链: {doc} -> {raw_target}")
    return checked


def validate_repo(root: Path, check_docs: bool, extra_docs: List[str]) -> Tuple[List[str], Dict[str, int]]:
    """执行完整校验并返回错误列表与统计计数。"""
    errors: List[str] = []
    profiles_dir = root / "profiles"
    required_rules = validate_device_quirks(profiles_dir / "device-quirks.json", errors)
    mem_count = validate_mem_tiers(profiles_dir / "mem_tier", errors)
    gpu_count = validate_gpu_quirks(profiles_dir / "gpu_quirks", required_rules, errors)
    recipe_count = validate_recipes(root / "recipes", errors)
    doc_links = 0
    if check_docs:
        docs = [root / rel for rel in DEFAULT_DOCS] + [Path(p) for p in extra_docs]
        doc_links = validate_doc_links(docs, errors)
    stats = {
        "device_rules": len(required_rules),
        "mem_tiers": mem_count,
        "gpu_quirks": gpu_count,
        "recipes": recipe_count,
        "doc_links": doc_links,
    }
    return errors, stats


def run_self_test() -> List[str]:
    """负例自检：验证五类非法输入均被校验器显式拒绝。"""
    failures: List[str] = []
    with tempfile.TemporaryDirectory(prefix="pc_val_selftest_") as td:
        tmp = Path(td)

        # 负例 1：非法正则
        bad_quirk = tmp / "bad_quirks.json"
        bad_quirk.write_text(
            json.dumps(
                {
                    "schema": "pc-device-quirks-v1",
                    "license": "MIT",
                    "rules": [
                        {
                            "rule_id": "bad_re",
                            "match_kernel_prefix": "",
                            "match_soc_regex": "[unclosed",
                            "match_gl_renderer_regex": "",
                            "action": "FORCE_GLES_TRANSLATE",
                            "user_notice_key": "k",
                        }
                    ],
                }
            ),
            encoding="utf-8",
        )
        errs1: List[str] = []
        validate_device_quirks(bad_quirk, errs1)
        if not errs1:
            failures.append("negative_bad_regex_not_rejected")

        # 负例 2：内存区间重叠
        mem_dir = tmp / "mem_tier"
        mem_dir.mkdir()
        base_mem = {
            "schema": "pc-mem-tier-v1",
            "schema_version": 1,
            "license": "MIT",
            "name": "t",
            "freeze_idle_sec": 30,
            "offscreen_max_bg_hz": 1,
            "max_fusion_sessions": 2,
            "gpu_target_hz_cap": 60,
            "gpu_ahb_slots": 3,
            "art_heap_max_mb": 256,
            "prealloc_16k_pool": False,
            "reference_device": "ref",
        }
        for tid, lo, hi in (("low_6g", 0, 6144), ("balanced_8g", 6000, 10240), ("flagship_12g", 10241, 65536)):
            item = dict(base_mem, id=tid, ram_min_mb=lo, ram_max_mb=hi)
            (mem_dir / f"{tid}.json").write_text(json.dumps(item), encoding="utf-8")
        errs2: List[str] = []
        validate_mem_tiers(mem_dir, errs2)
        if not any("重叠" in e for e in errs2):
            failures.append("negative_mem_overlap_not_rejected")

        # 负例 3：非 HTTPS 配方 URL
        rec_dir = tmp / "recipes"
        rec_dir.mkdir()
        base_rec = {
            "schema_version": 1,
            "name": "r",
            "source": "s",
            "build_id": "b",
            "android_version": "14",
            "abi": "arm64-v8a",
            "expect_sdk": 34,
            "pagesize_agnostic": 0,
            "min_page_size": 1 << 12,
            "url": "http://example.invalid/gsi.zip",
            "sha256": "0" * 64,
            "license_note": "n",
        }
        (rec_dir / "android14_4k_gsi.json").write_text(json.dumps(dict(base_rec, id="android14_4k_gsi")), encoding="utf-8")
        # 负例 4：pagesize_agnostic=1 却写 4KB min_page_size
        rec16 = dict(
            base_rec,
            id="android15_16k_gsi",
            expect_sdk=35,
            pagesize_agnostic=1,
            min_page_size=1 << 12,
            url="https://example.invalid/gsi16.zip",
        )
        (rec_dir / "android15_16k_gsi.json").write_text(json.dumps(rec16), encoding="utf-8")
        errs3: List[str] = []
        validate_recipes(rec_dir, errs3)
        if not any("https://" in e for e in errs3):
            failures.append("negative_non_https_not_rejected")
        if not any("16384" in e for e in errs3):
            failures.append("negative_16k_min_ps_not_rejected")

        # 负例 5：Markdown 断链
        bad_doc = tmp / "bad.md"
        bad_doc.write_text("see [missing](does_not_exist.md)\n", encoding="utf-8")
        errs4: List[str] = []
        validate_doc_links([bad_doc], errs4)
        if not any("断链" in e for e in errs4):
            failures.append("negative_broken_doc_link_not_rejected")
    return failures


def main() -> int:
    parser = argparse.ArgumentParser(description="校验 PhantomCore profiles/recipes 与文档相对链接")
    parser.add_argument("--root", default="", help="仓库根目录（默认自动由脚本位置推导）")
    parser.add_argument("--check-docs", action="store_true", help="同时检查 README/AGENTS/USER_GUIDE 相对链接")
    parser.add_argument("--doc", action="append", default=[], help="追加待检查文档路径")
    parser.add_argument("--self-test", action="store_true", help="运行内置负例自检")
    args = parser.parse_args()

    root = Path(args.root).resolve() if args.root else Path(__file__).resolve().parent.parent
    errors, stats = validate_repo(root, args.check_docs, args.doc)

    if args.self_test:
        st_fail = run_self_test()
        if st_fail:
            errors.extend(f"self-test 失败: {f}" for f in st_fail)
        else:
            print("SELF_TEST_PASS=5/5")

    if errors:
        for err in errors:
            print(f"ERROR: {err}", file=sys.stderr)
        print(f"VALIDATE_PROFILES_FAIL errors={len(errors)}", file=sys.stderr)
        return 1

    print(
        "VALIDATE_PROFILES_PASS "
        f"device_rules={stats['device_rules']} "
        f"mem_tiers={stats['mem_tiers']} "
        f"gpu_quirks={stats['gpu_quirks']} "
        f"recipes={stats['recipes']} "
        f"doc_links={stats['doc_links']}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
