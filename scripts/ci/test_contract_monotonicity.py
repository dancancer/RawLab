from __future__ import annotations

import ast
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile
import tomllib
import unittest


ROOT = Path(__file__).resolve().parents[2]
_CI_DIR = str(Path(__file__).resolve().parent)
if _CI_DIR not in sys.path:
    sys.path.insert(0, _CI_DIR)

from high_risk_paths import high_risk_touched  # noqa: E402


RATCHET_JSON_FILES: tuple[str, ...] = (
    "scripts/ci/source-size-ratchet.json",
    "scripts/ci/directory-topology-ratchet.json",
    "scripts/ci/architecture-boundaries-ratchet.json",
)

ADJUSTMENT_FIELDS_SPEC = "Shared/specs/adjustment-fields-v1.json"
PYPROJECT_TOML = "pyproject.toml"

RESET_RUNNERS: dict[str, re.Pattern[str]] = {
    "RawLabMac/tests/ResetScenarioTests.swift": re.compile(
        r"(?m)^\s*(?:public\s+|internal\s+|private\s+)?static\s+let\s+maxKnownFieldDivergences\s*=\s*(\d+)[ \t]*(?:;|//|$)"
    ),
    "RawLab/tests/ResetScenarioTests.swift": re.compile(
        r"(?m)^\s*(?:public\s+|internal\s+|private\s+)?static\s+let\s+maxKnownFieldDivergences\s*=\s*(\d+)[ \t]*(?:;|//|$)"
    ),
    "RawLabAndroid/app/src/test/java/com/rawlab/android/adjustments/ResetScenarioTest.kt": re.compile(
        r"(?m)^\s*private\s+val\s+maxKnownFieldDivergences\s*=\s*(\d+)[ \t]*(?:;|//|$)"
    ),
    "RawLabWindows/tests/editing/ResetScenarioChecks.cs": re.compile(
        r"(?m)^\s*private\s+const\s+int\s+MaxKnownFieldDivergences\s*=\s*(\d+)[ \t]*;[ \t]*(?://|$)"
    ),
}

EDIT_RECORD_RUNNERS: dict[str, re.Pattern[str]] = {
    "RawLabMac/tests/EditRecordFixtureTests.swift": re.compile(
        r"(?m)^\s*private\s+let\s+maxKnownEditRecordDivergences\s*=\s*(\d+)[ \t]*(?:;|//|$)"
    ),
    "RawLab/tests/EditRecordFixtureTests.swift": re.compile(
        r"(?m)^\s*private\s+let\s+maxKnownEditRecordDivergences\s*=\s*(\d+)[ \t]*(?:;|//|$)"
    ),
    "RawLabAndroid/app/src/test/java/com/rawlab/android/settings/EditRecordFixtureTest.kt": re.compile(
        r"(?m)^\s*private\s+val\s+maxKnownEditRecordDivergences\s*=\s*(\d+)[ \t]*(?:;|//|$)"
    ),
    "RawLabWindows/tests/editing/EditRecordFixtureChecks.cs": re.compile(
        r"(?m)^\s*private\s+const\s+int\s+MaxKnownEditRecordDivergences\s*=\s*(\d+)[ \t]*;[ \t]*(?://|$)"
    ),
}

PYTHON_LEDGER_FILES: tuple[str, ...] = (
    "scripts/ci/test_reset_scenarios.py",
    "scripts/ci/test_edit_records.py",
    "lutools/tools/verify_arch_dag_map.py",
    "scripts/ci/test_single_param_channel.py",
    "scripts/ci/check_ctest_inventory.py",
    "scripts/ci/test_adjustment_fields_spec.py",
    "scripts/ci/test_analog_open_source.py",
    "scripts/ci/test_d3d11_vram_allocator.py",
)

MUTATING_METHODS: frozenset[str] = frozenset({
    "add",
    "append",
    "clear",
    "difference_update",
    "discard",
    "extend",
    "insert",
    "intersection_update",
    "pop",
    "popitem",
    "remove",
    "setdefault",
    "symmetric_difference_update",
    "update",
})


def _run_git(repo_root: Path, *args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        ["git", *args],
        cwd=repo_root,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )


def _git_rev_parse(repo_root: Path, ref: str) -> str | None:
    proc = _run_git(repo_root, "rev-parse", "--verify", "--quiet", f"{ref}^{{commit}}")
    if proc.returncode != 0:
        return None
    sha = proc.stdout.strip()
    return sha or None


def _has_uncommitted_changes(repo_root: Path) -> bool:
    proc = _run_git(repo_root, "status", "--porcelain")
    return proc.returncode == 0 and bool(proc.stdout.strip())


def resolve_diff_base(repo_root: Path, env: dict[str, str] | None = None) -> str | None:
    """Resolve the git base revision for R-GOV-1 monotonicity comparisons."""
    environ = os.environ if env is None else env
    explicit = environ.get("RAWLAB_CONTRACT_BASE", "").strip()
    if explicit:
        return explicit

    head_sha = _git_rev_parse(repo_root, "HEAD")
    if head_sha is None:
        return None

    is_hosted_ci = (
        environ.get("GITHUB_ACTIONS") == "true"
        and environ.get("GITHUB_EVENT_NAME") in {"pull_request", "push"}
    )

    candidate_refs: list[str] = ["origin/development"]
    gh_base = environ.get("GITHUB_BASE_REF", "").strip()
    if gh_base and f"origin/{gh_base}" not in candidate_refs:
        candidate_refs.append(f"origin/{gh_base}")

    for candidate_ref in candidate_refs:
        mb = _run_git(repo_root, "merge-base", candidate_ref, "HEAD")
        if mb.returncode == 0:
            base = mb.stdout.strip()
            if base and base != head_sha:
                return base
            if base == head_sha and not is_hosted_ci and _has_uncommitted_changes(repo_root):
                return head_sha

    parent = _git_rev_parse(repo_root, "HEAD^1")
    if parent:
        return parent

    return None


def changed_paths(repo_root: Path, base_rev: str | None) -> list[str]:
    """Return sorted changed + untracked repo-relative paths since `base_rev`."""
    effective_base = base_rev
    if effective_base is None:
        if _git_rev_parse(repo_root, "HEAD") is not None and _has_uncommitted_changes(repo_root):
            effective_base = "HEAD"
        else:
            return []

    diff_proc = subprocess.run(
        ["git", "diff", "--name-only", "--no-renames", "-z", effective_base],
        cwd=repo_root,
        capture_output=True,
    )
    if diff_proc.returncode != 0:
        raise RuntimeError(f"git diff against {effective_base!r} failed: {diff_proc.stderr.decode(errors='replace')}")

    untracked_proc = subprocess.run(
        ["git", "ls-files", "-z", "--others", "--exclude-standard"],
        cwd=repo_root,
        capture_output=True,
    )
    paths: set[str] = set()
    for raw in diff_proc.stdout.split(b"\0") + untracked_proc.stdout.split(b"\0"):
        if raw:
            paths.add(raw.decode("utf-8", errors="surrogateescape"))
    return sorted(paths)


def high_risk_changes(repo_root: Path, base_rev: str | None) -> list[str]:
    """Return sorted normalized high-risk paths touched between `base_rev` and working tree."""
    return high_risk_touched(changed_paths(repo_root, base_rev))


def _read_base_texts(repo_root: Path, base_rev: str, rel_paths: list[str]) -> dict[str, str]:
    if not rel_paths:
        return {}
    specs = "".join(f"{base_rev}:{rel}\n" for rel in rel_paths).encode("utf-8")
    proc = subprocess.run(
        ["git", "cat-file", "--batch"],
        cwd=repo_root,
        input=specs,
        capture_output=True,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"git cat-file --batch failed: {proc.stderr.decode(errors='replace')}")

    raw = proc.stdout
    pos = 0
    results: dict[str, str] = {}
    for rel in rel_paths:
        nl = raw.find(b"\n", pos)
        if nl == -1:
            break
        header = raw[pos:nl].decode("utf-8", errors="replace")
        pos = nl + 1
        if header.endswith(" missing"):
            continue
        parts = header.split()
        if len(parts) != 3 or parts[1] != "blob":
            continue
        size = int(parts[2])
        payload = raw[pos : pos + size]
        pos += size + 1
        results[rel] = payload.decode("utf-8", errors="replace")
    return results


def _strip_c_comments(source: str) -> str:
    out: list[str] = []
    i, n = 0, len(source)
    in_str = False
    while i < n:
        ch = source[i]
        if in_str:
            out.append(ch)
            if ch == "\\" and i + 1 < n:
                out.append(source[i + 1])
                i += 2
                continue
            if ch == '"':
                in_str = False
            i += 1
        elif ch == '"':
            in_str = True
            out.append(ch)
            i += 1
        elif source.startswith("//", i):
            nl = source.find("\n", i)
            i = n if nl == -1 else nl
        elif source.startswith("/*", i):
            end = source.find("*/", i + 2)
            i = n if end == -1 else end + 2
        else:
            out.append(ch)
            i += 1
    return "".join(out)


def _eval_const_expr(node: ast.AST):
    if isinstance(node, ast.Constant):
        return node.value
    if isinstance(node, ast.Tuple):
        return tuple(_eval_const_expr(elt) for elt in node.elts)
    if isinstance(node, ast.List):
        return [_eval_const_expr(elt) for elt in node.elts]
    if isinstance(node, ast.Set):
        return {_eval_const_expr(elt) for elt in node.elts}
    if isinstance(node, ast.Dict):
        return {
            _eval_const_expr(k): _eval_const_expr(v)
            for k, v in zip(node.keys, node.values)
            if k is not None
        }
    if isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and not node.keywords:
        fn = node.func.id
        if fn in {"frozenset", "set", "tuple", "list"}:
            if not node.args:
                return {"frozenset": frozenset, "set": set, "tuple": tuple, "list": list}[fn]()
            if len(node.args) == 1:
                arg_val = _eval_const_expr(node.args[0])
                return {"frozenset": frozenset, "set": set, "tuple": tuple, "list": list}[fn](arg_val)
    return ast.literal_eval(node)


