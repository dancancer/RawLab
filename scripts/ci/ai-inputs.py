#!/usr/bin/env python3
"""Locate or restore the pinned noncommercial model package and fetch the desktop runtime."""
from __future__ import annotations

import argparse
import contextlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import stat
import sys
import tempfile
import time
import zipfile

try:
    import fcntl
except ImportError:  # pragma: no cover - Windows
    fcntl = None

V2_MACOS_MANIFEST = "01f7402acd3d4e40e707257a904fd24e8753d46fba9b59deba83476a4efbe0b4"
V2_WINDOWS_MANIFEST = "2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a"
MANIFEST = V2_MACOS_MANIFEST
MANIFEST_WINDOWS = V2_WINDOWS_MANIFEST
ORT_VERSION = "1.23.2"
ORT_PACKAGE = {
    "url": f"https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/{ORT_VERSION}/microsoft.ml.onnxruntime.{ORT_VERSION}.nupkg",
    "archiveName": f"microsoft.ml.onnxruntime.{ORT_VERSION}.nupkg",
    "archiveSha256": "25fe172f7fcdf34f2b5b02c8b997f6b88abc282956849d4af4335af23d0c4e4a",
    "archiveBytes": 123371574,
}
ORT_NUGET_RID = {"arm64": "osx-arm64", "x86_64": "osx-x64"}
ORT_LIBRARY = {"arm64": "d306d2bc768540766c7ed8a1e0ff05d2870c77a934ebeee4a7bafa1b732ef299",
               "x86_64": "8c9c78de65ea3786f987c0d980e9c1b13a3a5fbc6b3e2965ba05b450e6e4c054"}

REPO_ROOT = Path(__file__).resolve().parents[2]
CATALOG_PATH = REPO_ROOT / "Shared" / "ai-models" / "catalog.json"
REPLAY_DESCRIPTION_PATH = Path(__file__).resolve().with_name("ai-replay-tensors.json")
MODEL_ARCHIVE_PLATFORM = "macos-arm64"
STALE_STAGE_SECONDS = 24 * 60 * 60
UNUSED_CACHE_SECONDS = 7 * 24 * 60 * 60
_MANIFEST_DIR_RE = re.compile(r"^[0-9a-f]{64}$")
_ORT_VERSION_DIR_RE = re.compile(r"^[0-9]+(?:\.[0-9]+)*$")
_ORT_RUNTIME_DIR_RE = re.compile(r"^onnxruntime-osx-(?:arm64|x86_64)-[0-9]+(?:\.[0-9]+)*$")


