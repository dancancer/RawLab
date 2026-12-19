#!/usr/bin/env python3
"""Per-slot local cache and warm build-tree manager for self-hosted Apple CI jobs.

Mirrors scripts/ci/local_windows_cache.py and scripts/ci/local-swiftpm-cache.sh:
keeps native dependency install trees and build outputs under the slot's persistent
RAWLAB_LOCAL_CACHE (and preserves warm workspace build directories on matching keys)
instead of round-tripping caches through GitHub Actions cache storage.
"""
from __future__ import annotations

import argparse
import fnmatch
import glob
import json
import os
from pathlib import Path
import re
import sys
import time

if str(Path(__file__).resolve().parent) not in sys.path:
    sys.path.insert(0, str(Path(__file__).resolve().parent))

import local_windows_cache as _base


COMPLETE_MARKER = _base.COMPLETE_MARKER
WARM_STAMP_PREFIX = _base.WARM_STAMP_PREFIX
STORE_SUBDIR = _base.STORE_SUBDIR
PAYLOAD_DIR = _base.PAYLOAD_DIR
DEFAULT_KEEP = _base.DEFAULT_KEEP
GLOB_META_RE = re.compile(r"[*?\[\]]")


def _require_local_cache_root(env: dict[str, str], env_name: str = "RAWLAB_LOCAL_CACHE") -> Path:
    raw = env.get(env_name, "").strip()
    if not raw:
        raise ValueError(
            f"Local Apple runners need {env_name}, an existing absolute non-symlink folder per slot "
            "(the launcher config's runner_env and slot_dirs, docs/process/ci.md)."
        )
    # Strip trailing separators so POSIX lstat()/islink() does not dereference a symlinked directory.
    normalized = raw.rstrip("/")
    if os.name == "nt":
        normalized = normalized.rstrip("\\")
    if (
        not normalized
        or not os.path.isabs(normalized)
        or not os.path.isdir(normalized)
        or _base._is_link_or_junction(normalized)
    ):
        raise ValueError(
            f"{env_name} must be an existing absolute non-symlink directory, got: {raw!r}"
        )
    return Path(normalized).resolve()


def _validate_relative_patterns(raw_patterns: list[str]) -> list[str]:
    result: list[str] = []
    seen: set[str] = set()
    for raw in raw_patterns:
        text = raw.strip()
        if not text:
            continue
        if text.startswith(("/", "\\")) or re.match(r"^[A-Za-z]:", text):
            raise ValueError(f"Cache path must be workspace-relative: {text!r}")
        parts = [part for part in re.split(r"[\\/]+", text) if part]
        if not parts or any(part in (".", "..") for part in parts):
            raise ValueError(f"Cache path must not escape workspace: {text!r}")
        if any(part == "**" for part in parts):
            raise ValueError(f"Recursive '**' glob is not allowed in cache path: {text!r}")
        norm = "/".join(parts)
        if norm not in seen:
            seen.add(norm)
            result.append(norm)
    if not result:
        raise ValueError("At least one relative cache path must be specified")
    return result


def _ensure_within(root: Path, candidate: Path, raw: str) -> Path:
    root_resolved = root.resolve()
    resolved = candidate.resolve()
    try:
        resolved.relative_to(root_resolved)
    except ValueError as exc:
        raise ValueError(f"Cache path escapes root: {raw!r}") from exc
    return candidate.relative_to(root)


def _expand_patterns(root: Path, patterns: list[str]) -> list[Path]:
    root_resolved = root.resolve()
    expanded: list[Path] = []
    seen: set[str] = set()
    for pattern in patterns:
        if GLOB_META_RE.search(pattern):
            matches = sorted(glob.glob(str(root_resolved / pattern)))
        else:
            candidate = root_resolved / pattern
            matches = [str(candidate)] if os.path.lexists(str(candidate)) else []
        for match_str in matches:
            match = Path(match_str)
            rel = _ensure_within(root_resolved, match, pattern)
            key = rel.as_posix()
            if key not in seen:
                seen.add(key)
                expanded.append(rel)
    return expanded


def _pattern_matches_rel(pattern: str, rel_posix: str) -> bool:
    pat_parts = pattern.split("/")
    rel_parts = rel_posix.split("/")
    if len(pat_parts) != len(rel_parts):
        return False
    return all(fnmatch.fnmatchcase(r, p) for p, r in zip(pat_parts, rel_parts))


def _validate_warm_dirs(workspace: Path, raw_dirs: list[str]) -> list[Path]:
    return _base._validate_relative_paths(workspace, raw_dirs)


def _validate_sentinels(raw_sentinels: list[str]) -> list[str]:
    if not raw_sentinels:
        return []
    return _validate_relative_patterns(raw_sentinels)


