"""CLI discovery, look catalog resolution, and capability probing for rawlab_agent."""

from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
from pathlib import Path
from typing import Any

SKILL_ROOT = Path(__file__).resolve().parent.parent
CATALOG_PATH = SKILL_ROOT / "assets" / "catalog_metadata.json"

RASTER_EXTENSIONS = {
    ".jpg", ".jpeg", ".png", ".tif", ".tiff", ".heic", ".heif", ".webp", ".bmp",
}
X3F_EXTENSIONS = {".x3f"}

HSL_CHANNELS = [
    ("red", 0.0), ("orange", 30.0), ("yellow", 60.0), ("green", 120.0),
    ("aqua", 180.0), ("blue", 240.0), ("purple", 270.0), ("magenta", 300.0),
]
SELECTIVE_COLOR_BANDS = (
    "reds", "yellows", "greens", "cyans", "blues", "magentas", "whites", "neutrals", "blacks",
)
BW_MIXER_CHANNELS = ("red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta")

WHITESPACE_TRIM_CHARS = (
    "\u0009\u000a\u000b\u000c\u000d\u0020\u0085\u00a0\u1680"
    "\u2000\u2001\u2002\u2003\u2004\u2005\u2006\u2007\u2008"
    "\u2009\u200a\u200b\u2028\u2029\u202f\u205f\u3000"
)


class AgentError(RuntimeError):
    """Structured error reported as JSON when commands fail."""

    def __init__(self, code: str, message: str, detail: Any = None) -> None:
        super().__init__(message)
        self.code = code
        self.message = message
        self.detail = detail


def load_catalog() -> dict[str, Any]:
    with open(CATALOG_PATH, "r", encoding="utf-8") as fh:
        return json.load(fh)


def default_data_dir() -> Path:
    env_dir = os.environ.get("RAWLAB_DATA_DIR")
    if env_dir:
        return Path(os.path.expanduser(env_dir))
    if sys.platform == "darwin":
        return Path.home() / "Library" / "Application Support" / "RawLab"
    if os.name == "nt":
        base = os.environ.get("LOCALAPPDATA") or str(Path.home() / "AppData" / "Local")
        return Path(base) / "RawLab"
    xdg = os.environ.get("XDG_DATA_HOME") or str(Path.home() / ".local" / "share")
    return Path(xdg) / "RawLab"


def _candidate_repo_roots(cli_path: str | None) -> list[Path]:
    roots: list[Path] = []
    env_repo = os.environ.get("RAWLAB_REPO")
    if env_repo:
        roots.append(Path(os.path.expanduser(env_repo)))
    if cli_path:
        p = Path(cli_path).resolve()
        if p.parent.name.startswith("build") and p.parent.parent.name == "lutools":
            roots.append(p.parent.parent.parent)
    cwd = Path.cwd()
    roots.append(cwd)
    for parent in cwd.parents:
        if (parent / "lutools").is_dir() and (parent / "Shared").is_dir():
            roots.append(parent)
            break
    seen: set[str] = set()
    unique: list[Path] = []
    for r in roots:
        if r.is_dir():
            real = os.path.realpath(r)
            if real not in seen:
                seen.add(real)
                unique.append(Path(real))
    return unique


def discover_cli(explicit_cli: str | None = None) -> str | None:
    candidates: list[Path] = []
    if explicit_cli:
        candidates.append(Path(os.path.expanduser(explicit_cli)))
    env_cli = os.environ.get("RAWLAB_CLI")
    if env_cli:
        candidates.append(Path(os.path.expanduser(env_cli)))
    which_cli = shutil.which("sony2fuji")
    if which_cli:
        candidates.append(Path(which_cli))
    if sys.platform == "darwin":
        candidates.extend([
            Path("/Applications/RawLab CLI/bin/sony2fuji"),
            Path("/Applications/RawLab Mac.app/Contents/MacOS/sony2fuji"),
            Path("/usr/local/bin/sony2fuji"),
            Path("/opt/homebrew/bin/sony2fuji"),
            Path.home() / "Applications/RawLab CLI/bin/sony2fuji",
        ])
    elif os.name == "nt":
        local_app = os.environ.get("LOCALAPPDATA") or ""
        if local_app:
            candidates.append(Path(local_app) / "Programs" / "RawLab" / "sony2fuji.exe")
    else:
        candidates.extend([Path("/usr/local/bin/sony2fuji"), Path("/usr/bin/sony2fuji")])

    for root in _candidate_repo_roots(None):
        candidates.extend([
            root / "lutools" / "build-macos" / "sony2fuji",
            root / "lutools" / "build-linux" / "sony2fuji",
            root / "lutools" / "build" / "sony2fuji",
            root / "lutools" / "build-windows" / "Release" / "sony2fuji.exe",
        ])

    for c in candidates:
        if c.is_file() and os.access(c, os.X_OK):
            return os.path.realpath(c)
    return None