def _load_helper(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Cannot load helper module from {path}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


_PREPARE = _load_helper("rawlab_assets_prepare", REPO_ROOT / "scripts" / "assets" / "prepare.py")
_PACKAGE = _load_helper("rawlab_package_ai_models", REPO_ROOT / "scripts" / "assets" / "package_ai_models.py")


def digest(path):
    return _PREPARE.sha256_file(path)[0]


def _expected_manifest_and_platform(platform: str) -> tuple[str, str, bool]:
    """Return (expected_manifest_sha256, catalog_platform_key, is_v2_default)."""
    if MANIFEST == V2_MACOS_MANIFEST:
        if platform == "windows":
            return MANIFEST_WINDOWS, "windows-x64", True
        return MANIFEST, "macos-arm64", True
    return MANIFEST, MODEL_ARCHIVE_PLATFORM, False


def _load_archive_descriptions(
    catalog_path: Path,
    replay_path: Path,
    *,
    platform: str = "macos",
) -> tuple[dict, dict | None, str, str]:
    expected_manifest, platform_key, is_v2_default = _expected_manifest_and_platform(platform)
    catalog = json.loads(catalog_path.read_text(encoding="utf-8"))
    if not isinstance(catalog, dict) or catalog.get("schemaVersion") != 1:
        raise ValueError(f"Unsupported AI model catalog schema: {catalog_path}")
    platforms = catalog.get("platforms")
    if not isinstance(platforms, dict) or not isinstance(platforms.get(platform_key), dict):
        raise ValueError(f"Missing {platform_key} description in {catalog_path}")
    model_desc = platforms[platform_key]
    if model_desc.get("manifestSha256") != expected_manifest:
        raise ValueError(f"Model catalog manifest SHA-256 mismatch: expected {expected_manifest}")
    if is_v2_default:
        return model_desc, None, expected_manifest, platform_key
    replay_desc = json.loads(replay_path.read_text(encoding="utf-8"))
    if not isinstance(replay_desc, dict):
        raise ValueError(f"Unsupported AI replay tensor description: {replay_path}")
    if replay_desc.get("manifestSha256") != expected_manifest:
        raise ValueError(f"Replay description manifest SHA-256 mismatch: expected {expected_manifest}")
    return model_desc, replay_desc, expected_manifest, platform_key


def _require_archive_fields(description: dict) -> tuple[str, str, str, int, list[dict]]:
    url = description.get("url")
    archive_name = description.get("archiveName")
    archive_sha = description.get("archiveSha256")
    archive_bytes = description.get("archiveBytes")
    entries = description.get("entries")
    if not isinstance(url, str) or not url.strip():
        raise ValueError("Archive description is missing a download URL")
    if (not isinstance(archive_name, str) or not archive_name
            or "/" in archive_name or "\\" in archive_name or Path(archive_name).name != archive_name):
        raise ValueError(f"Invalid archive filename in description: {archive_name!r}")
    if not isinstance(archive_sha, str) or _PACKAGE._SHA256_RE.fullmatch(archive_sha) is None:
        raise ValueError("Archive description has an invalid SHA-256")
    if type(archive_bytes) is not int or archive_bytes < 0:
        raise ValueError("Archive description has an invalid byte size")
    if not isinstance(entries, list):
        raise ValueError("Archive description has no member list")
    return url, archive_name, archive_sha, archive_bytes, entries


def _verify_extracted_tree(
    tree_dir: Path,
    model_desc: dict,
    replay_desc: dict | None,
    *,
    expected_manifest: str,
    platform_key: str,
) -> None:
    expected_files: dict[str, dict] = {}
    descriptions = (model_desc,) if replay_desc is None else (model_desc, replay_desc)
    for description in descriptions:
        for entry in description["entries"]:
            if entry.get("kind") == "file":
                rel = entry["path"]
                if rel in expected_files:
                    raise ValueError(f"Duplicate file path across archive descriptions: {rel}")
                expected_files[rel] = entry

    extracted_files, _ = _PACKAGE._walk_model_tree(tree_dir)
    missing = sorted(set(expected_files) - set(extracted_files))
    if missing:
        raise ValueError(f"Extracted package is missing file: {missing[0]}")
    unexpected = sorted(set(extracted_files) - set(expected_files))
    if unexpected:
        raise ValueError(f"Extracted package contains unexpected file: {unexpected[0]}")
    for rel, entry in expected_files.items():
        if not _PREPARE.file_matches(tree_dir / rel, entry["sha256"], entry["bytes"]):
            raise ValueError(f"Extracted file failed verification: {rel}")
    _PACKAGE.validate_model_tree(tree_dir, platform_key, source_package=(replay_desc is not None))
    if digest(tree_dir / "manifest.json") != expected_manifest:
        raise ValueError(f"Extracted manifest SHA-256 mismatch; expected {expected_manifest}")


def restore_model_package(
    model_dir: Path,
    *,
    catalog_path: Path | None = None,
    replay_path: Path | None = None,
    platform: str = "macos",
) -> None:
    model_desc, replay_desc, expected_manifest, platform_key = _load_archive_descriptions(
        CATALOG_PATH if catalog_path is None else catalog_path,
        REPLAY_DESCRIPTION_PATH if replay_path is None else replay_path,
        platform=platform,
    )
    specs = (
        ((model_desc, _PACKAGE.verify_model_archive),)
        if replay_desc is None
        else (
            (model_desc, _PACKAGE.verify_model_archive),
            (replay_desc, _PACKAGE.verify_replay_archive),
        )
    )
    seen_paths: set[str] = set()
    for desc, _ in specs:
        _, _, _, _, entries = _require_archive_fields(desc)
        for entry in entries:
            if not isinstance(entry, dict) or not isinstance(entry.get("path"), str):
                raise ValueError("Archive description has an invalid member entry")
            if entry["path"] in seen_paths:
                raise ValueError(f"Overlapping archive entry across descriptions: {entry['path']}")
            seen_paths.add(entry["path"])

    models_root = model_dir.parent.parent
    models_root.mkdir(parents=True, exist_ok=True)
    with _directory_lock(models_root / ".lock", exclusive=False, blocking=True):
        model_dir.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix=".stage-", dir=model_dir.parent) as stage_root_str:
            stage_root = Path(stage_root_str)
            downloads_dir = stage_root / "downloads"
            tree_dir = stage_root / "tree"
            downloads_dir.mkdir()
            tree_dir.mkdir()
            for desc, verifier in specs:
                url, archive_name, archive_sha, archive_bytes, _ = _require_archive_fields(desc)
                archive_path = downloads_dir / archive_name
                _PREPARE.download_with_retry(url, archive_path, archive_sha, archive_bytes)
                verifier(archive_path, desc)
                _PREPARE._safe_extract_tar_gz(archive_path, tree_dir)
            _verify_extracted_tree(
                tree_dir,
                model_desc,
                replay_desc,
                expected_manifest=expected_manifest,
                platform_key=platform_key,
            )
            tree_dir.rename(model_dir)