def _sentinels_present(workspace: Path, sentinel_patterns: list[str]) -> bool:
    for pattern in sentinel_patterns:
        try:
            matches = _expand_patterns(workspace, [pattern])
        except ValueError:
            return False
        if not matches:
            return False
        if not all(
            os.path.isfile(_base._win_long_path(workspace / rel))
            and not _base._is_link_or_junction(_base._win_long_path(workspace / rel))
            for rel in matches
        ):
            return False
    return True


def _warm_stamp_path(workspace: Path, warm_dirs: list[Path], bucket: str) -> Path:
    return (workspace / warm_dirs[0]) / f"{WARM_STAMP_PREFIX}{bucket}.json"


def _clear_warm_dirs(workspace: Path, warm_dirs: list[Path]) -> None:
    for rel in warm_dirs:
        _base._rmtree_force(workspace / rel)


def _clear_sub_paths(workspace: Path, sub_clear_patterns: list[str]) -> int:
    if not sub_clear_patterns:
        return 0
    cleared = 0
    for rel in _expand_patterns(workspace, sub_clear_patterns):
        _base._rmtree_force(workspace / rel)
        cleared += 1
    return cleared


def _try_warm_restore(
    *,
    bucket: str,
    normalized_key: str,
    patterns: list[str],
    workspace: Path,
    cache_root: Path,
    warm_dirs: list[Path],
    warm_scope: str,
    warm_sentinels: list[str],
    sub_key: str,
    sub_clear_patterns: list[str],
    env: dict[str, str],
) -> bool:
    started = time.monotonic()
    stamp_path = _warm_stamp_path(workspace, warm_dirs, bucket)
    stamp_str = _base._win_long_path(stamp_path)

    dirs_ok = all(
        os.path.isdir(_base._win_long_path(workspace / rel))
        and not _base._is_link_or_junction(_base._win_long_path(workspace / rel))
        for rel in warm_dirs
    )
    valid = False
    record = None
    present_paths: list[str] = []
    expected_warm_dirs = [rel.as_posix() for rel in warm_dirs]

    if dirs_ok and os.path.isfile(stamp_str) and not _base._is_link_or_junction(stamp_str):
        try:
            with open(stamp_str, encoding="utf-8") as stream:
                record = json.load(stream)
        except (OSError, ValueError):
            record = None
        if (
            isinstance(record, dict)
            and record.get("state") == "complete"
            and record.get("bucket") == bucket
            and record.get("scope") == warm_scope
            and record.get("key") == normalized_key
            and record.get("warm_dirs") == expected_warm_dirs
            and isinstance(record.get("present_paths"), list)
            and record["present_paths"]
            and all(
                isinstance(p, str) and any(_pattern_matches_rel(pat, p) for pat in patterns)
                for p in record["present_paths"]
            )
        ):
            sentinels_ok = _sentinels_present(workspace, warm_sentinels)
            paths_ok = True
            for rel_str in record["present_paths"]:
                try:
                    _base._validate_relative_paths(workspace, [rel_str])
                except ValueError:
                    paths_ok = False
                    break
                if not os.path.lexists(_base._win_long_path(workspace / Path(rel_str))):
                    paths_ok = False
                    break
            if sentinels_ok and paths_ok:
                valid = True
                present_paths = list(record["present_paths"])

    if not valid:
        if any(os.path.lexists(_base._win_long_path(workspace / rel)) for rel in warm_dirs):
            joined = ", ".join(expected_warm_dirs)
            print(f"Local Apple cache ({bucket}) warm tree miss: clearing stale {joined}.")
        _clear_warm_dirs(workspace, warm_dirs)
        return False

    # Remove stamp before building so an interrupted or failed build is never reused as warm.
    _base._rmtree_force(stamp_path)

    if sub_clear_patterns and record.get("sub_key", "") != sub_key:
        cleared = _clear_sub_paths(workspace, sub_clear_patterns)
        print(
            f"Local Apple cache ({bucket}) warm tree sub-key changed: "
            f"cleared {cleared} incremental sub-path(s)."
        )

    marker = _base._store_entry_matches(cache_root, bucket, normalized_key)
    store_ready = marker is not None
    if marker is not None:
        try:
            os.utime(marker, None)
        except OSError:
            pass
    elapsed = time.monotonic() - started
    suffix = "" if store_ready else " (local store backfill pending)"
    print(
        f"Local Apple cache ({bucket}) warm tree hit{suffix}: keeping {len(present_paths)} path(s) "
        f"across {len(warm_dirs)} warm dir(s) ({warm_scope}) in {elapsed:.2f}s."
    )
    _base._write_github_output(env, "cache-hit", "true" if store_ready else "false")
    _base._write_github_output(env, "warm-hit", "true")
    return True


