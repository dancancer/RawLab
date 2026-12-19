#!/usr/bin/env python3
"""Verify 100% bijection and unidirectional 8-layer DAG invariants for lutools/src/.

Parses the `git mv` mapping table in `docs/architecture/lutools-8layer-dag.md`,
asserts a 1-to-1 match with every non-build file under `lutools/src/`, builds
the internal `#include` graph across `lutools/src/`, and checks that every edge
either obeys the target 8-layer DAG + `analog/` plugin contract or belongs to
the explicitly enumerated transitional baseline exceptions (to be retired in
PR-6A / PR-7).
"""

from __future__ import annotations

import argparse
import collections
import json
import os
from pathlib import Path, PurePosixPath
import posixpath
import re
import sys


REPO_ROOT = Path(__file__).resolve().parents[2]
DOC_PATH = REPO_ROOT / "docs/architecture/lutools-8layer-dag.md"
SRC_ROOT = REPO_ROOT / "lutools/src"

CODE_SUFFIXES = {".h", ".hpp", ".hh", ".c", ".cc", ".cpp", ".mm", ".m"}
IGNORED_DIR_NAMES = {"__pycache__", ".git", ".cache", "build", ".build"}
IGNORED_FILE_NAMES = {".DS_Store", "Thumbs.db"}

VALID_TARGET_PREFIXES = (
    "base/",
    "platform/",
    "codecs/",
    "domain/gpu_plan/",
    "domain/recipe/",
    "domain/store/",
    "domain/color/",
    "domain/tone/",
    "domain/geometry/",
    "domain/effects/",
    "domain/hdr/",
    "backends/cpu_hwy/",
    "backends/gpu/common/",
    "backends/gpu/metal/",
    "backends/gpu/gles/",
    "backends/gpu/d3d11/",
    "backends/ai/",
    "analog/",
    "pipeline/",
    "ffi/",
    "cli/",
)

MAPPING_ROW_RE = re.compile(
    r"^\|\s*`lutools/src/([^`]+)`\s*\|\s*`lutools/src/([^`]+)`\s*\|"
)
INCLUDE_RE = re.compile(r'^\s*#\s*include\s*"([^"]+)"')
COMMENT_BLOCK_RE = re.compile(r"/\*[\s\S]*?\*/")
STRING_OR_COMMENT_LINE_RE = re.compile(r"//[^\n]*")

# Transitional baseline edges retired in PR-6A (must remain empty).
TRANSITIONAL_BASELINE_EXCEPTIONS: dict[tuple[str, str], str] = {}


def parse_mapping_table(doc_path: Path) -> tuple[dict[str, str], list[str]]:
    errors: list[str] = []
    if not doc_path.is_file():
        return {}, [f"Missing architecture doc: {doc_path}"]

    mapping: dict[str, str] = {}
    seen_targets: dict[str, str] = {}
    for lineno, line in enumerate(doc_path.read_text(encoding="utf-8").splitlines(), start=1):
        match = MAPPING_ROW_RE.match(line.strip())
        if not match:
            continue
        src_rel, tgt_rel = match.group(1).strip(), match.group(2).strip()
        if src_rel in mapping:
            errors.append(f"{doc_path.name}:{lineno}: duplicate source mapping for {src_rel}")
            continue
        if not tgt_rel.startswith(VALID_TARGET_PREFIXES):
            errors.append(f"{doc_path.name}:{lineno}: invalid target layer prefix for {src_rel} -> {tgt_rel}")
        if tgt_rel in seen_targets:
            errors.append(
                f"{doc_path.name}:{lineno}: duplicate target path {tgt_rel} "
                f"(already mapped from {seen_targets[tgt_rel]})"
            )
        seen_targets[tgt_rel] = src_rel
        mapping[src_rel] = tgt_rel

    if not mapping:
        errors.append(f"No mapping rows parsed from {doc_path}")
    return mapping, errors