def _extract_ort_nuget_package(archive_path: Path, tree_dir: Path, arch: str) -> None:
    rid = ORT_NUGET_RID[arch]
    dylib_name = f"libonnxruntime.{ORT_VERSION}.dylib"
    required_files = {
        f"runtimes/{rid}/native/libonnxruntime.dylib": Path("lib") / dylib_name,
        "LICENSE": Path("LICENSE"),
        "ThirdPartyNotices.txt": Path("ThirdPartyNotices.txt"),
    }
    include_prefix = "build/native/include/"
    tree_resolved = tree_dir.resolve()
    extracted_targets: set[Path] = set()
    found_required: set[str] = set()

    with zipfile.ZipFile(archive_path) as bundle:
        for info in bundle.infolist():
            name = info.filename
            if name in required_files:
                if info.is_dir():
                    raise ValueError(f"ONNX Runtime package entry is a directory: {name}")
                dest_rel = required_files[name]
                found_required.add(name)
            elif name.startswith(include_prefix):
                rel = name[len(include_prefix):]
                if not rel or info.is_dir():
                    continue
                dest_rel = Path("include") / rel
            else:
                continue

            if stat.S_ISLNK(info.external_attr >> 16):
                raise ValueError(f"Refusing symlink member in ONNX Runtime package: {name}")
            if "\\" in name or dest_rel.is_absolute() or ".." in dest_rel.parts:
                raise ValueError(f"Refusing unsafe path in ONNX Runtime package: {name}")
            dest = (tree_resolved / dest_rel).resolve()
            if dest == tree_resolved or tree_resolved not in dest.parents:
                raise ValueError(f"ONNX Runtime package path escapes extraction root: {name}")
            if dest in extracted_targets:
                raise ValueError(f"Duplicate extracted path in ONNX Runtime package: {name}")
            extracted_targets.add(dest)
            dest.parent.mkdir(parents=True, exist_ok=True)
            with bundle.open(info, "r") as src, dest.open("wb") as dst:
                shutil.copyfileobj(src, dst, length=1024 * 1024)

    missing = sorted(set(required_files) - found_required)
    if missing:
        raise ValueError(f"ONNX Runtime package is missing required file: {missing[0]}")
    if not (tree_dir / "include/onnxruntime_cxx_api.h").is_file():
        raise ValueError("ONNX Runtime package is missing required header: include/onnxruntime_cxx_api.h")

    dylib_path = tree_dir / "lib" / dylib_name
    os.chmod(dylib_path, 0o755)
    (tree_dir / "lib/libonnxruntime.dylib").symlink_to(dylib_name)
    (tree_dir / "VERSION_NUMBER").write_text(f"{ORT_VERSION}\n", encoding="utf-8")