def stamp_warm_tree(
    *,
    bucket: str,
    key: str,
    patterns: list[str],
    workspace: Path,
    warm_dirs: list[Path],
    warm_scope: str,
    warm_sentinels: list[str],
    sub_key: str,
) -> bool:
    normalized_key = _base._normalize_key(key)
    for rel in warm_dirs:
        warm_root_str = _base._win_long_path(workspace / rel)
        if not os.path.isdir(warm_root_str) or _base._is_link_or_junction(warm_root_str):
            raise ValueError(f"Warm build directory is missing or a symlink: {rel.as_posix()}")
    if not _sentinels_present(workspace, warm_sentinels):
        raise ValueError(f"Warm build sentinel is missing or a symlink: {', '.join(warm_sentinels)}")

    present = [rel.as_posix() for rel in _expand_patterns(workspace, patterns)]
    if not present:
        raise ValueError(f"No cached paths exist to stamp warm tree for bucket {bucket!r}")

    stamp_path = _warm_stamp_path(workspace, warm_dirs, bucket)
    staging = (workspace / warm_dirs[0]) / f"{WARM_STAMP_PREFIX}{bucket}.tmp.{os.getpid()}"
    payload = {
        "state": "complete",
        "bucket": bucket,
        "scope": warm_scope,
        "key": normalized_key,
        "sub_key": sub_key.strip(),
        "warm_dirs": [rel.as_posix() for rel in warm_dirs],
        "present_paths": present,
    }
    try:
        with open(_base._win_long_path(staging), "w", encoding="utf-8") as stream:
            json.dump(payload, stream, indent=2, sort_keys=True)
            stream.write("\n")
        _base._replace_with_retry(staging, stamp_path)
    except Exception:
        _base._rmtree_force(staging)
        raise
    print(
        f"Local Apple cache ({bucket}) warm tree stamped: {len(present)} path(s) "
        f"across {len(warm_dirs)} warm dir(s) ({warm_scope})."
    )
    return True


def restore_cache(
    *,
    bucket: str,
    key: str,
    patterns: list[str],
    workspace: Path,
    cache_root: Path,
    cold: bool,
    env: dict[str, str],
    warm_dirs: list[Path] | None = None,
    warm_scope: str = "",
    warm_sentinels: list[str] | None = None,
    sub_key: str = "",
    sub_clear_patterns: list[str] | None = None,
) -> bool:
    normalized_key = _base._normalize_key(key)
    if cold:
        if warm_dirs:
            _clear_warm_dirs(workspace, warm_dirs)
        print(f"Local Apple cache ({bucket}): skipping restore for cold build.")
        _base._write_github_output(env, "cache-hit", "false")
        return False

    if warm_dirs and _try_warm_restore(
        bucket=bucket,
        normalized_key=normalized_key,
        patterns=patterns,
        workspace=workspace,
        cache_root=cache_root,
        warm_dirs=warm_dirs,
        warm_scope=warm_scope,
        warm_sentinels=warm_sentinels or [],
        sub_key=sub_key.strip(),
        sub_clear_patterns=sub_clear_patterns or [],
        env=env,
    ):
        return True

    entry = cache_root / STORE_SUBDIR / bucket / _base._entry_digest(normalized_key)
    marker = entry / COMPLETE_MARKER
    payload = entry / PAYLOAD_DIR
    if not marker.is_file() or not payload.is_dir():
        print(f"Local Apple cache ({bucket}) miss: {entry}")
        _base._write_github_output(env, "cache-hit", "false")
        return False

    try:
        stored_key = marker.read_text(encoding="utf-8").strip()
    except (OSError, UnicodeDecodeError):
        print(f"Local Apple cache ({bucket}) unreadable marker at {entry}; treating as miss.")
        _base._write_github_output(env, "cache-hit", "false")
        return False
    if stored_key != normalized_key:
        print(f"Local Apple cache ({bucket}) key mismatch at {entry}; treating as miss.")
        _base._write_github_output(env, "cache-hit", "false")
        return False

    started = time.monotonic()
    restored = 0
    for rel in _expand_patterns(payload, patterns):
        _base._validate_relative_paths(workspace, [rel.as_posix()])
        if _base._copy_entry(payload / rel, workspace / rel, env):
            restored += 1

    if restored == 0:
        print(f"Local Apple cache ({bucket}) entry at {entry} had no matching paths; treating as miss.")
        _base._write_github_output(env, "cache-hit", "false")
        return False

    try:
        os.utime(marker, None)
    except OSError:
        pass
    elapsed = time.monotonic() - started
    print(f"Local Apple cache ({bucket}) hit: restored {restored} path(s) from {entry} in {elapsed:.1f}s.")
    _base._write_github_output(env, "cache-hit", "true")
    return True


