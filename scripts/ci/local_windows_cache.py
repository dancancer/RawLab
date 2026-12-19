#!/usr/bin/env python3
"""Per-slot local cache for self-hosted Windows CI jobs.

Mirrors scripts/ci/local-swiftpm-cache.sh: keeps workspace build outputs
(native dependencies and X3F Rust artifacts) under the slot's persistent
RAWLAB_CI_ROOT instead of round-tripping gigabytes through GitHub Actions
cache storage. Hosted runners continue to use actions/cache unchanged.
"""
from __future__ import annotations

import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import time


BUCKET_RE = re.compile(r"^[A-Za-z0-9._-]+$")
COMPLETE_MARKER = ".complete"
STORE_SUBDIR = "lc"
PAYLOAD_DIR = "p"
DEFAULT_KEEP = 2
REPLACE_RETRY_DELAYS = (0.1, 0.2, 0.4, 0.8, 1.6)


def _parse_bool(value: str | None) -> bool:
    return (value or "").strip().lower() in ("1", "true", "yes")


def _normalize_key(key: str) -> str:
    normalized = key.strip()
    if not normalized:
        raise ValueError("Cache key must not be empty")
    return normalized


def _win_long_path(path: Path | str) -> str:
    """Return an extended-length Windows path without dereferencing symlinks."""
    text = os.path.abspath(os.fspath(path))
    if os.name != "nt":
        return text
    return _format_win_long_path(text)


def _format_win_long_path(text: str) -> str:
    """Pure Windows extended-length path formatter (testable on any OS)."""
    if text.startswith("\\\\?\\"):
        return text
    if text.startswith("\\\\"):
        return "\\\\?\\UNC\\" + text[2:]
    return "\\\\?\\" + text


def _require_ci_root(env: dict[str, str]) -> Path:
    raw = env.get("RAWLAB_CI_ROOT", "").strip()
    if not raw:
        raise ValueError(
            "Local Windows runners need RAWLAB_CI_ROOT, an existing absolute folder per slot "
            "(the launcher config's runner_env and slot_dirs, docs/process/ci.md)."
        )
    root = Path(raw)
    if not root.is_absolute() or not root.is_dir():
        raise ValueError(
            f"RAWLAB_CI_ROOT must be an existing absolute directory, got: {raw!r}"
        )
    return root.resolve()


def _validate_bucket(bucket: str) -> str:
    if not BUCKET_RE.fullmatch(bucket) or bucket in (".", ".."):
        raise ValueError(f"Invalid cache bucket name: {bucket!r}")
    return bucket


def _validate_relative_paths(workspace: Path, raw_paths: list[str]) -> list[Path]:
    workspace_resolved = workspace.resolve()
    result: list[Path] = []
    seen: set[str] = set()
    for raw in raw_paths:
        text = raw.strip()
        if not text:
            continue
        # Reject drive-qualified or absolute paths on any OS.
        if text.startswith(("/", "\\")) or re.match(r"^[A-Za-z]:", text):
            raise ValueError(f"Cache path must be workspace-relative: {text!r}")
        rel = Path(*[part for part in re.split(r"[\\/]+", text) if part])
        if not rel.parts or any(part in ("..", ".") for part in rel.parts):
            raise ValueError(f"Cache path must not escape workspace: {text!r}")
        target = (workspace_resolved / rel).resolve()
        try:
            target.relative_to(workspace_resolved)
        except ValueError as exc:
            raise ValueError(f"Cache path escapes workspace: {text!r}") from exc
        norm = rel.as_posix()
        if norm not in seen:
            seen.add(norm)
            result.append(rel)
    if not result:
        raise ValueError("At least one relative cache path must be specified")
    return result


def _entry_digest(key: str) -> str:
    return hashlib.sha256(_normalize_key(key).encode("utf-8")).hexdigest()[:16]


def _rmtree_force(path: Path) -> None:
    target_str = _win_long_path(path)
    if not os.path.lexists(target_str):
        return
    if os.path.islink(target_str):
        try:
            os.unlink(target_str)
        except PermissionError:
            if os.name == "nt":
                os.rmdir(target_str)
            else:
                raise
        except FileNotFoundError:
            pass
        return
    if not os.path.isdir(target_str):
        try:
            os.chmod(target_str, stat.S_IWRITE | stat.S_IREAD)
        except OSError:
            pass
        try:
            os.unlink(target_str)
        except FileNotFoundError:
            pass
        return

    def _on_error(func, failed_target, _exc):
        try:
            os.chmod(failed_target, stat.S_IWRITE | stat.S_IREAD)
        except OSError:
            pass
        func(failed_target)

    if sys.version_info >= (3, 12):
        shutil.rmtree(target_str, onexc=_on_error)
    else:
        shutil.rmtree(target_str, onerror=_on_error)