def discover_look_dirs(
    extra_dirs: list[str] | None = None,
    cli_path: str | None = None,
    data_dir: Path | None = None,
) -> list[Path]:
    candidates: list[Path] = []
    for d in extra_dirs or []:
        candidates.append(Path(os.path.expanduser(d)))
    env_dirs = os.environ.get("RAWLAB_LOOKS_DIR", "")
    for d in env_dirs.split(os.pathsep):
        if d.strip():
            candidates.append(Path(os.path.expanduser(d.strip())))

    candidates.append(SKILL_ROOT / "assets" / "looks")
    candidates.append((data_dir or default_data_dir()) / "Looks")

    if cli_path:
        cli_parent = Path(cli_path).resolve().parent
        candidates.extend([
            cli_parent / "looks",
            cli_parent.parent / "share" / "rawlab" / "looks",
            cli_parent.parent / "Resources" / "LUTs",
            cli_parent.parent / "Resources" / "MasterRecipes",
        ])
    if sys.platform == "darwin":
        for app_root in [
            Path("/Applications/RawLab Mac.app/Contents/Resources"),
            Path.home() / "Applications" / "RawLab Mac.app" / "Contents" / "Resources",
        ]:
            candidates.extend([app_root / "LUTs", app_root / "MasterRecipes"])
    for root in _candidate_repo_roots(cli_path):
        candidates.extend([
            root / "build" / "RawLab Mac.app" / "Contents" / "Resources" / "LUTs",
            root / "build" / "RawLab Mac.app" / "Contents" / "Resources" / "MasterRecipes",
            root / "RawLabMac" / "Resources" / "MasterRecipes",
            root / "lutools" / "flog-2-new",
            root / "Shared" / "BundledLooks",
        ])

    seen: set[str] = set()
    result: list[Path] = []
    for c in candidates:
        if c.is_dir():
            real = os.path.realpath(c)
            if real not in seen:
                seen.add(real)
                result.append(Path(real))
    return result


def find_look_file(filename: str, look_dirs: list[Path]) -> str | None:
    for d in look_dirs:
        candidate = d / filename
        if candidate.is_file():
            return os.path.realpath(candidate)
        for sub in ("HDR",):
            nested = d / sub / filename
            if nested.is_file():
                return os.path.realpath(nested)
    return None


def _build_look_indexes(catalog: dict[str, Any]) -> tuple[dict[str, Any], dict[str, str], dict[str, dict[str, Any]]]:
    recipe_by_id = {r["id"]: r for r in catalog["master_recipes"]}
    recipe_by_file: dict[str, str] = {}
    for r in catalog["master_recipes"]:
        if r.get("lutFileName"):
            recipe_by_file[r["lutFileName"]] = r["id"]
        if r.get("legacyLutFileName"):
            recipe_by_file[r["legacyLutFileName"]] = r["id"]
    builtin_by_key: dict[str, dict[str, Any]] = {}
    for group in ("fuji_flog2_looks", "bundled_looks", "hdr_looks"):
        for entry in catalog.get(group, []):
            builtin_by_key[entry["id"].lower()] = entry
            builtin_by_key[entry["name"].lower()] = entry
            builtin_by_key[entry["fileName"].lower()] = entry
    return recipe_by_id, recipe_by_file, builtin_by_key


def _resolve_recipe_id(rid: str, recipe_by_id: dict[str, Any], look_dirs: list[Path]) -> tuple[str | None, str, str]:
    rec = recipe_by_id[rid]
    fname = rec.get("lutFileName") or rec.get("legacyLutFileName")
    if not fname:
        return (None, "", "native_recipe")
    found = find_look_file(fname, look_dirs)
    if not found and not rec.get("lutFileName"):
        return (None, "", "native_recipe")
    if not found:
        raise AgentError("missing_look", f"Look file '{fname}' for recipe '{rid}' not found in look directories.")
    return (found, f"recipe-lut:{rid}", "recipe_lut")