@contextlib.contextmanager
def _directory_lock(lock_path: Path, *, exclusive: bool, blocking: bool):
    if fcntl is None:
        yield True
        return
    if lock_path.is_symlink() or lock_path.is_dir():
        if blocking:
            raise OSError(f"Refusing unsafe lock path: {lock_path}")
        yield False
        return
    flags = os.O_CREAT | os.O_RDWR
    if hasattr(os, "O_NOFOLLOW"):
        flags |= os.O_NOFOLLOW
    try:
        fd = os.open(lock_path, flags, 0o644)
    except OSError:
        if blocking:
            raise
        yield False
        return
    mode = fcntl.LOCK_EX if exclusive else fcntl.LOCK_SH
    if not blocking:
        mode |= fcntl.LOCK_NB
    try:
        try:
            fcntl.flock(fd, mode)
        except OSError:
            if blocking:
                raise
            yield False
            return
        try:
            yield True
        finally:
            try:
                fcntl.flock(fd, fcntl.LOCK_UN)
            except OSError:
                pass
    finally:
        os.close(fd)


def _has_lock_marker(path: Path) -> bool:
    return (
        os.path.lexists(path.with_name(f"{path.name}.lock"))
        or os.path.lexists(path / ".lock")
    )


def _latest_mtime(path: Path) -> float:
    newest = os.lstat(path).st_mtime
    for root, dirs, files in os.walk(path, followlinks=False):
        root_path = Path(root)
        for name in (*dirs, *files):
            try:
                mtime = os.lstat(root_path / name).st_mtime
            except OSError:
                continue
            if mtime > newest:
                newest = mtime
    return newest


def _remove_pruned_dir(path: Path, removed: list[Path]) -> None:
    try:
        shutil.rmtree(path)
    except OSError as exc:
        print(f"warning: could not prune {path}: {exc}", file=sys.stderr)
        return
    removed.append(path)


def _is_stale_stage(stage: Path, now: float, max_stage_age_seconds: float) -> bool:
    if stage.is_symlink() or not stage.is_dir() or _has_lock_marker(stage):
        return False
    try:
        return (now - _latest_mtime(stage)) > max_stage_age_seconds
    except OSError:
        return False


def _prune_version_dir(
    entry: Path,
    *,
    keep: bool,
    now: float,
    max_stage_age_seconds: float,
    max_unused_age_seconds: float,
    removed: list[Path],
) -> None:
    if entry.is_symlink() or not entry.is_dir():
        return
    if os.path.lexists(entry.with_name(f"{entry.name}.lock")):
        return
    has_live_stage = False
    stale_stages: list[Path] = []
    try:
        children = list(entry.iterdir())
    except OSError:
        return
    for child in children:
        if not child.name.startswith(".stage-"):
            continue
        if _is_stale_stage(child, now, max_stage_age_seconds):
            stale_stages.append(child)
        else:
            has_live_stage = True
    if not keep and not has_live_stage:
        try:
            if (now - _latest_mtime(entry)) > max_unused_age_seconds:
                _remove_pruned_dir(entry, removed)
                return
        except OSError:
            return
    for stage in stale_stages:
        _remove_pruned_dir(stage, removed)


def _prune_root_stages(root: Path, now: float, max_stage_age_seconds: float, removed: list[Path]) -> None:
    try:
        children = list(root.iterdir())
    except OSError:
        return
    for child in children:
        if child.name.startswith(".stage-") and _is_stale_stage(child, now, max_stage_age_seconds):
            _remove_pruned_dir(child, removed)


def _prune_ort_runtimes(
    version_dir: Path,
    *,
    keep_ort_runtime: str,
    now: float,
    max_unused_age_seconds: float,
    removed: list[Path],
) -> None:
    try:
        children = list(version_dir.iterdir())
    except OSError:
        return
    for child in children:
        if child.name == keep_ort_runtime or not _ORT_RUNTIME_DIR_RE.fullmatch(child.name):
            continue
        if child.is_symlink() or not child.is_dir() or _has_lock_marker(child):
            continue
        try:
            if (now - _latest_mtime(child)) > max_unused_age_seconds:
                _remove_pruned_dir(child, removed)
        except OSError:
            continue