def _replace_with_retry(src: Path, dst: Path) -> None:
    src_str = _win_long_path(src)
    dst_str = _win_long_path(dst)
    attempts = len(REPLACE_RETRY_DELAYS) + 1
    for attempt in range(attempts):
        try:
            os.replace(src_str, dst_str)
            return
        except PermissionError:
            if attempt >= len(REPLACE_RETRY_DELAYS):
                raise
            time.sleep(REPLACE_RETRY_DELAYS[attempt])


def _robocopy_threads(env: dict[str, str]) -> int:
    raw = env.get("RAWLAB_CI_JOBS", "").strip()
    if raw.isascii() and raw.isdigit():
        return max(1, min(16, int(raw)))
    return 8


def _copy_dir(src: Path, dst: Path, env: dict[str, str]) -> None:
    os.makedirs(_win_long_path(dst), exist_ok=True)
    if os.name == "nt":
        src_arg = str(src).rstrip("\\")
        dst_arg = str(dst).rstrip("\\")
        threads = _robocopy_threads(env)
        cmd = [
            "robocopy",
            src_arg,
            dst_arg,
            "/E",
            "/COPY:DAT",
            "/DCOPY:T",
            "/XJ",
            f"/MT:{threads}",
            "/R:2",
            "/W:1",
            "/NFL",
            "/NDL",
            "/NJH",
            "/NJS",
            "/NC",
            "/NS",
            "/NP",
        ]
        proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
        # Robocopy exit codes 0-7 indicate success; anything outside [0, 7] is failure.
        if not (0 <= proc.returncode < 8):
            raise RuntimeError(
                f"robocopy failed ({proc.returncode}) copying {src} -> {dst}:\n"
                f"{proc.stdout}\n{proc.stderr}"
            )
        return
    shutil.copytree(src, dst, symlinks=True, dirs_exist_ok=True)


def _copy_entry(src: Path, dst: Path, env: dict[str, str]) -> bool:
    src_str = _win_long_path(src)
    if not os.path.lexists(src_str):
        return False
    # Clean any existing destination (directory, read-only file, or symlink) before copying.
    _rmtree_force(dst)
    if os.path.isdir(src_str) and not os.path.islink(src_str):
        _copy_dir(src, dst, env)
        return True
    os.makedirs(_win_long_path(dst.parent), exist_ok=True)
    dst_str = _win_long_path(dst)
    if os.path.islink(src_str):
        os.symlink(os.readlink(src_str), dst_str)
    else:
        shutil.copy2(src_str, dst_str)
    return True


def _write_github_output(env: dict[str, str], key: str, value: str) -> None:
    out_path = env.get("GITHUB_OUTPUT", "").strip()
    if not out_path:
        return
    with open(out_path, "a", encoding="utf-8") as stream:
        stream.write(f"{key}={value}\n")


def _prune_bucket(bucket_dir: Path, keep: int) -> None:
    if not bucket_dir.is_dir():
        return
    complete_entries: list[tuple[float, Path]] = []
    for child in bucket_dir.iterdir():
        if child.name.startswith((".s-", ".o-")):
            _rmtree_force(child)
            continue
        marker = child / COMPLETE_MARKER
        if child.is_dir() and marker.is_file():
            try:
                complete_entries.append((marker.stat().st_mtime, child))
            except OSError:
                continue
    complete_entries.sort(key=lambda item: (item[0], item[1].name), reverse=True)
    for _mtime, stale in complete_entries[keep:]:
        print(f"Pruning older local cache entry: {stale}")
        _rmtree_force(stale)


