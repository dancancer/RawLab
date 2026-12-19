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
PAYLOAD_DIR = "payload"
DEFAULT_KEEP = 2


def _parse_bool(value: str | None) -> bool:
    return (value or "").strip().lower() in ("1", "true", "yes")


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
    return root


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
    if not key.strip():
        raise ValueError("Cache key must not be empty")
    return hashlib.sha256(key.encode("utf-8")).hexdigest()[:16]


def _rmtree_force(path: Path) -> None:
    if not path.exists() and not path.is_symlink():
        return
    if path.is_file() or path.is_symlink():
        try:
            os.chmod(path, stat.S_IWRITE | stat.S_IREAD)
        except OSError:
            pass
        path.unlink(missing_ok=True)
        return

    def _on_error(func, target, _exc):
        try:
            os.chmod(target, stat.S_IWRITE | stat.S_IREAD)
        except OSError:
            pass
        func(target)

    if sys.version_info >= (3, 12):
        shutil.rmtree(path, onexc=_on_error)
    else:
        shutil.rmtree(path, onerror=_on_error)


def _robocopy_threads(env: dict[str, str]) -> int:
    raw = env.get("RAWLAB_CI_JOBS", "").strip()
    if raw.isdigit():
        return max(1, min(16, int(raw)))
    return 8


def _copy_dir(src: Path, dst: Path, env: dict[str, str]) -> None:
    dst.mkdir(parents=True, exist_ok=True)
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
        # Robocopy exit codes 0-7 indicate success; >= 8 indicates failure.
        if proc.returncode >= 8:
            raise RuntimeError(
                f"robocopy failed ({proc.returncode}) copying {src} -> {dst}:\n"
                f"{proc.stdout}\n{proc.stderr}"
            )
        return
    shutil.copytree(src, dst, symlinks=True, dirs_exist_ok=True)


def _copy_entry(src: Path, dst: Path, env: dict[str, str]) -> bool:
    if not src.exists() and not src.is_symlink():
        return False
    if src.is_dir() and not src.is_symlink():
        _copy_dir(src, dst, env)
        return True
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.exists() or dst.is_symlink():
        dst.unlink()
    if src.is_symlink():
        os.symlink(os.readlink(src), dst)
    else:
        shutil.copy2(src, dst)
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
        if child.name.startswith((".staging-", ".old-")):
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
    if cold:
        print(f"Local cache ({bucket}): skipping restore for cold build.")
        _write_github_output(env, "cache-hit", "false")
        return False

    entry = ci_root / "local-cache" / bucket / _entry_digest(key)
    marker = entry / COMPLETE_MARKER
    payload = entry / PAYLOAD_DIR
    if not marker.is_file() or not payload.is_dir():
        print(f"Local cache ({bucket}) miss: {entry}")
        _write_github_output(env, "cache-hit", "false")
        return False

    stored_key = marker.read_text(encoding="utf-8").strip()
    if stored_key != key:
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
    bucket_dir = ci_root / "local-cache" / bucket
    bucket_dir.mkdir(parents=True, exist_ok=True)
    digest = _entry_digest(key)
    entry = bucket_dir / digest
    staging = bucket_dir / f".staging-{digest}-{os.getpid()}"
    old = bucket_dir / f".old-{digest}-{os.getpid()}"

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
        (staging / COMPLETE_MARKER).write_text(f"{key}\n", encoding="utf-8")
        if entry.exists():
            os.replace(entry, old)
        os.replace(staging, entry)
    except Exception:
        _rmtree_force(staging)
        if old.exists() and not entry.exists():
            try:
                os.replace(old, entry)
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