def _target_contains_name(node: ast.AST, name: str) -> bool:
    if isinstance(node, ast.Name):
        return node.id == name
    if isinstance(node, (ast.Tuple, ast.List)):
        return any(_target_contains_name(elt, name) for elt in node.elts)
    if isinstance(node, ast.Starred):
        return _target_contains_name(node.value, name)
    return False


def _extract_module_constant(source: str, name: str, rel_path: str):
    tree = ast.parse(source, filename=rel_path)
    top_defs: list[tuple[ast.stmt, ast.AST]] = []
    for stmt in tree.body:
        if isinstance(stmt, ast.Assign):
            for target in stmt.targets:
                if isinstance(target, ast.Name) and target.id == name:
                    top_defs.append((stmt, stmt.value))
        elif isinstance(stmt, ast.AnnAssign):
            if isinstance(stmt.target, ast.Name) and stmt.target.id == name and stmt.value is not None:
                top_defs.append((stmt, stmt.value))

    if not top_defs:
        raise ValueError(f"{rel_path}: missing constant {name}")
    if len(top_defs) > 1:
        raise ValueError(f"{rel_path}: constant {name} must be assigned exactly once (found {len(top_defs)})")

    def_stmt, value_node = top_defs[0]

    for node in ast.walk(tree):
        if node is def_stmt:
            continue
        if isinstance(node, ast.Assign):
            if any(_target_contains_name(t, name) for t in node.targets):
                raise ValueError(f"{rel_path}: forbidden reassignment or mutation of {name}")
            for t in node.targets:
                if isinstance(t, ast.Subscript) and isinstance(t.value, ast.Name) and t.value.id == name:
                    raise ValueError(f"{rel_path}: forbidden subscript mutation of {name}")
        elif isinstance(node, ast.AnnAssign):
            if _target_contains_name(node.target, name):
                raise ValueError(f"{rel_path}: forbidden annotated reassignment of {name}")
            if isinstance(node.target, ast.Subscript) and isinstance(node.target.value, ast.Name) and node.target.value.id == name:
                raise ValueError(f"{rel_path}: forbidden subscript mutation of {name}")
        elif isinstance(node, ast.AugAssign):
            if _target_contains_name(node.target, name) or (
                isinstance(node.target, ast.Subscript)
                and isinstance(node.target.value, ast.Name)
                and node.target.value.id == name
            ):
                raise ValueError(f"{rel_path}: forbidden augmented assignment to {name}")
        elif isinstance(node, ast.NamedExpr) and node.target.id == name:
            raise ValueError(f"{rel_path}: forbidden walrus reassignment to {name}")
        elif isinstance(node, ast.Delete):
            for t in node.targets:
                if _target_contains_name(t, name) or (
                    isinstance(t, ast.Subscript) and isinstance(t.value, ast.Name) and t.value.id == name
                ):
                    raise ValueError(f"{rel_path}: forbidden deletion on {name}")
        elif isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute):
            if (
                isinstance(node.func.value, ast.Name)
                and node.func.value.id == name
                and node.func.attr in MUTATING_METHODS
            ):
                raise ValueError(f"{rel_path}: forbidden mutating call {name}.{node.func.attr}()")

    return _eval_const_expr(value_node)


def _is_number(val) -> bool:
    return isinstance(val, (int, float)) and not isinstance(val, bool)


def _renamed_paths(repo_root: Path, effective_base: str) -> dict[str, str]:
    proc = subprocess.run(
        [
            "git",
            "-c",
            "diff.renames=true",
            "-c",
            "diff.renameLimit=0",
            "diff",
            "-B",
            "--find-renames=25%",
            "--diff-filter=R",
            "--name-status",
            "-z",
            effective_base,
        ],
        cwd=repo_root,
        capture_output=True,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"git rename diff against {effective_base!r} failed: {proc.stderr.decode(errors='replace')}")
    tokens = [tok for tok in proc.stdout.split(b"\0") if tok]
    if len(tokens) % 3 != 0:
        raise RuntimeError(f"Malformed git rename diff output ({len(tokens)} NUL tokens)")
    renames: dict[str, str] = {}
    for idx in range(0, len(tokens), 3):
        status = tokens[idx].decode("utf-8", errors="surrogateescape")
        old_path = tokens[idx + 1].decode("utf-8", errors="surrogateescape")
        new_path = tokens[idx + 2].decode("utf-8", errors="surrogateescape")
        if not status.startswith("R"):
            raise RuntimeError(f"Unexpected status {status!r} in --diff-filter=R output")
        renames[old_path] = new_path
    return renames


def _remap_flat_map(base_map: dict, renames: dict[str, str]) -> dict:
    remapped: dict = {}
    for path, val in base_map.items():
        if path not in renames:
            remapped[path] = val
    for old_path, new_path in renames.items():
        if old_path not in base_map:
            continue
        old_val = base_map[old_path]
        if new_path in remapped and _is_number(remapped[new_path]) and _is_number(old_val):
            remapped[new_path] = min(remapped[new_path], old_val)
        else:
            remapped[new_path] = old_val
    return remapped


def _merge_fn_maps(existing, incoming):
    if not isinstance(incoming, dict):
        return incoming
    if not isinstance(existing, dict):
        return dict(incoming)
    merged = dict(existing)
    for fn_name, old_cap in incoming.items():
        if fn_name in merged and _is_number(merged[fn_name]) and _is_number(old_cap):
            merged[fn_name] = min(merged[fn_name], old_cap)
        else:
            merged[fn_name] = old_cap
    return merged


def _remap_nested_function_map(base_files: dict, renames: dict[str, str]) -> dict:
    remapped: dict = {}
    for fpath, fn_map in base_files.items():
        if fpath not in renames:
            remapped[fpath] = dict(fn_map) if isinstance(fn_map, dict) else fn_map
    for old_path, new_path in renames.items():
        if old_path not in base_files:
            continue
        old_fns = base_files[old_path]
        if new_path in remapped:
            remapped[new_path] = _merge_fn_maps(remapped[new_path], old_fns)
        else:
            remapped[new_path] = dict(old_fns) if isinstance(old_fns, dict) else old_fns
    return remapped


def _check_numeric_map_monotonic(rel: str, section: str, base_map: dict, cur_map: dict) -> list[str]:
    errors: list[str] = []
    added = sorted(set(cur_map) - set(base_map))
    if added:
        errors.append(f"{rel} [{section}]: cannot add new baselined keys {added}")
    for key in sorted(set(cur_map) & set(base_map)):
        if not _is_number(cur_map[key]) or not _is_number(base_map[key]):
            errors.append(f"{rel} [{section}]: expected numeric watermark for {key!r}")
            continue
        if cur_map[key] > base_map[key]:
            errors.append(f"{rel} [{section}]: watermark increased for {key!r}: {base_map[key]} -> {cur_map[key]}")
    return errors


def _check_timeout_ceilings_monotonic(rel: str, section: str, base_map: dict, cur_map: dict) -> list[str]:
    errors: list[str] = []
    removed = sorted(set(base_map) - set(cur_map))
    if removed:
        errors.append(f"{rel} [{section}]: cannot remove timeout ceiling keys {removed}")
    for key, cur_val in sorted(cur_map.items()):
        if not _is_number(cur_val) or not (0 < cur_val <= 1500.0):
            errors.append(f"{rel} [{section}]: expected numeric timeout in (0, 1500] for {key!r}")
    for key in sorted(set(cur_map) & set(base_map)):
        if not _is_number(base_map[key]):
            errors.append(f"{rel} [{section}]: expected numeric watermark for {key!r}")
            continue
        if _is_number(cur_map[key]) and cur_map[key] > base_map[key]:
            errors.append(f"{rel} [{section}]: watermark increased for {key!r}: {base_map[key]} -> {cur_map[key]}")
    return errors


def _check_ratchet_json(
    rel: str,
    base_doc: dict,
    cur_doc: dict,
    renames: dict[str, str] | None = None,
) -> list[str]:
    errors: list[str] = []
    rename_map = renames or {}
    remap_sections = {
        "scripts/ci/source-size-ratchet.json": {"oversized_files"},
        "scripts/ci/architecture-boundaries-ratchet.json": {
            "legacy_experiments_refs",
            "legacy_pixel_loops",
            "legacy_color_matrices",
        },
    }.get(rel, set())
    for key, base_val in base_doc.items():
        if key in {
            "oversized_files",
            "oversized_functions",
            "oversized_directories",
            "shrinking_root_files",
            "legacy_experiments_refs",
            "legacy_pixel_loops",
            "legacy_color_matrices",
        }:
            if key not in cur_doc:
                errors.append(f"{rel}: removed ratchet section {key!r}")
            continue
        if (key.startswith("max_") or key.startswith("shrink_step_")) and _is_number(base_val):
            cur_val = cur_doc.get(key)
            if not _is_number(cur_val):
                errors.append(f"{rel}: missing numeric threshold {key!r}")
            elif cur_val > base_val:
                errors.append(f"{rel}: threshold {key!r} increased from {base_val} to {cur_val}")

    for flat_section in (
        "oversized_files",
        "oversized_directories",
        "legacy_experiments_refs",
        "legacy_pixel_loops",
        "legacy_color_matrices",
    ):
        if flat_section in base_doc and flat_section in cur_doc:
            effective_base_map = (
                _remap_flat_map(base_doc[flat_section], rename_map)
                if flat_section in remap_sections and rename_map
                else base_doc[flat_section]
            )
            errors.extend(
                _check_numeric_map_monotonic(rel, flat_section, effective_base_map, cur_doc[flat_section])
            )

    if "oversized_functions" in base_doc and "oversized_functions" in cur_doc:
        base_files = (
            _remap_nested_function_map(base_doc["oversized_functions"], rename_map)
            if rel == "scripts/ci/source-size-ratchet.json" and rename_map
            else base_doc["oversized_functions"]
        )
        cur_files = cur_doc["oversized_functions"]
        added_files = sorted(set(cur_files) - set(base_files))
        if added_files:
            errors.append(f"{rel} [oversized_functions]: cannot add new baselined files {added_files}")
        for fpath in sorted(set(cur_files) & set(base_files)):
            errors.extend(
                _check_numeric_map_monotonic(
                    rel,
                    f"oversized_functions.{fpath}",
                    base_files[fpath],
                    cur_files[fpath],
                )
            )

    if "shrinking_root_files" in base_doc and "shrinking_root_files" in cur_doc:
        base_roots = base_doc["shrinking_root_files"]
        cur_roots = cur_doc["shrinking_root_files"]
        added_subsystems = sorted(set(cur_roots) - set(base_roots))
        if added_subsystems:
            errors.append(f"{rel} [shrinking_root_files]: cannot add new subsystems {added_subsystems}")
        for sub in sorted(set(cur_roots) & set(base_roots)):
            added_entries = sorted(set(cur_roots[sub]) - set(base_roots[sub]))
            if added_entries:
                errors.append(
                    f"{rel} [shrinking_root_files.{sub}]: cannot add new stray root files {added_entries}"
                )

    return errors