def restore_cache(
    *,
    bucket: str,
    key: str,
    rel_paths: list[Path],
    workspace: Path,
    ci_root: Path,
    cold: bool,
    env: dict[str, str],
) -> bool:
    normalized_key = _normalize_key(key)
    if cold:
        print(f"Local cache ({bucket}): skipping restore for cold build.")
        _write_github_output(env, "cache-hit", "false")
        return False

    entry = ci_root / STORE_SUBDIR / bucket / _entry_digest(normalized_key)
    marker = entry / COMPLETE_MARKER
    payload = entry / PAYLOAD_DIR
    if not marker.is_file() or not payload.is_dir():
        print(f"Local cache ({bucket}) miss: {entry}")
        _write_github_output(env, "cache-hit", "false")
        return False

    stored_key = marker.read_text(encoding="utf-8").strip()
    if stored_key != normalized_key:
        print(f"Local cache ({bucket}) key mismatch at {entry}; treating as miss.")
        _write_github_output(env, "cache-hit", "false")
        return False

    started = time.monotonic()
    restored = 0
    for rel in rel_paths:
        src = payload / rel
        if _copy_entry(src, workspace / rel, env):
            restored += 1

    if restored == 0:
        print(f"Local cache ({bucket}) entry at {entry} had no matching paths; treating as miss.")
        _write_github_output(env, "cache-hit", "false")
        return False

    try:
        os.utime(marker, None)
    except OSError:
        pass
    elapsed = time.monotonic() - started
    print(f"Local cache ({bucket}) hit: restored {restored} path(s) from {entry} in {elapsed:.1f}s.")
    _write_github_output(env, "cache-hit", "true")
    return True


def save_cache(
    *,
    bucket: str,
    key: str,
    rel_paths: list[Path],
    workspace: Path,
    ci_root: Path,
    keep: int,
    env: dict[str, str],
) -> bool:
    normalized_key = _normalize_key(key)
    bucket_dir = ci_root / STORE_SUBDIR / bucket
    bucket_dir.mkdir(parents=True, exist_ok=True)
    digest = _entry_digest(normalized_key)
    entry = bucket_dir / digest
    staging = bucket_dir / f".s-{os.getpid()}"
    old = bucket_dir / f".o-{os.getpid()}"

    _rmtree_force(staging)
    _rmtree_force(old)
    (staging / PAYLOAD_DIR).mkdir(parents=True, exist_ok=True)

    started = time.monotonic()
    saved = 0
    try:
        for rel in rel_paths:
            if _copy_entry(workspace / rel, staging / PAYLOAD_DIR / rel, env):
                saved += 1
        if saved == 0:
            print(f"Local cache ({bucket}): no paths existed to save; skipping.")
            _rmtree_force(staging)
            return False
        (staging / COMPLETE_MARKER).write_text(f"{normalized_key}\n", encoding="utf-8")
        if entry.exists() or entry.is_symlink():
            _replace_with_retry(entry, old)
        _replace_with_retry(staging, entry)
    except Exception:
        _rmtree_force(staging)
        if (old.exists() or old.is_symlink()) and not (entry.exists() or entry.is_symlink()):
            try:
                _replace_with_retry(old, entry)
            except OSError:
                pass
        raise
    finally:
        _rmtree_force(old)

    _prune_bucket(bucket_dir, keep=keep)
    elapsed = time.monotonic() - started
    print(f"Local cache ({bucket}) saved {saved} path(s) to {entry} in {elapsed:.1f}s.")
    return True


def main(argv: list[str] | None = None, env: dict[str, str] | None = None) -> int:
    env_map = os.environ if env is None else env
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("restore", "save"))
    parser.add_argument("--bucket", required=True)
    parser.add_argument("--key", required=True)
    parser.add_argument("--path", action="append", default=[], dest="paths")
    parser.add_argument("--paths-env", default="")
    parser.add_argument("--cold", default="false")
    parser.add_argument("--keep", type=int, default=DEFAULT_KEEP)
    parser.add_argument("--workspace", default="")
    args = parser.parse_args(argv)

    try:
        ci_root = _require_ci_root(env_map)
        bucket = _validate_bucket(args.bucket)
        workspace = Path(args.workspace).resolve() if args.workspace else Path.cwd().resolve()
        raw_paths = list(args.paths)
        if args.paths_env:
            raw_paths.extend(env_map.get(args.paths_env, "").splitlines())
        rel_paths = _validate_relative_paths(workspace, raw_paths)
        if args.keep < 1:
            raise ValueError("--keep must be at least 1")

        if args.action == "restore":
            restore_cache(
                bucket=bucket,
                key=args.key,
                rel_paths=rel_paths,
                workspace=workspace,
                ci_root=ci_root,
                cold=_parse_bool(args.cold),
                env=env_map,
            )
        else:
            save_cache(
                bucket=bucket,
                key=args.key,
                rel_paths=rel_paths,
                workspace=workspace,
                ci_root=ci_root,
                keep=args.keep,
                env=env_map,
            )
        return 0
    except Exception as exc:
        print(f"::error::{exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
