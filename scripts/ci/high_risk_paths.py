"""Single source of truth for high-risk repository paths governed by R-GOV-1.

Replaces the retired `.github/CODEOWNERS` file and shares shader directory rules
with `scripts/ci/affected_platforms.py`.
"""

from __future__ import annotations

from collections.abc import Iterable
import fnmatch
from pathlib import PurePosixPath


HIGH_RISK_PREFIXES: tuple[str, ...] = (
    "lutools/include/",
    "Shared/specs/",
    "Shared/fixtures/",
    "scripts/ci/",
)

HIGH_RISK_FILES: tuple[str, ...] = (
    "Shared/version.json",
    "lutools/tools/verify_arch_dag_map.py",
)

HIGH_RISK_GLOBS: tuple[str, ...] = (
    "lutools/docs/edit-json-*.schema.json",
)

# Direct-child directories matching former CODEOWNERS `*shader*` globs.
D3D11_SHADER_DIRECTORIES: tuple[str, ...] = (
    "lutools/src/backends/gpu/common",
    "lutools/src/backends/gpu/metal",
    "lutools/src/backends/gpu/gles",
    "lutools/src/backends/gpu/d3d11",
    "lutools/src/analog/gpu",
)

HIGH_RISK_SHADER_GLOBS: tuple[str, ...] = (
    "lutools/src/backends/gpu/common/*shader*",
    "lutools/src/backends/gpu/metal/*shader*",
    "lutools/src/backends/gpu/gles/*shader*",
    "lutools/src/backends/gpu/d3d11/*shader*",
    "lutools/src/analog/gpu/*shader*",
)


def _normalize_rel_path(rel_path: str) -> str:
    normalized = rel_path.replace("\\", "/").strip()
    while normalized.startswith("./"):
        normalized = normalized[2:]
    return normalized.lstrip("/")


def is_high_risk_path(rel_path: str) -> bool:
    """Return True if `rel_path` matches any R-GOV-1 high-risk rule."""
    rel = _normalize_rel_path(rel_path)
    if not rel:
        return False
    if rel in HIGH_RISK_FILES:
        return True
    if rel.startswith(HIGH_RISK_PREFIXES):
        return True
    posix = PurePosixPath(rel)
    parent = posix.parent.as_posix()
    name = posix.name
    for pattern in HIGH_RISK_GLOBS:
        pat_posix = PurePosixPath(pattern)
        if parent == pat_posix.parent.as_posix() and fnmatch.fnmatchcase(name, pat_posix.name):
            return True
    if parent in D3D11_SHADER_DIRECTORIES and "shader" in name:
        return True
    return False


def high_risk_touched(paths: Iterable[str]) -> list[str]:
    """Return sorted unique normalized paths from `paths` that are high-risk."""
    matched: set[str] = set()
    for raw in paths:
        rel = _normalize_rel_path(raw)
        if is_high_risk_path(rel):
            matched.add(rel)
    return sorted(matched)