def _check_adjustment_fields_spec(base_doc: dict, cur_doc: dict) -> list[str]:
    errors: list[str] = []
    rel = ADJUSTMENT_FIELDS_SPEC
    base_pol = base_doc.get("divergence_policy", {})
    cur_pol = cur_doc.get("divergence_policy", {})

    if cur_pol.get("monotonic_non_increasing") is not True:
        errors.append(f"{rel}: divergence_policy.monotonic_non_increasing must remain true")

    if _is_number(base_pol.get("max_divergent_fields")) and _is_number(cur_pol.get("max_divergent_fields")):
        if cur_pol["max_divergent_fields"] > base_pol["max_divergent_fields"]:
            errors.append(
                f"{rel}: divergence_policy.max_divergent_fields increased "
                f"{base_pol['max_divergent_fields']} -> {cur_pol['max_divergent_fields']}"
            )
    else:
        errors.append(f"{rel}: missing divergence_policy.max_divergent_fields")

    base_milestones = set(base_pol.get("allowed_expiration_milestones") or [])
    cur_milestones = set(cur_pol.get("allowed_expiration_milestones") or [])
    added_milestones = sorted(cur_milestones - base_milestones)
    if added_milestones:
        errors.append(f"{rel}: cannot add allowed_expiration_milestones {added_milestones}")

    base_sum = base_doc.get("summary", {})
    cur_sum = cur_doc.get("summary", {})
    if _is_number(base_sum.get("divergent_fields")) and _is_number(cur_sum.get("divergent_fields")):
        if cur_sum["divergent_fields"] > base_sum["divergent_fields"]:
            errors.append(
                f"{rel}: summary.divergent_fields increased "
                f"{base_sum['divergent_fields']} -> {cur_sum['divergent_fields']}"
            )

    base_fields = {f["field_id"]: f for f in base_doc.get("fields", []) if "field_id" in f}
    for field in cur_doc.get("fields", []):
        fid = field.get("field_id", "<unknown>")
        cur_div = field.get("divergence") or {}
        cur_has = bool(cur_div.get("has_divergence"))
        cur_cats = set(cur_div.get("categories") or [])
        if fid not in base_fields:
            if cur_has or cur_cats:
                errors.append(f"{rel}: newly added field {fid!r} must not declare divergence")
            continue
        base_div = base_fields[fid].get("divergence") or {}
        base_has = bool(base_div.get("has_divergence"))
        base_cats = set(base_div.get("categories") or [])
        if not base_has and cur_has:
            errors.append(f"{rel}: field {fid!r} transitioned has_divergence false -> true")
        added_cats = sorted(cur_cats - base_cats)
        if added_cats:
            errors.append(f"{rel}: field {fid!r} added divergence categories {added_cats}")

    return errors


def _parse_runner_cap(rel: str, pattern: re.Pattern[str], raw_source: str, *, label: str) -> int:
    clean = _strip_c_comments(raw_source)
    matches = list(pattern.finditer(clean))
    if len(matches) != 1:
        raise ValueError(f"{rel}: missing or ambiguous ratchet ceiling declaration ({label})")
    match = matches[0]
    tail = clean[match.end() :].lstrip()
    if tail and tail[0] in "+-*/%&|^":
        raise ValueError(f"{rel}: ratchet ceiling expression uses trailing operator ({label})")
    return int(match.group(1))


def _check_runner_cap(rel: str, pattern: re.Pattern[str], base_src: str, cur_src: str) -> list[str]:
    try:
        base_cap = _parse_runner_cap(rel, pattern, base_src, label="base")
        cur_cap = _parse_runner_cap(rel, pattern, cur_src, label="current")
    except ValueError as exc:
        return [str(exc)]
    if cur_cap > base_cap:
        return [f"{rel}: divergence ceiling increased {base_cap} -> {cur_cap}"]
    return []


def _check_python_ledgers(rel: str, base_src: str, cur_src: str) -> list[str]:
    errors: list[str] = []
    try:
        if rel == "scripts/ci/test_reset_scenarios.py":
            base_c = _extract_module_constant(base_src, "KNOWN_FIELD_CEILINGS", rel)
            cur_c = _extract_module_constant(cur_src, "KNOWN_FIELD_CEILINGS", rel)
            errors.extend(_check_numeric_map_monotonic(rel, "KNOWN_FIELD_CEILINGS", base_c, cur_c))
        elif rel == "scripts/ci/test_edit_records.py":
            base_c = _extract_module_constant(base_src, "KNOWN_DIVERGENCE_CEILINGS", rel)
            cur_c = _extract_module_constant(cur_src, "KNOWN_DIVERGENCE_CEILINGS", rel)
            errors.extend(_check_numeric_map_monotonic(rel, "KNOWN_DIVERGENCE_CEILINGS", base_c, cur_c))
        elif rel == "lutools/tools/verify_arch_dag_map.py":
            base_e = _extract_module_constant(base_src, "TRANSITIONAL_BASELINE_EXCEPTIONS", rel)
            cur_e = _extract_module_constant(cur_src, "TRANSITIONAL_BASELINE_EXCEPTIONS", rel)
            added = sorted(set(cur_e) - set(base_e))
            if added:
                errors.append(f"{rel} [TRANSITIONAL_BASELINE_EXCEPTIONS]: cannot add new DAG edges {added}")
        elif rel == "scripts/ci/test_single_param_channel.py":
            base_e = set(_extract_module_constant(base_src, "KNOWN_EXCEPTIONS", rel))
            cur_e = set(_extract_module_constant(cur_src, "KNOWN_EXCEPTIONS", rel))
            added = sorted(cur_e - base_e)
            if added:
                errors.append(f"{rel} [KNOWN_EXCEPTIONS]: cannot add new exemptions {added}")
        elif rel == "scripts/ci/check_ctest_inventory.py":
            try:
                base_t = _extract_module_constant(base_src, "TIMEOUT_CEILINGS", rel)
            except ValueError as exc:
                if str(exc) != f"{rel}: missing constant TIMEOUT_CEILINGS":
                    raise
                base_t = {}
            cur_t = _extract_module_constant(cur_src, "TIMEOUT_CEILINGS", rel)
            errors.extend(_check_timeout_ceilings_monotonic(rel, "TIMEOUT_CEILINGS", base_t, cur_t))
            base_n = _extract_module_constant(base_src, "NON_CTEST_OR_HELPER_SOURCES", rel)
            cur_n = _extract_module_constant(cur_src, "NON_CTEST_OR_HELPER_SOURCES", rel)
            added_n = sorted(set(cur_n) - set(base_n))
            if added_n:
                errors.append(f"{rel} [NON_CTEST_OR_HELPER_SOURCES]: cannot add new exemptions {added_n}")
        elif rel == "scripts/ci/test_adjustment_fields_spec.py":
            base_m = set(_extract_module_constant(base_src, "LOCKED_ALLOWED_EXPIRATION_MILESTONES", rel))
            cur_m = set(_extract_module_constant(cur_src, "LOCKED_ALLOWED_EXPIRATION_MILESTONES", rel))
            added_m = sorted(cur_m - base_m)
            if added_m:
                errors.append(f"{rel} [LOCKED_ALLOWED_EXPIRATION_MILESTONES]: cannot add milestones {added_m}")
            base_ex = _extract_module_constant(base_src, "LOCKED_EXEMPTED_DIVERGENT_FIELDS", rel)
            cur_ex = _extract_module_constant(cur_src, "LOCKED_EXEMPTED_DIVERGENT_FIELDS", rel)
            added_keys = sorted(set(cur_ex) - set(base_ex))
            if added_keys:
                errors.append(f"{rel} [LOCKED_EXEMPTED_DIVERGENT_FIELDS]: cannot add milestone keys {added_keys}")
            for milestone in sorted(set(cur_ex) & set(base_ex)):
                added_fields = sorted(set(cur_ex[milestone]) - set(base_ex[milestone]))
                if added_fields:
                    errors.append(
                        f"{rel} [LOCKED_EXEMPTED_DIVERGENT_FIELDS.{milestone}]: cannot add divergent fields {added_fields}"
                    )
        elif rel == "scripts/ci/test_analog_open_source.py":
            base_txt = set(_extract_module_constant(base_src, "EXEMPT_TEXT_PATHS", rel))
            cur_txt = set(_extract_module_constant(cur_src, "EXEMPT_TEXT_PATHS", rel))
            added_txt = sorted(cur_txt - base_txt)
            if added_txt:
                errors.append(f"{rel} [EXEMPT_TEXT_PATHS]: cannot add exempt paths {added_txt}")
            base_env = _extract_module_constant(base_src, "EXEMPT_LEGACY_ENV_PATHS", rel)
            cur_env = _extract_module_constant(cur_src, "EXEMPT_LEGACY_ENV_PATHS", rel)
            added_paths = sorted(set(cur_env) - set(base_env))
            if added_paths:
                errors.append(f"{rel} [EXEMPT_LEGACY_ENV_PATHS]: cannot add exempt paths {added_paths}")
            for p in sorted(set(cur_env) & set(base_env)):
                added_tokens = sorted(set(cur_env[p]) - set(base_env[p]))
                if added_tokens:
                    errors.append(f"{rel} [EXEMPT_LEGACY_ENV_PATHS.{p}]: cannot add tokens {added_tokens}")
        elif rel == "scripts/ci/test_d3d11_vram_allocator.py":
            base_nr = _extract_module_constant(base_src, "NOT_YET_ROUTED", rel)
            cur_nr = _extract_module_constant(cur_src, "NOT_YET_ROUTED", rel)
            added_nr = sorted(set(cur_nr) - set(base_nr))
            if added_nr:
                errors.append(f"{rel} [NOT_YET_ROUTED]: cannot add unrouted files {added_nr}")
    except ValueError as exc:
        errors.append(str(exc))
    return errors