def list_disk_src_files(src_root: Path) -> list[str]:
    files: list[str] = []
    for dirpath, dirnames, filenames in os.walk(src_root):
        dirnames[:] = sorted(
            d for d in dirnames
            if d not in IGNORED_DIR_NAMES and not d.startswith("build-") and not d.startswith("cmake-build")
        )
        for fname in sorted(filenames):
            if fname in IGNORED_FILE_NAMES:
                continue
            rel = (Path(dirpath) / fname).relative_to(src_root).as_posix()
            files.append(rel)
    return sorted(files)


def strip_c_comments(text: str) -> str:
    no_block = COMMENT_BLOCK_RE.sub(lambda m: "\n" * m.group(0).count("\n"), text)
    return STRING_OR_COMMENT_LINE_RE.sub("", no_block)


def resolve_internal_include(
    src_rel: str,
    raw_inc: str,
    file_set: set[str],
) -> str | None:
    inc = raw_inc.strip().replace("\\", "/")
    while inc.startswith("./"):
        inc = inc[2:]
    parent = PurePosixPath(src_rel).parent
    rel_candidate = posixpath.normpath((parent / inc).as_posix())
    if rel_candidate in file_set:
        return rel_candidate
    if inc in file_set:
        return inc
    return None


def is_edge_allowed(src_target: str, dep_target: str) -> tuple[bool, str]:
    slayer = src_target.split("/", 1)[0]
    dlayer = dep_target.split("/", 1)[0]

    if slayer == "base":
        ok = dlayer == "base"
        return ok, "" if ok else "base/ may only include include/ or base/"
    if slayer == "platform":
        ok = dlayer in {"base", "platform"}
        return ok, "" if ok else "platform/ may only include include/, base/, or platform/"
    if slayer == "codecs":
        ok = dlayer in {"base", "platform", "codecs"}
        return ok, "" if ok else "codecs/ may only include include/, base/, platform/, or codecs/"
    if slayer == "domain":
        ok = dlayer in {"base", "platform", "codecs", "domain"}
        return ok, "" if ok else "domain/ may not include backends/, analog/, pipeline/, ffi/, or cli/"
    if slayer == "backends":
        ok = dlayer in {"base", "platform", "domain", "backends"}
        return ok, "" if ok else "backends/ may only include include/, base/, platform/, domain/, or backends/"
    if slayer == "analog":
        ok = dlayer in {"base", "analog"} or dep_target.startswith("backends/gpu/common/")
        return ok, "" if ok else "analog/ may only include include/, base/, backends/gpu/common/, or analog/"
    if slayer == "pipeline":
        ok = dlayer in {"base", "platform", "codecs", "domain", "backends", "pipeline"} or dep_target == "analog/analog_engine_entry.h"
        return ok, "" if ok else "pipeline/ may not include ffi/, cli/, or analog/ internal headers"
    if slayer == "ffi":
        ok = dlayer in {"base", "platform", "codecs", "domain", "pipeline", "ffi"}
        return ok, "" if ok else "ffi/ may not include backends/, analog/, or cli/"
    if slayer == "cli":
        ok = dlayer == "cli"
        return ok, "" if ok else "cli/ may only include public sony2fuji/ headers or local cli/ headers"
    return False, f"Unknown source layer {slayer}"