def prune_ai_cache(
    cache: Path,
    *,
    keep_manifest: str,
    keep_ort_version: str | None = None,
    keep_ort_runtime: str | None = None,
    max_stage_age_seconds: float = STALE_STAGE_SECONDS,
    max_unused_age_seconds: float = UNUSED_CACHE_SECONDS,
    now: float | None = None,
) -> list[Path]:
    """Safely prune stale .stage-* leftovers and unused old version directories."""
    current_time = time.time() if now is None else now
    removed: list[Path] = []
    if cache.is_symlink() or not cache.is_dir():
        return removed

    models_root = cache / "ai-models"
    if not models_root.is_symlink() and models_root.is_dir():
        with _directory_lock(models_root / ".lock", exclusive=True, blocking=False) as locked:
            if locked:
                _prune_root_stages(models_root, current_time, max_stage_age_seconds, removed)
                try:
                    model_entries = list(models_root.iterdir())
                except OSError:
                    model_entries = []
                for entry in model_entries:
                    if entry.name == keep_manifest:
                        _prune_version_dir(
                            entry,
                            keep=True,
                            now=current_time,
                            max_stage_age_seconds=max_stage_age_seconds,
                            max_unused_age_seconds=max_unused_age_seconds,
                            removed=removed,
                        )
                    elif _MANIFEST_DIR_RE.fullmatch(entry.name):
                        _prune_version_dir(
                            entry,
                            keep=False,
                            now=current_time,
                            max_stage_age_seconds=max_stage_age_seconds,
                            max_unused_age_seconds=max_unused_age_seconds,
                            removed=removed,
                        )

    ort_root = cache / "onnxruntime"
    if keep_ort_version is not None and not ort_root.is_symlink() and ort_root.is_dir():
        with _directory_lock(ort_root / ".lock", exclusive=True, blocking=False) as locked:
            if locked:
                _prune_root_stages(ort_root, current_time, max_stage_age_seconds, removed)
                try:
                    ort_entries = list(ort_root.iterdir())
                except OSError:
                    ort_entries = []
                for entry in ort_entries:
                    if entry.name == keep_ort_version:
                        _prune_version_dir(
                            entry,
                            keep=True,
                            now=current_time,
                            max_stage_age_seconds=max_stage_age_seconds,
                            max_unused_age_seconds=max_unused_age_seconds,
                            removed=removed,
                        )
                        if keep_ort_runtime is not None and not entry.is_symlink() and entry.is_dir():
                            if not os.path.lexists(entry.with_name(f"{entry.name}.lock")):
                                _prune_ort_runtimes(
                                    entry,
                                    keep_ort_runtime=keep_ort_runtime,
                                    now=current_time,
                                    max_unused_age_seconds=max_unused_age_seconds,
                                    removed=removed,
                                )
                    elif _ORT_VERSION_DIR_RE.fullmatch(entry.name):
                        _prune_version_dir(
                            entry,
                            keep=False,
                            now=current_time,
                            max_stage_age_seconds=max_stage_age_seconds,
                            max_unused_age_seconds=max_unused_age_seconds,
                            removed=removed,
                        )
    return removed


def _is_local_slot_cache(cache: Path) -> bool:
    local_cache = os.environ.get("RAWLAB_LOCAL_CACHE")
    if not local_cache or not Path(local_cache).is_absolute():
        return False
    local_root = Path(local_cache).resolve()
    if local_root == local_root.parent:
        return False
    return cache.resolve() == (local_root / "ai").resolve()


def _touch_dir(path: Path) -> None:
    try:
        os.utime(path, None)
    except OSError:
        pass