def _tokenize_addopts(addopts) -> list[str]:
    if isinstance(addopts, str):
        return shlex.split(addopts)
    if isinstance(addopts, list):
        tokens: list[str] = []
        for item in addopts:
            if isinstance(item, str):
                tokens.extend(shlex.split(item) if " " in item.strip() else [item])
        return tokens
    return []


def _extract_pytest_skips(ini_opts: dict) -> set[tuple[str, str]]:
    tokens = _tokenize_addopts(ini_opts.get("addopts", []))
    skips: set[tuple[str, str]] = set()
    i = 0
    while i < len(tokens):
        tok = tokens[i]
        matched = False
        for flag in ("--ignore", "--ignore-glob", "--deselect", "-k"):
            if tok.startswith(f"{flag}="):
                skips.add((flag, tok.split("=", 1)[1]))
                matched = True
                break
            if tok == flag and i + 1 < len(tokens):
                skips.add((flag, tokens[i + 1]))
                i += 1
                matched = True
                break
        if not matched and tok.startswith("-k") and len(tok) > 2:
            skips.add(("-k", tok[2:]))
        i += 1
    return skips


def _check_pyproject_toml(base_text: str, cur_text: str) -> list[str]:
    errors: list[str] = []
    base_ini = tomllib.loads(base_text).get("tool", {}).get("pytest", {}).get("ini_options", {})
    cur_ini = tomllib.loads(cur_text).get("tool", {}).get("pytest", {}).get("ini_options", {})

    added_skips = sorted(_extract_pytest_skips(cur_ini) - _extract_pytest_skips(base_ini))
    if added_skips:
        errors.append(f"{PYPROJECT_TOML}: cannot add pytest --ignore / skip / filter options {added_skips}")

    base_norec = {str(x) for x in (base_ini.get("norecursedirs") or [])}
    cur_norec = {str(x) for x in (cur_ini.get("norecursedirs") or [])}
    added_norec = sorted(cur_norec - base_norec)
    if added_norec:
        errors.append(f"{PYPROJECT_TOML}: cannot add norecursedirs entries {added_norec}")

    base_testpaths = {str(x) for x in (base_ini.get("testpaths") or [])}
    cur_testpaths = {str(x) for x in (cur_ini.get("testpaths") or [])}
    removed_testpaths = sorted(base_testpaths - cur_testpaths)
    if removed_testpaths:
        errors.append(f"{PYPROJECT_TOML}: cannot remove testpaths entries {removed_testpaths}")

    return errors


def check_monotonicity(repo_root: Path, base_rev: str | None) -> list[str]:
    """Compare guarded ratchets/ceilings/exemptions between `base_rev` and working tree."""
    effective_base = base_rev
    if effective_base is None:
        if _git_rev_parse(repo_root, "HEAD") is not None and _has_uncommitted_changes(repo_root):
            effective_base = "HEAD"
        else:
            return []

    if _git_rev_parse(repo_root, effective_base) is None:
        return [f"Resolved contract diff base {effective_base!r} does not exist in git history"]

    changed = set(changed_paths(repo_root, effective_base))
    if not changed:
        return []

    guarded_files = [
        *RATCHET_JSON_FILES,
        ADJUSTMENT_FIELDS_SPEC,
        *RESET_RUNNERS,
        *EDIT_RECORD_RUNNERS,
        *PYTHON_LEDGER_FILES,
        PYPROJECT_TOML,
    ]
    changed_guarded = [rel for rel in guarded_files if rel in changed]
    if not changed_guarded:
        return []

    base_texts = _read_base_texts(repo_root, effective_base, changed_guarded)
    renames = _renamed_paths(repo_root, effective_base) if any(rel in changed_guarded for rel in RATCHET_JSON_FILES) else {}
    errors: list[str] = []

    def load_pair(rel: str) -> tuple[str | None, str | None]:
        base_text = base_texts.get(rel)
        if base_text is None:
            return None, None
        cur_path = repo_root / rel
        if not cur_path.is_file():
            errors.append(f"{rel}: guarded contract/ratchet file was deleted")
            return base_text, None
        return base_text, cur_path.read_text(encoding="utf-8", errors="replace")

    for rel in RATCHET_JSON_FILES:
        base_text, cur_text = load_pair(rel)
        if base_text is not None and cur_text is not None:
            errors.extend(_check_ratchet_json(rel, json.loads(base_text), json.loads(cur_text), renames=renames))

    base_spec, cur_spec = load_pair(ADJUSTMENT_FIELDS_SPEC)
    if base_spec is not None and cur_spec is not None:
        errors.extend(_check_adjustment_fields_spec(json.loads(base_spec), json.loads(cur_spec)))

    for rel, pattern in {**RESET_RUNNERS, **EDIT_RECORD_RUNNERS}.items():
        base_text, cur_text = load_pair(rel)
        if base_text is not None and cur_text is not None:
            errors.extend(_check_runner_cap(rel, pattern, base_text, cur_text))

    for rel in PYTHON_LEDGER_FILES:
        base_text, cur_text = load_pair(rel)
        if base_text is not None and cur_text is not None:
            errors.extend(_check_python_ledgers(rel, base_text, cur_text))

    base_toml, cur_toml = load_pair(PYPROJECT_TOML)
    if base_toml is not None and cur_toml is not None:
        errors.extend(_check_pyproject_toml(base_toml, cur_toml))

    return errors


def verify_repository_monotonicity(repo_root: Path, env: dict[str, str] | None = None) -> list[str]:
    """Fail-closed CI entry point enforcing R-GOV-1."""
    environ = os.environ if env is None else env
    base_rev = resolve_diff_base(repo_root, env=environ)
    if (
        environ.get("GITHUB_ACTIONS") == "true"
        and environ.get("GITHUB_EVENT_NAME") in {"pull_request", "push"}
        and base_rev is None
    ):
        raise AssertionError(
            "R-GOV-1 fail-closed: unable to resolve git diff base in Hosted CI "
            "(ensure actions/checkout uses fetch-depth >= 2)"
        )
    return check_monotonicity(repo_root, base_rev)


def _git_commit_all(repo: Path, message: str) -> str:
    subprocess.run(["git", "add", "-A"], cwd=repo, check=True)
    subprocess.run(
        [
            "git",
            "-c",
            "user.email=monotonicity@example.com",
            "-c",
            "user.name=Monotonicity Test",
            "commit",
            "-q",
            "-m",
            message,
        ],
        cwd=repo,
        check=True,
    )
    return _git_rev_parse(repo, "HEAD") or ""


def _git_commit_tracked(repo: Path, message: str) -> str:
    subprocess.run(
        [
            "git",
            "-c",
            "user.email=monotonicity@example.com",
            "-c",
            "user.name=Monotonicity Test",
            "commit",
            "-a",
            "-q",
            "-m",
            message,
        ],
        cwd=repo,
        check=True,
    )
    return _git_rev_parse(repo, "HEAD") or ""