def save_cache(
    *,
    bucket: str,
    key: str,
    patterns: list[str],
    workspace: Path,
    cache_root: Path,
    keep: int,
    env: dict[str, str],
) -> bool:
    normalized_key = _base._normalize_key(key)
    bucket_dir = cache_root / STORE_SUBDIR / bucket
    bucket_dir.mkdir(parents=True, exist_ok=True)
    entry = bucket_dir / _base._entry_digest(normalized_key)
    staging = bucket_dir / f".s-{os.getpid()}"
    old = bucket_dir / f".o-{os.getpid()}"

    _base._rmtree_force(staging)
    _base._rmtree_force(old)
    (staging / PAYLOAD_DIR).mkdir(parents=True, exist_ok=True)

    started = time.monotonic()
    saved = 0
    try:
        for rel in _expand_patterns(workspace, patterns):
            if _base._copy_entry(workspace / rel, staging / PAYLOAD_DIR / rel, env):
                saved += 1
        if saved == 0:
            print(f"Local Apple cache ({bucket}): no paths existed to save; skipping.")
            _base._rmtree_force(staging)
            return False
        (staging / COMPLETE_MARKER).write_text(f"{normalized_key}\n", encoding="utf-8")
        if entry.exists() or entry.is_symlink():
            _base._replace_with_retry(entry, old)
        _base._replace_with_retry(staging, entry)
    except Exception:
        _base._rmtree_force(staging)
        if (old.exists() or old.is_symlink()) and not (entry.exists() or entry.is_symlink()):
            try:
                _base._replace_with_retry(old, entry)
            except OSError:
                pass
        raise
    finally:
        _base._rmtree_force(old)

    _base._prune_bucket(bucket_dir, keep=keep)
    elapsed = time.monotonic() - started
    print(f"Local Apple cache ({bucket}) saved {saved} path(s) to {entry} in {elapsed:.1f}s.")
    return True


def main(argv: list[str] | None = None, env: dict[str, str] | None = None) -> int:
    env_map = os.environ if env is None else env
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("restore", "save", "stamp"))
    parser.add_argument("--bucket", required=True)
    parser.add_argument("--key", required=True)
    parser.add_argument("--path", action="append", default=[], dest="paths")
    parser.add_argument("--paths-env", default="")
    parser.add_argument("--cold", default="false")
    parser.add_argument("--keep", type=int, default=DEFAULT_KEEP)
    parser.add_argument("--workspace", default="")
    parser.add_argument("--warm-dir", action="append", default=[], dest="warm_dirs")
    parser.add_argument("--warm-scope", default="")
    parser.add_argument("--warm-sentinel", action="append", default=[], dest="warm_sentinels")
    parser.add_argument("--sub-key", default="")
    parser.add_argument("--sub-clear", action="append", default=[], dest="sub_clears")
    args = parser.parse_args(argv)

    try:
        bucket = _base._validate_bucket(args.bucket)
        workspace = Path(args.workspace).resolve() if args.workspace else Path.cwd().resolve()
        raw_paths = list(args.paths)
        if args.paths_env:
            raw_paths.extend(env_map.get(args.paths_env, "").splitlines())
        patterns = _validate_relative_patterns(raw_paths)
        if args.keep < 1:
            raise ValueError("--keep must be at least 1")

        warm_dirs: list[Path] = []
        warm_scope = ""
        if args.warm_dirs or args.warm_scope:
            if not (args.warm_dirs and args.warm_scope):
                raise ValueError("--warm-dir and --warm-scope must be passed together")
            warm_dirs = _validate_warm_dirs(workspace, args.warm_dirs)
            warm_scope = _base._validate_warm_scope(args.warm_scope)
        warm_sentinels = _validate_sentinels(args.warm_sentinels)
        sub_clears = _validate_relative_patterns(args.sub_clears) if args.sub_clears else []

        if args.action == "stamp":
            if not warm_dirs:
                raise ValueError("stamp requires --warm-dir and --warm-scope")
            stamp_warm_tree(
                bucket=bucket,
                key=args.key,
                patterns=patterns,
                workspace=workspace,
                warm_dirs=warm_dirs,
                warm_scope=warm_scope,
                warm_sentinels=warm_sentinels,
                sub_key=args.sub_key,
            )
            return 0

        cache_root = _require_local_cache_root(env_map)
        if args.action == "restore":
            restore_cache(
                bucket=bucket,
                key=args.key,
                patterns=patterns,
                workspace=workspace,
                cache_root=cache_root,
                cold=_base._parse_bool(args.cold),
                env=env_map,
                warm_dirs=warm_dirs,
                warm_scope=warm_scope,
                warm_sentinels=warm_sentinels,
                sub_key=args.sub_key,
                sub_clear_patterns=sub_clears,
            )
        else:
            save_cache(
                bucket=bucket,
                key=args.key,
                patterns=patterns,
                workspace=workspace,
                cache_root=cache_root,
                keep=args.keep,
                env=env_map,
            )
        return 0
    except Exception as exc:
        print(f"::error::{exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