def run_verification(strict: bool = False) -> dict:
    mapping, parse_errors = parse_mapping_table(DOC_PATH)
    disk_files = list_disk_src_files(SRC_ROOT)
    disk_set = set(disk_files)
    mapped_set = set(mapping.keys())

    unmapped = sorted(disk_set - mapped_set)
    missing_on_disk = sorted(mapped_set - disk_set)

    bijection_errors = list(parse_errors)
    if unmapped:
        bijection_errors.append(f"Unmapped files on disk ({len(unmapped)}): {unmapped}")
    if missing_on_disk:
        bijection_errors.append(f"Mapped files missing from disk ({len(missing_on_disk)}): {missing_on_disk}")

    # Only check includes when bijection for mapped files holds cleanly on disk
    resolved_edges = 0
    dag_ok_edges = 0
    transitional_edges: list[dict] = []
    unexpected_violations: list[dict] = []
    seen_transitional_keys: set[tuple[str, str]] = set()

    for src_rel in sorted(disk_set & mapped_set):
        src_path = SRC_ROOT / src_rel
        if src_path.suffix.lower() not in CODE_SUFFIXES:
            continue
        cleaned = strip_c_comments(src_path.read_text(encoding="utf-8", errors="replace"))
        src_target = mapping[src_rel]
        for lineno, line in enumerate(cleaned.splitlines(), start=1):
            m = INCLUDE_RE.match(line)
            if not m:
                continue
            dep_rel = resolve_internal_include(src_rel, m.group(1), disk_set)
            if dep_rel is None:
                continue
            resolved_edges += 1
            dep_target = mapping.get(dep_rel, dep_rel)
            allowed, reason = is_edge_allowed(src_target, dep_target)
            if allowed:
                dag_ok_edges += 1
                continue

            edge_key = (src_rel, dep_rel)
            record = {
                "line": lineno,
                "src_current": src_rel,
                "src_target": src_target,
                "dep_current": dep_rel,
                "dep_target": dep_target,
                "reason": reason,
            }
            if not strict and edge_key in TRANSITIONAL_BASELINE_EXCEPTIONS:
                seen_transitional_keys.add(edge_key)
                record["exception_group"] = TRANSITIONAL_BASELINE_EXCEPTIONS[edge_key]
                transitional_edges.append(record)
            else:
                unexpected_violations.append(record)

    stale_exceptions = sorted(set(TRANSITIONAL_BASELINE_EXCEPTIONS.keys()) - seen_transitional_keys)
    layer_counts = dict(sorted(collections.Counter(t.split("/", 1)[0] for t in mapping.values()).items()))

    passed = (
        not bijection_errors
        and not unexpected_violations
        and (not strict or not transitional_edges)
    )
    return {
        "passed": passed,
        "strict": strict,
        "disk_file_count": len(disk_files),
        "mapped_file_count": len(mapping),
        "layer_counts": layer_counts,
        "resolved_internal_edges": resolved_edges,
        "dag_compliant_edges": dag_ok_edges,
        "transitional_exception_edges": transitional_edges,
        "stale_transitional_exceptions": stale_exceptions,
        "bijection_errors": bijection_errors,
        "unexpected_violations": unexpected_violations,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--strict", action="store_true", help="Fail if any transitional exceptions remain")
    parser.add_argument("--json", action="store_true", help="Emit JSON report")
    args = parser.parse_args()

    report = run_verification(strict=args.strict)
    if args.json:
        print(json.dumps(report, indent=2))
    else:
        print(
            f"lutools/src bijection: {report['mapped_file_count']}/{report['disk_file_count']} files mapped; "
            f"layers={report['layer_counts']}"
        )
        print(
            f"include graph: {report['resolved_internal_edges']} internal edges checked "
            f"({report['dag_compliant_edges']} DAG-clean, "
            f"{len(report['transitional_exception_edges'])} documented transitional baseline exceptions)"
        )
        if report["bijection_errors"]:
            for err in report["bijection_errors"]:
                print(f"[ERROR] {err}", file=sys.stderr)
        if report["unexpected_violations"]:
            for item in report["unexpected_violations"]:
                print(
                    f"[VIOLATION] {item['src_target']} ({item['src_current']}:{item['line']}) "
                    f"-> {item['dep_target']} ({item['dep_current']}): {item['reason']}",
                    file=sys.stderr,
                )
        if report["stale_transitional_exceptions"] and not args.strict:
            print(
                f"[NOTE] {len(report['stale_transitional_exceptions'])} transitional exception(s) "
                "no longer present on disk (ready to retire from allowlist)."
            )
        if report["passed"]:
            print("verify_arch_dag_map: PASS")
        else:
            print("verify_arch_dag_map: FAIL", file=sys.stderr)
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