def _synthetic_base_files() -> dict[str, str]:
    return {
        "scripts/ci/source-size-ratchet.json": json.dumps(
            {
                "schema_version": 1,
                "max_file_lines": 800,
                "max_function_lines": 150,
                "shrink_step_file_lines": 100,
                "shrink_step_function_lines": 50,
                "oversized_files": {"lutools/src/backends/gpu/metal/metal_photo.mm": 1200},
                "oversized_functions": {"lutools/src/backends/gpu/metal/metal_photo.mm": {"render": 400}},
            },
            indent=2,
        ),
        "scripts/ci/directory-topology-ratchet.json": json.dumps(
            {
                "schema_version": 1,
                "max_direct_files_per_dir": 40,
                "shrink_step_dir_files": 10,
                "oversized_directories": {"lutools/src/core": 200},
                "shrinking_root_files": {"Shared": ["Stray.swift"], "RawLabMac": [], "RawLabWindows": []},
            },
            indent=2,
        ),
        "scripts/ci/architecture-boundaries-ratchet.json": json.dumps(
            {
                "schema_version": 1,
                "legacy_experiments_refs": {"Shared/RawLabKit/MasterRecipe.swift": 1},
                "legacy_pixel_loops": {"Shared/RawLabKit/HDRDisplay.swift": 1},
                "legacy_color_matrices": {"Shared/Native/HDRCanvas.swift": 3},
            },
            indent=2,
        ),
        "Shared/specs/adjustment-fields-v1.json": json.dumps(
            {
                "divergence_policy": {
                    "max_divergent_fields": 10,
                    "monotonic_non_increasing": True,
                    "allowed_expiration_milestones": ["v0.13", "platform_step_policy"],
                },
                "summary": {"divergent_fields": 1},
                "fields": [
                    {"field_id": "looks.reference", "divergence": {"has_divergence": False, "categories": []}},
                    {"field_id": "light.exposure", "divergence": {"has_divergence": True, "categories": ["step"]}},
                ],
            },
            indent=2,
        ),
        "RawLabMac/tests/ResetScenarioTests.swift": "    static let maxKnownFieldDivergences = 2\n",
        "RawLabMac/tests/EditRecordFixtureTests.swift": "private let maxKnownEditRecordDivergences = 1\n",
        "scripts/ci/test_reset_scenarios.py": 'KNOWN_FIELD_CEILINGS = {"macos": 2, "ios": 0}\n',
        "scripts/ci/test_edit_records.py": 'KNOWN_DIVERGENCE_CEILINGS = {"macos": 0, "android": 9}\n',
        "lutools/tools/verify_arch_dag_map.py": (
            'TRANSITIONAL_BASELINE_EXCEPTIONS = {("platform/a.cpp", "core/b.h"): "legacy"}\n'
        ),
        "scripts/ci/test_single_param_channel.py": 'KNOWN_EXCEPTIONS = frozenset({("a.swift", "old_fn")})\n',
        "scripts/ci/check_ctest_inventory.py": (
            'TIMEOUT_CEILINGS = {"d3d11_shader": 120.0}\n'
            'NON_CTEST_OR_HELPER_SOURCES = {"probe.cpp": "manual"}\n'
        ),
        "scripts/ci/test_adjustment_fields_spec.py": (
            'LOCKED_ALLOWED_EXPIRATION_MILESTONES = ("v0.13", "platform_step_policy")\n'
            'LOCKED_EXEMPTED_DIVERGENT_FIELDS = {"v0.13": frozenset(), "platform_step_policy": frozenset({"light.exposure"})}\n'
        ),
        "scripts/ci/test_analog_open_source.py": (
            'EXEMPT_TEXT_PATHS = {"scripts/ci/test_analog_open_source.py"}\n'
            'EXEMPT_LEGACY_ENV_PATHS = {"RawLabMac/tests/probe.sh": {"RAWLAB_LEGACY_PROBE_FLAG"}}\n'
        ),
        "scripts/ci/test_d3d11_vram_allocator.py": 'NOT_YET_ROUTED = {}\n',
        "pyproject.toml": (
            '[tool.pytest.ini_options]\n'
            'testpaths = ["scripts/ci", "tests"]\n'
            'addopts = ["--ignore=lutools/tests/test_agent_commands.py"]\n'
            'norecursedirs = [".git", ".cache"]\n'
        ),
        "README.md": "# Synthetic repo\n",
    }