def restore_ort_runtime(runtime: Path, arch: str) -> None:
    ort_root = runtime.parent.parent
    ort_root.mkdir(parents=True, exist_ok=True)
    with _directory_lock(ort_root / ".lock", exclusive=False, blocking=True):
        runtime.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix=".stage-", dir=runtime.parent) as stage_root_str:
            stage_root = Path(stage_root_str)
            archive_path = stage_root / ORT_PACKAGE["archiveName"]
            tree_dir = stage_root / "tree"
            tree_dir.mkdir()
            _PREPARE.download_with_retry(
                ORT_PACKAGE["url"],
                archive_path,
                ORT_PACKAGE["archiveSha256"],
                ORT_PACKAGE["archiveBytes"],
            )
            _extract_ort_nuget_package(archive_path, tree_dir, arch)
            if not _PREPARE.file_matches(tree_dir / f"lib/libonnxruntime.{ORT_VERSION}.dylib", ORT_LIBRARY[arch]):
                raise ValueError("ONNX Runtime library SHA-256 mismatch")
            tree_dir.rename(runtime)


def main(argv: list[str] | None = None):
    parser = argparse.ArgumentParser()
    parser.add_argument("--platform", choices=("macos", "windows"), required=True)
    parser.add_argument("--arch", choices=("arm64", "x86_64"), required=True)
    args = parser.parse_args(argv)
    expected_manifest, _, _ = _expected_manifest_and_platform(args.platform)
    cache = Path(os.environ.get("RAWLAB_AI_SHARED_CACHE", Path.home() / ".cache/rawlab-ci"))
    explicit_model_dir = os.environ.get("RAWLAB_DUALDN_MODEL_DIR")
    if explicit_model_dir is not None:
        model = Path(explicit_model_dir)
    else:
        model = cache / "ai-models" / expected_manifest / "complete"
        if not model.exists() and not model.is_symlink():
            restore_model_package(model, platform=args.platform)
    if not (model / "manifest.json").is_file() or digest(model / "manifest.json") != expected_manifest:
        raise ValueError(f"Provision the licensed DualDn/Restormer package at {model}; expected manifest SHA-256 {expected_manifest}")
    manifest = json.loads((model / "manifest.json").read_text())
    if "blind_rgb" not in manifest:
        raise ValueError("The CI model must include the generic RGB denoiser")
    is_v2 = manifest.get("protocol") == _PACKAGE.V2_PROTOCOL
    if explicit_model_dir is None:
        _touch_dir(model.parent)
    values = {"RAWLAB_DUALDN": "1", "RAWLAB_DUALDN_MODEL_DIR": str(model.resolve()), "RAWLAB_DUALDN_MANIFEST_SHA256": expected_manifest}
    ort_name: str | None = None
    if args.platform == "macos":
        required_bundles = _PACKAGE.V2_COREML_BUNDLES if is_v2 else _PACKAGE.COREML_BUNDLES
        for name in required_bundles:
            if not (model / name).is_dir():
                raise ValueError(f"Missing Core ML release model: {name}")
        ort_name = f"onnxruntime-osx-{args.arch}-{ORT_VERSION}"
        runtime = cache / "onnxruntime" / ORT_VERSION / ort_name
        if not runtime.exists() and not runtime.is_symlink():
            restore_ort_runtime(runtime, args.arch)
        if not _PREPARE.file_matches(runtime / f"lib/libonnxruntime.{ORT_VERSION}.dylib", ORT_LIBRARY[args.arch]):
            raise ValueError("Cached ONNX Runtime library SHA-256 mismatch")
        _touch_dir(runtime)
        _touch_dir(runtime.parent)
        values["RAWLAB_ONNXRUNTIME_ROOT"] = str(runtime.resolve())
    elif is_v2:
        for name in _PACKAGE.V2_ONNX_FILES:
            if not (model / name).is_file():
                raise ValueError(f"Missing ONNX release model: {name}")
    if _is_local_slot_cache(cache):
        prune_ai_cache(
            cache,
            keep_manifest=expected_manifest,
            keep_ort_version=ORT_VERSION if args.platform == "macos" else None,
            keep_ort_runtime=ort_name,
        )
    output = os.environ.get("GITHUB_ENV")
    if output:
        with open(output, "a", encoding="utf-8") as stream:
            for key, value in values.items():
                if "\n" in value or "\r" in value:
                    raise ValueError("Invalid environment path")
                stream.write(f"{key}={value}\n")
    else:
        print(json.dumps(values, indent=2))


if __name__ == "__main__":
    main()