def resolve_look(
    look_ref: str | None,
    look_dirs: list[Path],
    catalog: dict[str, Any],
) -> tuple[str | None, str, str]:
    """Return (resolved_path, film_id, source_kind)."""
    if not look_ref:
        return (None, "", "neutral")
    ref = look_ref.strip()
    recipe_by_id, recipe_by_file, builtin_by_key = _build_look_indexes(catalog)

    expanded = os.path.expanduser(ref)
    if os.path.isfile(expanded):
        real = os.path.realpath(expanded)
        fname = os.path.basename(real)
        if fname in recipe_by_file:
            return (real, f"recipe-lut:{recipe_by_file[fname]}", "recipe_lut")
        if fname.lower() in builtin_by_key:
            return (real, f"builtin:{fname}", "builtin")
        return (real, real, "custom")

    if ref.startswith("recipe-lut:") and ref.split(":", 1)[1] in recipe_by_id:
        return _resolve_recipe_id(ref.split(":", 1)[1], recipe_by_id, look_dirs)
    if ref.startswith("builtin:"):
        fname = ref.split(":", 1)[1]
        found = find_look_file(fname, look_dirs)
        if not found:
            raise AgentError("missing_look", f"Built-in look file '{fname}' not found in look directories.")
        return (found, f"builtin:{fname}", "builtin")
    if ref in recipe_by_id:
        if recipe_by_id[ref].get("retired"):
            raise AgentError("retired_recipe", f"Master recipe '{ref}' has been retired and cannot be newly applied.")
        return _resolve_recipe_id(ref, recipe_by_id, look_dirs)

    low = ref.lower()
    if low in builtin_by_key:
        fname = builtin_by_key[low]["fileName"]
        found = find_look_file(fname, look_dirs)
        if not found:
            raise AgentError("missing_look", f"Built-in LUT '{fname}' not found in look directories.")
        return (found, f"builtin:{fname}", "builtin")

    for candidate_name in (ref, f"{ref}.cube", f"{ref}.rlook"):
        found = find_look_file(candidate_name, look_dirs)
        if found:
            fname = os.path.basename(found)
            if fname in recipe_by_file:
                return (found, f"recipe-lut:{recipe_by_file[fname]}", "recipe_lut")
            if fname.lower() in builtin_by_key:
                return (found, f"builtin:{fname}", "builtin")
            return (found, found, "custom")

    if ref in recipe_by_file:
        return (None, "", "native_recipe")

    raise AgentError(
        "missing_look",
        f"Could not resolve look '{look_ref}'. Pass --looks-dir or RAWLAB_LOOKS_DIR, or specify a full .cube/.rlook path.",
    )


def run_cli_json(cli_path: str, args: list[str], allow_error: bool = False) -> dict[str, Any]:
    cmd = [cli_path] + args
    proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
    stdout = proc.stdout.strip()
    stderr = proc.stderr.strip()
    parsed: dict[str, Any] | None = None
    if stdout:
        lines = [ln for ln in stdout.splitlines() if ln.strip()]
        for candidate in ([stdout], list(reversed(lines))):
            try:
                parsed = json.loads(candidate[0])
                break
            except Exception:
                continue
    if parsed is None:
        if proc.returncode != 0 and allow_error:
            return {"ok": False, "error": {"code": "cli_failed", "message": stderr or stdout or f"exit {proc.returncode}"}}
        raise AgentError(
            "cli_failed",
            f"sony2fuji failed (exit {proc.returncode}) without valid JSON output.",
            {"cmd": cmd, "stdout": stdout[:800], "stderr": stderr[:800]},
        )
    if not parsed.get("ok") and not allow_error:
        err = parsed.get("error") or {}
        raise AgentError(
            str(err.get("code") or "cli_error"),
            str(err.get("message") or "sony2fuji returned ok=false"),
            parsed,
        )
    return parsed


def probe_cli_capabilities(cli_path: str | None) -> dict[str, Any]:
    """Query sony2fuji capabilities safely, returning structured flags."""
    if not cli_path:
        return {"raw": None, "commands": set(), "max_edit_schema_version": 0}
    res = run_cli_json(cli_path, ["--capabilities", "--json"], allow_error=True)
    if not res.get("ok"):
        return {
            "raw": None,
            "commands": set(),
            "max_edit_schema_version": 0,
            "error": (res.get("error") or {}).get("message"),
        }
    caps = res.get("result") or {}
    versions = [int(v) for v in (caps.get("recipe_versions") or []) if isinstance(v, int)]
    cmds = {str(c) for c in (caps.get("commands") or []) if isinstance(c, str)}
    return {
        "raw": caps,
        "commands": cmds,
        "max_edit_schema_version": max(versions) if versions else 0,
    }