class ContractMonotonicityTests(unittest.TestCase):
    def test_repository_contracts_are_monotonic(self) -> None:
        errors = verify_repository_monotonicity(ROOT)
        self.assertEqual(errors, [], "\n".join(errors))

    def test_high_risk_paths_ssot_surface(self) -> None:
        touched = high_risk_touched(
            [
                "./lutools/include/sony2fuji/ffi/sony2fuji_c.h",
                "Shared/specs/adjustment-fields-v1.json",
                "Shared/fixtures/reset-scenarios-v1.json",
                "Shared/version.json",
                "lutools/tools/verify_arch_dag_map.py",
                "lutools/docs/edit-json-v20.schema.json",
                "scripts/ci/test_contract_monotonicity.py",
                "lutools/src/backends/gpu/d3d11/d3d11_photo_shader.h",
                "lutools/src/analog/gpu/d3d11_analog_shaders.h",
                "lutools/src/backends/gpu/d3d11/nested/my_shader.h",
                "lutools/src/backends/gpu/d3d11/d3d11_photo.cpp",
                "README.md",
            ]
        )
        self.assertEqual(
            touched,
            [
                "Shared/fixtures/reset-scenarios-v1.json",
                "Shared/specs/adjustment-fields-v1.json",
                "Shared/version.json",
                "lutools/docs/edit-json-v20.schema.json",
                "lutools/include/sony2fuji/ffi/sony2fuji_c.h",
                "lutools/src/analog/gpu/d3d11_analog_shaders.h",
                "lutools/src/backends/gpu/d3d11/d3d11_photo_shader.h",
                "lutools/tools/verify_arch_dag_map.py",
                "scripts/ci/test_contract_monotonicity.py",
            ],
        )

    def test_ast_constant_extractor_blocks_reassignment_and_mutation(self) -> None:
        bad_snippets = [
            ("TIMEOUT_CEILINGS = {'a': 1}\nTIMEOUT_CEILINGS = {'a': 999}\n", "assigned exactly once"),
            ("TIMEOUT_CEILINGS = {'a': 1}\nTIMEOUT_CEILINGS['b'] = 999\n", "subscript mutation"),
            ("TIMEOUT_CEILINGS = {'a': 1}\nTIMEOUT_CEILINGS.update({'b': 999})\n", "mutating call"),
            ("TIMEOUT_CEILINGS = {'a': 1}\ndef f():\n    TIMEOUT_CEILINGS.setdefault('b', 999)\n", "mutating call"),
            ("TIMEOUT_CEILINGS = {'a': 1}\nif True:\n    TIMEOUT_CEILINGS = {'a': 9}\n", "reassignment"),
        ]
        for snippet, expected in bad_snippets:
            with self.subTest(expected=expected):
                with self.assertRaisesRegex(ValueError, expected):
                    _extract_module_constant(snippet, "TIMEOUT_CEILINGS", "scripts/ci/check_ctest_inventory.py")

        self.assertEqual(
            _check_python_ledgers(
                "scripts/ci/check_ctest_inventory.py",
                'TIMEOUT_CEILINGS = {"a": 1}\nNON_CTEST_OR_HELPER_SOURCES = {}\n',
                'TIMEOUT_CEILINGS = {"a": 1}\nTIMEOUT_CEILINGS["b"] = 999\nNON_CTEST_OR_HELPER_SOURCES = {}\n',
            ),
            ["scripts/ci/check_ctest_inventory.py: forbidden subscript mutation of TIMEOUT_CEILINGS"],
        )
        self.assertEqual(
            _check_python_ledgers(
                "scripts/ci/check_ctest_inventory.py",
                "NON_CTEST_OR_HELPER_SOURCES = {}\n",
                'TIMEOUT_CEILINGS = {"d3d11_shader": 120.0}\nNON_CTEST_OR_HELPER_SOURCES = {}\n',
            ),
            [],
        )
        self.assertEqual(
            _check_python_ledgers(
                "scripts/ci/check_ctest_inventory.py",
                'TIMEOUT_CEILINGS = {"d3d11_shader": 120.0}\nNON_CTEST_OR_HELPER_SOURCES = {}\n',
                'TIMEOUT_CEILINGS = {"d3d11_shader": 120.0, "gles_shader": 300.0}\nNON_CTEST_OR_HELPER_SOURCES = {}\n',
            ),
            [],
        )
        self.assertTrue(
            any(
                "1500" in err
                for err in _check_python_ledgers(
                    "scripts/ci/check_ctest_inventory.py",
                    'TIMEOUT_CEILINGS = {"d3d11_shader": 120.0}\nNON_CTEST_OR_HELPER_SOURCES = {}\n',
                    'TIMEOUT_CEILINGS = {"d3d11_shader": 120.0, "gles_shader": 1501.0}\nNON_CTEST_OR_HELPER_SOURCES = {}\n',
                )
            )
        )
        self.assertTrue(
            any(
                "1500" in err
                for err in _check_python_ledgers(
                    "scripts/ci/check_ctest_inventory.py",
                    'TIMEOUT_CEILINGS = {"d3d11_shader": 120.0}\nNON_CTEST_OR_HELPER_SOURCES = {}\n',
                    'TIMEOUT_CEILINGS = {"d3d11_shader": 120.0, "gles_shader": 0}\nNON_CTEST_OR_HELPER_SOURCES = {}\n',
                )
            )
        )
        self.assertTrue(
            any(
                "cannot remove" in err
                for err in _check_python_ledgers(
                    "scripts/ci/check_ctest_inventory.py",
                    'TIMEOUT_CEILINGS = {"d3d11_shader": 120.0}\nNON_CTEST_OR_HELPER_SOURCES = {}\n',
                    "TIMEOUT_CEILINGS = {}\nNON_CTEST_OR_HELPER_SOURCES = {}\n",
                )
            )
        )
        self.assertTrue(
            any(
                "watermark increased" in err
                for err in _check_python_ledgers(
                    "scripts/ci/check_ctest_inventory.py",
                    'TIMEOUT_CEILINGS = {"d3d11_shader": 120.0}\nNON_CTEST_OR_HELPER_SOURCES = {}\n',
                    'TIMEOUT_CEILINGS = {"d3d11_shader": 121.0}\nNON_CTEST_OR_HELPER_SOURCES = {}\n',
                )
            )
        )
        self.assertTrue(
            any(
                "missing constant" in err
                for err in _check_python_ledgers(
                    "scripts/ci/check_ctest_inventory.py",
                    'TIMEOUT_CEILINGS = {"d3d11_shader": 120.0}\nNON_CTEST_OR_HELPER_SOURCES = {}\n',
                    "NON_CTEST_OR_HELPER_SOURCES = {}\n",
                )
            )
        )

    def test_pyproject_and_runner_cap_hardening(self) -> None:
        base_toml = (
            '[tool.pytest.ini_options]\n'
            'testpaths = ["scripts/ci", "tests"]\n'
            'addopts = ["--ignore=a.py"]\n'
            'norecursedirs = [".git"]\n'
        )
        for bad_toml, expected in (
            ('[tool.pytest.ini_options]\ntestpaths = ["scripts/ci", "tests"]\naddopts = "--ignore=a.py --ignore b.py"\nnorecursedirs = [".git"]\n', "--ignore"),
            ('[tool.pytest.ini_options]\ntestpaths = ["scripts/ci", "tests"]\naddopts = ["--ignore=a.py", "--ignore-glob=*_slow.py"]\nnorecursedirs = [".git"]\n', "--ignore-glob"),
            ('[tool.pytest.ini_options]\ntestpaths = ["scripts/ci", "tests"]\naddopts = ["--ignore=a.py", "-k", "not slow"]\nnorecursedirs = [".git"]\n', "-k"),
            ('[tool.pytest.ini_options]\ntestpaths = ["scripts/ci", "tests"]\naddopts = ["--ignore=a.py", "--deselect=scripts/ci/test_x.py::test_y"]\nnorecursedirs = [".git"]\n', "--deselect"),
            ('[tool.pytest.ini_options]\ntestpaths = ["scripts/ci", "tests"]\naddopts = ["--ignore=a.py"]\nnorecursedirs = [".git", "scripts/ci"]\n', "norecursedirs"),
            ('[tool.pytest.ini_options]\ntestpaths = ["scripts/ci"]\naddopts = ["--ignore=a.py"]\nnorecursedirs = [".git"]\n', "testpaths"),
        ):
            with self.subTest(expected=expected):
                errs = _check_pyproject_toml(base_toml, bad_toml)
                self.assertTrue(any(expected in e for e in errs), errs)

        pat = RESET_RUNNERS["RawLabWindows/tests/editing/ResetScenarioChecks.cs"]
        self.assertEqual(
            _check_runner_cap(
                "RawLabWindows/tests/editing/ResetScenarioChecks.cs",
                pat,
                "private const int MaxKnownFieldDivergences = 0;\n",
                "private const int MaxKnownFieldDivergences = 0; // comment\n",
            ),
            [],
        )
        for bad_src in (
            "private const int MaxKnownFieldDivergences = 0 + 5;\n",
            "private const int MaxKnownFieldDivergences = 0\n + 5;\n",
            "// removed declaration\n",
        ):
            with self.subTest(bad_src=bad_src):
                errs = _check_runner_cap(
                    "RawLabWindows/tests/editing/ResetScenarioChecks.cs",
                    pat,
                    "private const int MaxKnownFieldDivergences = 0;\n",
                    bad_src,
                )
                self.assertTrue(errs, f"Expected failure for {bad_src!r}")
        self.assertTrue(
            _check_runner_cap(
                "RawLabWindows/tests/editing/ResetScenarioChecks.cs",
                pat,
                "// no constant in base\n",
                "private const int MaxKnownFieldDivergences = 0;\n",
            )
        )

    def test_synthetic_git_repo_lifecycle_and_all_monotonicity_guards(self) -> None:
        with tempfile.TemporaryDirectory(prefix="rawlab-rgov1-synth-") as tmp:
            repo = Path(tmp)
            subprocess.run(["git", "init", "-q", "-b", "development"], cwd=repo, check=True)
            for rel, content in _synthetic_base_files().items():
                target = repo / rel
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_text(content, encoding="utf-8")
            base_sha = _git_commit_all(repo, "base")

            self.assertIsNone(resolve_diff_base(repo, env={}))
            with self.assertRaisesRegex(AssertionError, r"R-GOV-1 fail-closed"):
                verify_repository_monotonicity(
                    repo,
                    env={"GITHUB_ACTIONS": "true", "GITHUB_EVENT_NAME": "pull_request"},
                )

            subprocess.run(["git", "update-ref", "refs/remotes/origin/development", base_sha], cwd=repo, check=True)
            subprocess.run(["git", "checkout", "-q", "-b", "feature/test"], cwd=repo, check=True)
            ratchet = repo / "scripts/ci/source-size-ratchet.json"
            orig_ratchet = ratchet.read_text(encoding="utf-8")
            self.assertEqual(check_monotonicity(repo, resolve_diff_base(repo, env={})), [])
            ratchet.write_text(
                json.dumps({**json.loads(orig_ratchet), "max_file_lines": 801}, indent=2),
                encoding="utf-8",
            )
            local_base = resolve_diff_base(repo, env={})
            self.assertEqual(local_base, base_sha)
            self.assertTrue(any("max_file_lines" in err for err in check_monotonicity(repo, local_base)))
            ratchet.write_text(orig_ratchet, encoding="utf-8")

            data = json.loads(orig_ratchet)
            data["oversized_files"]["lutools/src/backends/gpu/metal/metal_photo.mm"] = 1100
            data["oversized_functions"]["lutools/src/backends/gpu/metal/metal_photo.mm"]["render"] = 350
            ratchet.write_text(json.dumps(data, indent=2), encoding="utf-8")
            topo = repo / "scripts/ci/directory-topology-ratchet.json"
            topo_data = json.loads(topo.read_text(encoding="utf-8"))
            topo_data["shrinking_root_files"]["Shared"] = []
            topo.write_text(json.dumps(topo_data, indent=2), encoding="utf-8")
            before_sha = _git_commit_tracked(repo, "lower watermarks")
            base = resolve_diff_base(repo, env={})
            self.assertEqual(base, base_sha)
            self.assertEqual(check_monotonicity(repo, base), [])
            self.assertIn("scripts/ci/source-size-ratchet.json", high_risk_changes(repo, base))

            mutations: list[tuple[str, str, str]] = [
                (
                    "scripts/ci/source-size-ratchet.json",
                    json.dumps(
                        {
                            **data,
                            "max_file_lines": 801,
                            "oversized_files": {
                                "lutools/src/backends/gpu/metal/metal_photo.mm": 1201,
                                "Shared/New.swift": 900,
                            },
                        },
                        indent=2,
                    ),
                    "watermark increased",
                ),
                (
                    "scripts/ci/directory-topology-ratchet.json",
                    json.dumps(
                        {
                            **topo_data,
                            "oversized_directories": {"lutools/src/core": 201},
                            "shrinking_root_files": {
                                "Shared": ["NewStray.swift"],
                                "RawLabMac": [],
                                "RawLabWindows": [],
                            },
                        },
                        indent=2,
                    ),
                    "cannot add new stray root files",
                ),
                (
                    "scripts/ci/architecture-boundaries-ratchet.json",
                    json.dumps(
                        {
                            "schema_version": 1,
                            "legacy_experiments_refs": {"Shared/RawLabKit/MasterRecipe.swift": 2},
                            "legacy_pixel_loops": {"Shared/RawLabKit/HDRDisplay.swift": 1},
                            "legacy_color_matrices": {"Shared/Native/HDRCanvas.swift": 3},
                        },
                        indent=2,
                    ),
                    "watermark increased",
                ),
                (
                    "Shared/specs/adjustment-fields-v1.json",
                    json.dumps(
                        {
                            "divergence_policy": {
                                "max_divergent_fields": 11,
                                "monotonic_non_increasing": False,
                                "allowed_expiration_milestones": ["v0.13", "platform_step_policy", "v0.99"],
                            },
                            "summary": {"divergent_fields": 2},
                            "fields": [
                                {"field_id": "looks.reference", "divergence": {"has_divergence": True, "categories": ["missing"]}},
                                {"field_id": "light.exposure", "divergence": {"has_divergence": True, "categories": ["step"]}},
                            ],
                        },
                        indent=2,
                    ),
                    "has_divergence false -> true",
                ),
                (
                    "RawLabMac/tests/ResetScenarioTests.swift",
                    "    static let maxKnownFieldDivergences = 3\n",
                    "divergence ceiling increased",
                ),
                (
                    "RawLabMac/tests/EditRecordFixtureTests.swift",
                    "private let maxKnownEditRecordDivergences = 2\n",
                    "divergence ceiling increased",
                ),
                (
                    "scripts/ci/test_reset_scenarios.py",
                    'KNOWN_FIELD_CEILINGS = {"macos": 3, "ios": 0}\n',
                    "KNOWN_FIELD_CEILINGS",
                ),
                (
                    "scripts/ci/test_edit_records.py",
                    'KNOWN_DIVERGENCE_CEILINGS = {"macos": 1, "android": 9}\n',
                    "KNOWN_DIVERGENCE_CEILINGS",
                ),
                (
                    "lutools/tools/verify_arch_dag_map.py",
                    'TRANSITIONAL_BASELINE_EXCEPTIONS = {("platform/a.cpp", "core/b.h"): "legacy", ("platform/x.cpp", "core/y.h"): "new"}\n',
                    "TRANSITIONAL_BASELINE_EXCEPTIONS",
                ),
                (
                    "scripts/ci/test_single_param_channel.py",
                    'KNOWN_EXCEPTIONS = frozenset({("a.swift", "old_fn"), ("b.swift", "new_fn")})\n',
                    "KNOWN_EXCEPTIONS",
                ),
                (
                    "scripts/ci/check_ctest_inventory.py",
                    'TIMEOUT_CEILINGS = {"d3d11_shader": 121.0}\nNON_CTEST_OR_HELPER_SOURCES = {"probe.cpp": "manual", "extra.cpp": "skip"}\n',
                    "NON_CTEST_OR_HELPER_SOURCES",
                ),
                (
                    "scripts/ci/test_adjustment_fields_spec.py",
                    'LOCKED_ALLOWED_EXPIRATION_MILESTONES = ("v0.13", "platform_step_policy")\n'
                    'LOCKED_EXEMPTED_DIVERGENT_FIELDS = {"v0.13": frozenset(), "platform_step_policy": frozenset({"light.exposure", "light.contrast"})}\n',
                    "LOCKED_EXEMPTED_DIVERGENT_FIELDS",
                ),
                (
                    "scripts/ci/test_analog_open_source.py",
                    'EXEMPT_TEXT_PATHS = {"scripts/ci/test_analog_open_source.py", "extra.py"}\n'
                    'EXEMPT_LEGACY_ENV_PATHS = {"RawLabMac/tests/probe.sh": {"RAWLAB_LEGACY_PROBE_FLAG"}, "RawLabMac/tests/new_probe.sh": {"RAWLAB_NEW_FLAG"}}\n',
                    "EXEMPT_TEXT_PATHS",
                ),
                (
                    "scripts/ci/test_d3d11_vram_allocator.py",
                    'NOT_YET_ROUTED = {"lutools/src/backends/gpu/d3d11/new.cpp": "todo"}\n',
                    "NOT_YET_ROUTED",
                ),
                (
                    "pyproject.toml",
                    '[tool.pytest.ini_options]\ntestpaths = ["scripts/ci", "tests"]\naddopts = ["--ignore=lutools/tests/test_agent_commands.py", "--ignore=lutools/tests/new.py"]\nnorecursedirs = [".git", ".cache"]\n',
                    "--ignore",
                ),
            ]

            for rel, mutated_content, _ in mutations:
                (repo / rel).write_text(mutated_content, encoding="utf-8")

            uncommitted_errs = check_monotonicity(repo, base)
            for rel, _, expected_substr in mutations:
                with self.subTest(phase="uncommitted", rel=rel, expected=expected_substr):
                    self.assertTrue(
                        any(rel in err and expected_substr in err for err in uncommitted_errs),
                        f"Expected {rel} + {expected_substr!r} in {uncommitted_errs}",
                    )
            self.assertTrue(any("max_file_lines" in err for err in uncommitted_errs))
            self.assertTrue(any("cannot add new baselined keys" in err for err in uncommitted_errs))
            self.assertTrue(any("TIMEOUT_CEILINGS" in err for err in uncommitted_errs))

            _git_commit_tracked(repo, "mutate all guarded contracts")
            committed_errs = check_monotonicity(repo, base)
            for rel, _, expected_substr in mutations:
                with self.subTest(phase="committed", rel=rel, expected=expected_substr):
                    self.assertTrue(
                        any(rel in err and expected_substr in err for err in committed_errs),
                        f"Expected {rel} + {expected_substr!r} in {committed_errs}",
                    )

            subprocess.run(["git", "reset", "-q", "--hard", before_sha], cwd=repo, check=True)
            ratchet.unlink()
            delete_errs = check_monotonicity(repo, base)
            self.assertTrue(any("was deleted" in err for err in delete_errs), delete_errs)
            no_ratchet_base = _git_commit_tracked(repo, "without ratchet")
            ratchet.write_text(orig_ratchet, encoding="utf-8")
            self.assertEqual(check_monotonicity(repo, no_ratchet_base), [])

    def test_rename_aware_ratchet_tracking_is_fail_closed(self) -> None:
        with tempfile.TemporaryDirectory(prefix="rawlab-rgov1-rename-") as tmp:
            repo = Path(tmp)
            subprocess.run(["git", "init", "-q"], cwd=repo, check=True)
            files = _synthetic_base_files()
            src_body = "".join(f"int f_line_{i}(int x) {{ return x + {i}; }}\n" for i in range(40))
            arch_body = "".join(f"let matrix_row_{i} = [{i}, {i + 1}, {i + 2}]\n" for i in range(30))
            loop_body = "".join(f"let loop_step_{i} = {i} * 2\n" for i in range(30))
            ref_body = "".join(f"let exp_ref_{i} = \"experiments/hamada_{i}\"\n" for i in range(30))
            collision_old = "".join(f"int old_col_{i}(int v) {{ return v + {i}; }}\n" for i in range(30))
            collision_new = "".join(f"int new_col_{i}(int v) {{ return v + {i}; }}\n" for i in range(30))

            files["lutools/src/core/alpha.cpp"] = src_body
            split_body = "".join(f"int s_line_{i}(int x) {{ return x * {i}; }}\n" for i in range(60))
            files["lutools/src/core/split_moved.cpp"] = split_body
            files["Shared/RawLabKit/ToneCurve.swift"] = arch_body
            files["Shared/RawLabKit/HDRDisplay.swift"] = loop_body
            files["Shared/RawLabKit/MasterRecipe.swift"] = ref_body
            files["lutools/src/core/collision_old.cpp"] = collision_old
            files["lutools/src/domain/collision_new.cpp"] = collision_new
            files["scripts/ci/source-size-ratchet.json"] = json.dumps(
                {
                    "schema_version": 1,
                    "max_file_lines": 800,
                    "max_function_lines": 150,
                    "shrink_step_file_lines": 100,
                    "shrink_step_function_lines": 50,
                    "oversized_files": {
                        "lutools/src/core/alpha.cpp": 1200,
                        "lutools/src/core/split_moved.cpp": 1400,
                        "lutools/src/core/collision_old.cpp": 900,
                        "lutools/src/domain/collision_new.cpp": 1100,
                    },
                    "oversized_functions": {
                        "lutools/src/core/alpha.cpp": {"renderAlpha": 300},
                        "lutools/src/core/collision_old.cpp": {"fnShared": 220, "fnOld": 180},
                        "lutools/src/domain/collision_new.cpp": {"fnShared": 260},
                    },
                },
                indent=2,
            )
            files["scripts/ci/architecture-boundaries-ratchet.json"] = json.dumps(
                {
                    "schema_version": 1,
                    "legacy_experiments_refs": {"Shared/RawLabKit/MasterRecipe.swift": 1},
                    "legacy_pixel_loops": {"Shared/RawLabKit/HDRDisplay.swift": 2},
                    "legacy_color_matrices": {"Shared/RawLabKit/ToneCurve.swift": 3},
                },
                indent=2,
            )
            for rel, content in files.items():
                path = repo / rel
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(content, encoding="utf-8")
            base = _git_commit_all(repo, "base")

            (repo / "lutools/src/domain").mkdir(parents=True, exist_ok=True)
            subprocess.run(
                ["git", "mv", "lutools/src/core/alpha.cpp", "lutools/src/domain/alpha.cpp"],
                cwd=repo,
                check=True,
            )
            subprocess.run(
                ["git", "mv", "lutools/src/core/split_moved.cpp", "lutools/src/domain/split_moved.cpp"],
                cwd=repo,
                check=True,
            )
            (repo / "lutools/src/domain/split_moved.cpp").write_text(
                "".join(f"int s_line_{i}(int x) {{ return x * {i}; }}\n" for i in range(20)),
                encoding="utf-8",
            )
            subprocess.run(["git", "add", "lutools/src/domain/split_moved.cpp"], cwd=repo, check=True)
            (repo / "Shared/NewKit").mkdir(parents=True, exist_ok=True)
            for f_old, f_new in (
                ("Shared/RawLabKit/MasterRecipe.swift", "Shared/NewKit/MasterRecipe.swift"),
                ("Shared/RawLabKit/HDRDisplay.swift", "Shared/NewKit/HDRDisplay.swift"),
                ("Shared/RawLabKit/ToneCurve.swift", "Shared/NewKit/ToneCurve.swift"),
            ):
                subprocess.run(["git", "mv", f_old, f_new], cwd=repo, check=True)

            moved_source_ratchet = {
                "schema_version": 1,
                "max_file_lines": 800,
                "max_function_lines": 150,
                "shrink_step_file_lines": 100,
                "shrink_step_function_lines": 50,
                "oversized_files": {
                    "lutools/src/domain/alpha.cpp": 1200,
                    "lutools/src/domain/split_moved.cpp": 810,
                    "lutools/src/core/collision_old.cpp": 900,
                    "lutools/src/domain/collision_new.cpp": 1100,
                },
                "oversized_functions": {
                    "lutools/src/domain/alpha.cpp": {"renderAlpha": 280},
                    "lutools/src/core/collision_old.cpp": {"fnShared": 220, "fnOld": 180},
                    "lutools/src/domain/collision_new.cpp": {"fnShared": 260},
                },
            }
            moved_arch_ratchet = {
                "schema_version": 1,
                "legacy_experiments_refs": {"Shared/NewKit/MasterRecipe.swift": 1},
                "legacy_pixel_loops": {"Shared/NewKit/HDRDisplay.swift": 2},
                "legacy_color_matrices": {"Shared/NewKit/ToneCurve.swift": 3},
            }
            (repo / "scripts/ci/source-size-ratchet.json").write_text(
                json.dumps(moved_source_ratchet, indent=2),
                encoding="utf-8",
            )
            (repo / "scripts/ci/architecture-boundaries-ratchet.json").write_text(
                json.dumps(moved_arch_ratchet, indent=2),
                encoding="utf-8",
            )
            self.assertEqual(check_monotonicity(repo, base), [])
            moved_sha = _git_commit_all(repo, "rename files")
            self.assertEqual(check_monotonicity(repo, base), [])

            collision_renames = {"lutools/src/core/collision_old.cpp": "lutools/src/domain/collision_new.cpp"}
            ok_collision = json.loads(json.dumps(moved_source_ratchet))
            ok_collision["oversized_files"].pop("lutools/src/core/collision_old.cpp")
            ok_collision["oversized_files"]["lutools/src/domain/collision_new.cpp"] = 900
            ok_collision["oversized_functions"].pop("lutools/src/core/collision_old.cpp")
            ok_collision["oversized_functions"]["lutools/src/domain/collision_new.cpp"] = {"fnShared": 220, "fnOld": 180}
            self.assertEqual(
                _check_ratchet_json(
                    "scripts/ci/source-size-ratchet.json",
                    moved_source_ratchet,
                    ok_collision,
                    renames=collision_renames,
                ),
                [],
            )
            bad_col_doc = json.loads(json.dumps(ok_collision))
            bad_col_doc["oversized_files"]["lutools/src/domain/collision_new.cpp"] = 1000
            bad_col_doc["oversized_functions"]["lutools/src/domain/collision_new.cpp"]["fnShared"] = 250
            col_errs = _check_ratchet_json(
                "scripts/ci/source-size-ratchet.json",
                moved_source_ratchet,
                bad_col_doc,
                renames=collision_renames,
            )
            self.assertTrue(any("collision_new.cpp" in e and "900 -> 1000" in e for e in col_errs), col_errs)
            self.assertTrue(any("fnShared" in e and "220 -> 250" in e for e in col_errs), col_errs)

            bad_raise = json.loads(json.dumps(moved_source_ratchet))
            bad_raise["oversized_files"]["lutools/src/domain/alpha.cpp"] = 1201
            bad_raise["oversized_functions"]["lutools/src/domain/alpha.cpp"]["renderAlpha"] = 301
            (repo / "scripts/ci/source-size-ratchet.json").write_text(json.dumps(bad_raise, indent=2), encoding="utf-8")
            errs = check_monotonicity(repo, base)
            self.assertTrue(any("alpha.cpp" in e and "1200 -> 1201" in e for e in errs), errs)
            self.assertTrue(any("renderAlpha" in e and "300 -> 301" in e for e in errs), errs)

            subprocess.run(["git", "reset", "-q", "--hard", moved_sha], cwd=repo, check=True)
            (repo / "lutools/src/domain/alpha_copy.cpp").write_text(src_body, encoding="utf-8")
            (repo / "lutools/src/domain/brand_new.cpp").write_text("int fresh() { return 1; }\n", encoding="utf-8")
            subprocess.run(["git", "add", "lutools/src/domain/alpha_copy.cpp", "lutools/src/domain/brand_new.cpp"], cwd=repo, check=True)
            bad_add = json.loads(json.dumps(moved_source_ratchet))
            bad_add["oversized_files"]["lutools/src/domain/alpha_copy.cpp"] = 900
            bad_add["oversized_files"]["lutools/src/domain/brand_new.cpp"] = 850
            bad_add["oversized_functions"]["lutools/src/domain/alpha_copy.cpp"] = {"renderAlpha": 200}
            (repo / "scripts/ci/source-size-ratchet.json").write_text(json.dumps(bad_add, indent=2), encoding="utf-8")
            bad_arch = json.loads(json.dumps(moved_arch_ratchet))
            bad_arch["legacy_color_matrices"]["Shared/NewKit/Unrenamed.swift"] = 1
            (repo / "scripts/ci/architecture-boundaries-ratchet.json").write_text(json.dumps(bad_arch, indent=2), encoding="utf-8")
            add_errs = check_monotonicity(repo, base)
            self.assertTrue(any("oversized_files" in e and "alpha_copy.cpp" in e and "brand_new.cpp" in e for e in add_errs), add_errs)
            self.assertTrue(any("oversized_functions" in e and "alpha_copy.cpp" in e for e in add_errs), add_errs)
            self.assertTrue(any("legacy_color_matrices" in e and "Unrenamed.swift" in e for e in add_errs), add_errs)

    def test_rename_chains_swaps_and_git_collision_are_fail_closed(self) -> None:
        chain_renames = {"A.cpp": "B.cpp", "B.cpp": "C.cpp"}
        base_flat = {"A.cpp": 900, "B.cpp": 1100, "Untouched.cpp": 850}
        self.assertEqual(
            _remap_flat_map(base_flat, chain_renames),
            {"B.cpp": 900, "C.cpp": 1100, "Untouched.cpp": 850},
        )
        base_nested = {
            "A.cpp": {"fnA": 200},
            "B.cpp": {"fnB": 300},
            "Untouched.cpp": {"fnU": 180},
        }
        self.assertEqual(
            _remap_nested_function_map(base_nested, chain_renames),
            {"B.cpp": {"fnA": 200}, "C.cpp": {"fnB": 300}, "Untouched.cpp": {"fnU": 180}},
        )

        swap_renames = {"A.cpp": "B.cpp", "B.cpp": "A.cpp"}
        self.assertEqual(
            _remap_flat_map(base_flat, swap_renames),
            {"B.cpp": 900, "A.cpp": 1100, "Untouched.cpp": 850},
        )
        self.assertEqual(
            _remap_nested_function_map(base_nested, swap_renames),
            {"B.cpp": {"fnA": 200}, "A.cpp": {"fnB": 300}, "Untouched.cpp": {"fnU": 180}},
        )

        with tempfile.TemporaryDirectory(prefix="rawlab-rgov1-chain-") as tmp:
            repo = Path(tmp)
            subprocess.run(["git", "init", "-q"], cwd=repo, check=True)
            files = _synthetic_base_files()
            files["lutools/src/core/chain_a.cpp"] = "".join(f"int chain_a_{i}(int x) {{ return x + {i}; }}\n" for i in range(40))
            files["lutools/src/core/chain_b.cpp"] = "".join(f"int chain_b_{i}(int x) {{ return x * {i}; }}\n" for i in range(40))
            files["lutools/src/core/swap_a.cpp"] = "".join(f"int swap_a_{i}(int x) {{ return x - {i}; }}\n" for i in range(40))
            files["lutools/src/core/swap_b.cpp"] = "".join(f"int swap_b_{i}(int x) {{ return x ^ {i}; }}\n" for i in range(40))
            files["lutools/src/core/col_old.cpp"] = "".join(f"int col_old_{i}(int x) {{ return (x + {i}) * 3; }}\n" for i in range(40))
            files["lutools/src/domain/col_existing.cpp"] = "".join(f"int col_existing_{i}(int x) {{ return (x - {i}) * 7; }}\n" for i in range(40))

            base_src_ratchet = {
                "schema_version": 1,
                "max_file_lines": 800,
                "max_function_lines": 150,
                "shrink_step_file_lines": 100,
                "shrink_step_function_lines": 50,
                "oversized_files": {
                    "lutools/src/core/chain_a.cpp": 900,
                    "lutools/src/core/chain_b.cpp": 1100,
                    "lutools/src/core/swap_a.cpp": 950,
                    "lutools/src/core/swap_b.cpp": 1250,
                    "lutools/src/core/col_old.cpp": 880,
                    "lutools/src/domain/col_existing.cpp": 1300,
                },
                "oversized_functions": {
                    "lutools/src/core/chain_a.cpp": {"fnChainA": 210},
                    "lutools/src/core/chain_b.cpp": {"fnChainB": 310},
                    "lutools/src/core/swap_a.cpp": {"fnSwapA": 220},
                    "lutools/src/core/swap_b.cpp": {"fnSwapB": 320},
                    "lutools/src/core/col_old.cpp": {"fnShared": 230, "fnOldOnly": 190},
                    "lutools/src/domain/col_existing.cpp": {"fnShared": 290, "fnExistingOnly": 200},
                },
            }
            files["scripts/ci/source-size-ratchet.json"] = json.dumps(base_src_ratchet, indent=2)
            for rel, content in files.items():
                p = repo / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_text(content, encoding="utf-8")
            base = _git_commit_all(repo, "base")

            subprocess.run(["git", "mv", "lutools/src/core/chain_b.cpp", "lutools/src/core/chain_c.cpp"], cwd=repo, check=True)
            subprocess.run(["git", "mv", "lutools/src/core/chain_a.cpp", "lutools/src/core/chain_b.cpp"], cwd=repo, check=True)
            subprocess.run(["git", "mv", "lutools/src/core/swap_a.cpp", "lutools/src/core/swap_tmp.cpp"], cwd=repo, check=True)
            subprocess.run(["git", "mv", "lutools/src/core/swap_b.cpp", "lutools/src/core/swap_a.cpp"], cwd=repo, check=True)
            subprocess.run(["git", "mv", "lutools/src/core/swap_tmp.cpp", "lutools/src/core/swap_b.cpp"], cwd=repo, check=True)
            subprocess.run(["git", "rm", "-q", "lutools/src/domain/col_existing.cpp"], cwd=repo, check=True)
            (repo / "lutools/src/domain").mkdir(parents=True, exist_ok=True)
            subprocess.run(["git", "mv", "lutools/src/core/col_old.cpp", "lutools/src/domain/col_existing.cpp"], cwd=repo, check=True)

            valid_ratchet = {
                "schema_version": 1,
                "max_file_lines": 800,
                "max_function_lines": 150,
                "shrink_step_file_lines": 100,
                "shrink_step_function_lines": 50,
                "oversized_files": {
                    "lutools/src/core/chain_b.cpp": 900,
                    "lutools/src/core/chain_c.cpp": 1100,
                    "lutools/src/core/swap_a.cpp": 1250,
                    "lutools/src/core/swap_b.cpp": 950,
                    "lutools/src/domain/col_existing.cpp": 880,
                },
                "oversized_functions": {
                    "lutools/src/core/chain_b.cpp": {"fnChainA": 210},
                    "lutools/src/core/chain_c.cpp": {"fnChainB": 310},
                    "lutools/src/core/swap_a.cpp": {"fnSwapB": 320},
                    "lutools/src/core/swap_b.cpp": {"fnSwapA": 220},
                    "lutools/src/domain/col_existing.cpp": {"fnShared": 230, "fnOldOnly": 190, "fnExistingOnly": 200},
                },
            }
            (repo / "scripts/ci/source-size-ratchet.json").write_text(json.dumps(valid_ratchet, indent=2), encoding="utf-8")
            self.assertEqual(check_monotonicity(repo, base), [])
            _git_commit_all(repo, "apply chain, swap, and collision renames")
            self.assertEqual(check_monotonicity(repo, base), [])

            bad_ratchet = json.loads(json.dumps(valid_ratchet))
            bad_ratchet["oversized_files"]["lutools/src/core/chain_b.cpp"] = 901
            bad_ratchet["oversized_functions"]["lutools/src/core/chain_c.cpp"]["fnChainB"] = 311
            bad_ratchet["oversized_files"]["lutools/src/core/swap_b.cpp"] = 951
            bad_ratchet["oversized_functions"]["lutools/src/core/swap_b.cpp"]["fnSwapA"] = 221
            bad_ratchet["oversized_files"]["lutools/src/domain/col_existing.cpp"] = 1000
            bad_ratchet["oversized_functions"]["lutools/src/domain/col_existing.cpp"]["fnShared"] = 250
            (repo / "scripts/ci/source-size-ratchet.json").write_text(json.dumps(bad_ratchet, indent=2), encoding="utf-8")
            errs = check_monotonicity(repo, base)
            self.assertTrue(any("chain_b.cpp" in e and "900 -> 901" in e for e in errs), errs)
            self.assertTrue(any("fnChainB" in e and "310 -> 311" in e for e in errs), errs)
            self.assertTrue(any("swap_b.cpp" in e and "950 -> 951" in e for e in errs), errs)
            self.assertTrue(any("fnSwapA" in e and "220 -> 221" in e for e in errs), errs)
            self.assertTrue(any("col_existing.cpp" in e and "880 -> 1000" in e for e in errs), errs)
            self.assertTrue(any("fnShared" in e and "230 -> 250" in e for e in errs), errs)


if __name__ == "__main__":
    unittest.main()
