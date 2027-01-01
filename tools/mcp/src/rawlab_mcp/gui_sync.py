from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
from typing import Any, Awaitable, Callable

from . import catalog
from .errors import AdapterError


# 没写版本的新预设按新照片的版本存，与核心 gui_store.cpp 一致。
NEW_PHOTO_PROCESSING_VERSION = 5
BUNDLED_TRANSFER_SPEC_PATH = Path(__file__).resolve().with_name("transfer_spec.json")


def _discover_repo_spec_path() -> Path | None:
    env_repo = os.environ.get("RAWLAB_REPO")
    candidates: list[Path] = []
    if env_repo:
        candidates.append(Path(env_repo))
    here = Path(__file__).resolve()
    if len(here.parents) >= 5:
        candidates.append(here.parents[4])
    for candidate in candidates:
        spec_file = candidate / "Shared" / "specs" / "adjustment-fields-v1.json"
        if spec_file.is_file():
            return spec_file
    return None


def _load_transfer_spec() -> dict[str, dict[str, Any]]:
    repo_spec = _discover_repo_spec_path()
    if repo_spec is not None:
        raw = json.loads(repo_spec.read_text(encoding="utf-8"))
        fields: dict[str, dict[str, Any]] = {}
        for entry in raw.get("fields", []):
            proto = entry.get("protocol", {})
            if proto.get("transferable"):
                fields[entry["field_id"]] = {
                    "value_type": proto["value_type"],
                    "nullable": bool(proto["nullable"]),
                    "min": proto["min"],
                    "max": proto["max"],
                    "exclusive_min": bool(proto.get("exclusive_min", False)),
                    "exclusive_max": bool(proto.get("exclusive_max", False)),
                    "non_empty": bool(proto.get("non_empty", False)),
                    "allowed_values": proto.get("allowed_values"),
                    "object_keys": proto.get("object_keys"),
                    "optional_keys": proto.get("optional_keys"),
                    "hdr_only": bool(proto.get("hdr_only", False)),
                    "sub_fields": proto.get("sub_fields"),
                }
        return fields
    bundled = json.loads(BUNDLED_TRANSFER_SPEC_PATH.read_text(encoding="utf-8"))
    return bundled["fields"]


_TRANSFER_FIELDS: dict[str, dict[str, Any]] = _load_transfer_spec()


def transfer_field_specs() -> dict[str, dict[str, Any]]:
    """Return a shallow copy of the spec-backed SDR/HDR transfer field map."""
    return dict(_TRANSFER_FIELDS)


def resolve_controlled_subpath(data_dir: Path, subdir: str, filename: str) -> Path:
    if not subdir or "/" in subdir or "\\" in subdir or subdir in (".", ".."):
        raise AdapterError("Invalid controlled subdirectory")
    if not filename or "/" in filename or "\\" in filename or filename in (".", ".."):
        raise AdapterError("Invalid controlled filename")

    canonical_root = Path(os.path.realpath(data_dir))
    if canonical_root.exists() and not canonical_root.is_dir():
        raise AdapterError("Controlled data_dir must be a directory")

    target_dir = canonical_root / subdir
    if os.path.lexists(target_dir):
        if target_dir.is_symlink():
            raise AdapterError(f"Controlled directory '{subdir}' cannot be a symbolic link")
        if not target_dir.is_dir():
            raise AdapterError(f"Controlled directory '{subdir}' is not a directory")
        if Path(os.path.realpath(target_dir)) != canonical_root / subdir:
            raise AdapterError(f"Controlled directory '{subdir}' escaped data_dir")

    target_file = target_dir / filename
    if os.path.lexists(target_file):
        if target_file.is_symlink():
            raise AdapterError(f"Controlled store '{filename}' cannot be a symbolic link")
        if not target_file.is_file():
            raise AdapterError(f"Controlled store '{filename}' is not a regular file")
        if Path(os.path.realpath(target_file)) != canonical_root / subdir / filename:
            raise AdapterError(f"Controlled store '{filename}' escaped data_dir")

    return target_file


def _build_save_preset_request(
    *,
    data_dir: Path,
    name: str,
    values: dict[str, Any],
    is_raw: bool | None = None,
    processing_version: int = NEW_PHOTO_PROCESSING_VERSION,
    overwrite: bool = False,
    recipe_context: dict[str, Any] | None = None,
    hdr_processing_version: int | None = None,
) -> dict[str, Any]:
    resolve_controlled_subpath(data_dir, "Presets", "presets.json")
    lock_name = "presets.json.lock" if os.name == "nt" else ".presets.lock"
    resolve_controlled_subpath(data_dir, "Presets", lock_name)
    for store_file in ("presets.db", "presets.db-wal", "presets.db-shm", "presets.db-journal", ".presets.notify"):
        resolve_controlled_subpath(data_dir, "Presets", store_file)
    return {
        "data_dir": str(data_dir),
        "name": name,
        "values": values,
        "is_raw": is_raw,
        "processing_version": processing_version,
        "overwrite": overwrite,
        "recipe_context": recipe_context,
        "hdr_processing_version": hdr_processing_version,
    }


def _validate_edits_controlled_paths(data_dir: Path) -> None:
    resolve_controlled_subpath(data_dir, "Edits", "edits.json")
    lock_name = "edits.json.lock" if os.name == "nt" else ".edits.lock"
    resolve_controlled_subpath(data_dir, "Edits", lock_name)
    for store_file in ("edits.db", "edits.db-wal", "edits.db-shm", "edits.db-journal", ".edits.notify", "edits.properties"):
        resolve_controlled_subpath(data_dir, "Edits", store_file)


VALID_SOURCE_KINDS = ("user", "agent_mcp", "agent_cli", "agent_assistant")


def _validate_provenance_and_snapshot_args(
    *,
    source_kind: str = "agent_mcp",
    source_note: str | None = None,
    source_timestamp_ms: int | None = None,
    auto_snapshot: bool | None = None,
    snapshot_session_id: str | None = None,
    snapshot_name: str | None = None,
) -> dict[str, Any]:
    if not isinstance(source_kind, str) or source_kind not in VALID_SOURCE_KINDS:
        raise AdapterError(
            "source_kind must be one of 'user', 'agent_mcp', 'agent_cli', 'agent_assistant'",
            "invalid_argument",
        )
    out: dict[str, Any] = {"source_kind": source_kind}
    if source_note is not None:
        if not isinstance(source_note, str) or "\x00" in source_note:
            raise AdapterError("source_note must be valid UTF-8 without NUL bytes", "invalid_argument")
        try:
            source_note.encode("utf-8")
        except UnicodeError as exc:
            raise AdapterError("source_note must be valid UTF-8", "invalid_argument") from exc
        if len(source_note) > 512:
            raise AdapterError("source_note must not exceed 512 Unicode characters", "invalid_argument")
        out["source_note"] = source_note
    if source_timestamp_ms is not None:
        if type(source_timestamp_ms) is not int or source_timestamp_ms < 0:
            raise AdapterError("source_timestamp_ms must be a non-negative integer", "invalid_argument")
        out["source_timestamp_ms"] = source_timestamp_ms
    if auto_snapshot is not None:
        if type(auto_snapshot) is not bool:
            raise AdapterError("auto_snapshot must be a boolean", "invalid_argument")
        out["auto_snapshot"] = auto_snapshot
    if snapshot_session_id is not None:
        if not isinstance(snapshot_session_id, str) or not snapshot_session_id or "\x00" in snapshot_session_id:
            raise AdapterError("snapshot_session_id must be a nonempty string", "invalid_argument")
        out["snapshot_session_id"] = snapshot_session_id
    if snapshot_name is not None:
        if not isinstance(snapshot_name, str) or not snapshot_name or "\x00" in snapshot_name:
            raise AdapterError("snapshot_name must be a nonempty string", "invalid_argument")
        out["snapshot_name"] = snapshot_name
    return out


def _build_sync_photo_edit_request(
    *,
    data_dir: Path,
    photo_canonical: Path,
    adjustments: dict[str, Any],
    is_raster: bool,
    film_id: str = "",
    master_recipe_id: str | None = None,
    from_original: bool = False,
    source_kind: str = "agent_mcp",
    source_note: str | None = None,
    source_timestamp_ms: int | None = None,
    auto_snapshot: bool | None = None,
    snapshot_session_id: str | None = None,
    snapshot_name: str | None = None,
) -> dict[str, Any]:
    _validate_edits_controlled_paths(data_dir)
    if type(from_original) is not bool:
        raise AdapterError("from_original must be a boolean", "invalid_argument")
    for candidate_rid in (
        master_recipe_id,
        adjustments.get("recipe_overlay", {}).get("id") if isinstance(adjustments.get("recipe_overlay"), dict) else None,
    ):
        if isinstance(candidate_rid, str) and catalog.is_retired_master_recipe(candidate_rid):
            raise AdapterError(
                f"Master recipe '{candidate_rid}' has been retired and cannot be newly applied",
                "invalid_argument",
            )
    adj_out = dict(adjustments)
    if isinstance(master_recipe_id, str) and master_recipe_id and "recipe_overlay" not in adj_out:
        entry = catalog.find_master_recipe(master_recipe_id)
        if entry is not None:
            explicit_ver = adj_out.get("master_recipe_settings_version")
            target_ver = (
                explicit_ver
                if type(explicit_ver) is int
                else int(entry.get("settingsVersion", 6))
            )
            if target_ver >= 6:
                adj_out["recipe_overlay"] = catalog.master_recipe_overlay(entry)
    prov_fields = _validate_provenance_and_snapshot_args(
        source_kind=source_kind,
        source_note=source_note,
        source_timestamp_ms=source_timestamp_ms,
        auto_snapshot=auto_snapshot,
        snapshot_session_id=snapshot_session_id,
        snapshot_name=snapshot_name,
    )
    req: dict[str, Any] = {
        "data_dir": str(data_dir),
        "photo_path": str(photo_canonical),
        "adjustments": adj_out,
        "is_raster": bool(is_raster),
        "film_id": film_id,
        "master_recipe_id": master_recipe_id,
        **prov_fields,
    }
    if from_original:
        req["from_original"] = True
    return req


def _build_snapshots_list_request(
    *,
    data_dir: Path,
    photo_key: str,
    rendition: str = "",
    platform: str | None = None,
) -> dict[str, Any]:
    _validate_edits_controlled_paths(data_dir)
    payload: dict[str, Any] = {
        "data_dir": str(data_dir),
        "photo_key": photo_key,
        "rendition": rendition,
    }
    if platform is not None:
        payload["platform"] = platform
    return payload


def _build_snapshots_create_request(
    *,
    data_dir: Path,
    photo_key: str,
    rendition: str,
    name: str,
    payload: dict[str, Any],
    schema_version: int = 23,
    snapshot_id: str | None = None,
    platform: str | None = None,
) -> dict[str, Any]:
    _validate_edits_controlled_paths(data_dir)
    req: dict[str, Any] = {
        "data_dir": str(data_dir),
        "photo_key": photo_key,
        "rendition": rendition,
        "name": name,
        "schema_version": schema_version,
        "payload": payload,
    }
    if snapshot_id is not None:
        req["snapshot_id"] = snapshot_id
    if platform is not None:
        req["platform"] = platform
    return req


def _build_snapshots_get_request(
    *,
    data_dir: Path,
    snapshot_id: str,
    platform: str | None = None,
) -> dict[str, Any]:
    _validate_edits_controlled_paths(data_dir)
    req: dict[str, Any] = {
        "data_dir": str(data_dir),
        "snapshot_id": snapshot_id,
    }
    if platform is not None:
        req["platform"] = platform
    return req


def _build_snapshots_rename_request(
    *,
    data_dir: Path,
    snapshot_id: str,
    name: str,
    platform: str | None = None,
) -> dict[str, Any]:
    _validate_edits_controlled_paths(data_dir)
    req: dict[str, Any] = {
        "data_dir": str(data_dir),
        "snapshot_id": snapshot_id,
        "name": name,
    }
    if platform is not None:
        req["platform"] = platform
    return req


def _build_snapshots_delete_request(
    *,
    data_dir: Path,
    snapshot_id: str,
    platform: str | None = None,
) -> dict[str, Any]:
    _validate_edits_controlled_paths(data_dir)
    req: dict[str, Any] = {
        "data_dir": str(data_dir),
        "snapshot_id": snapshot_id,
    }
    if platform is not None:
        req["platform"] = platform
    return req


def _encode_request_json(payload: dict[str, Any]) -> str:
    try:
        return json.dumps(payload, ensure_ascii=False, allow_nan=False)
    except (TypeError, ValueError) as e:
        raise AdapterError(f"Invalid request payload: {e}") from e


def _unwrap_envelope(envelope: Any) -> dict[str, Any]:
    if isinstance(envelope, dict):
        if envelope.get("ok"):
            result = envelope.get("result")
            if isinstance(result, dict):
                return result
            raise AdapterError("CLI returned malformed result", "processing_error")
        err = envelope.get("error") or {}
        raise AdapterError(
            str(err.get("message") or "CLI store error"),
            str(err.get("code") or "processing_error"),
            err.get("status"),
        )
    if getattr(envelope, "ok", False):
        result = getattr(envelope, "result", None)
        if isinstance(result, dict):
            return result
        raise AdapterError("CLI returned malformed result", "processing_error")
    err_obj = getattr(envelope, "error", None)
    if err_obj is not None:
        raise AdapterError(err_obj.message, err_obj.code, err_obj.status)
    raise AdapterError("CLI returned unknown error", "processing_error")


def _resolve_default_cli() -> str:
    env_cli = os.environ.get("RAWLAB_MCP_CLI")
    if env_cli:
        raw_path = Path(env_cli)
        if not raw_path.is_absolute():
            raise AdapterError("RAWLAB_MCP_CLI must be an absolute path", "processing_error")
    else:
        found = shutil.which("sony2fuji.exe" if os.name == "nt" else "sony2fuji")
        if not found:
            raise AdapterError(
                "sony2fuji CLI executable not found; set RAWLAB_MCP_CLI or pass cli_runner",
                "processing_error",
            )
        raw_path = Path(found)
    try:
        cli_path = raw_path.resolve(strict=True)
    except OSError as e:
        raise AdapterError(f"Could not resolve CLI: {e}", "processing_error") from e
    if not cli_path.is_file() or not os.access(cli_path, os.X_OK):
        raise AdapterError("CLI must be an executable file", "processing_error")
    return str(cli_path)


def _default_cli_runner(command: str, args: list[str]) -> dict[str, Any]:
    cli_path = _resolve_default_cli()
    try:
        proc = subprocess.run(
            [cli_path, *args],
            capture_output=True,
            encoding="utf-8",
            errors="replace",
            timeout=30,
            check=False,
        )
    except subprocess.TimeoutExpired as e:
        raise AdapterError(f"CLI {command} timed out", "processing_error") from e
    except OSError as e:
        raise AdapterError(f"Could not execute CLI {command}: {e}", "processing_error") from e
    stdout = (proc.stdout or "").strip()
    if not stdout:
        msg = (proc.stderr or "").strip() or f"CLI {command} exited with status {proc.returncode}"
        raise AdapterError(msg, "processing_error", proc.returncode or None)
    try:
        data = json.loads(stdout.splitlines()[-1])
    except ValueError as e:
        raise AdapterError(f"CLI {command} returned invalid JSON: {e}", "processing_error") from e
    if isinstance(data, dict) and "ok" in data:
        return data
    raise AdapterError(f"CLI {command} returned unexpected response", "processing_error")


async def save_preset_async(
    *,
    data_dir: Path,
    name: str,
    values: dict[str, Any],
    is_raw: bool | None = None,
    processing_version: int = NEW_PHOTO_PROCESSING_VERSION,
    overwrite: bool = False,
    recipe_context: dict[str, Any] | None = None,
    hdr_processing_version: int | None = None,
    cli_runner: Callable[[str, list[str]], Awaitable[Any]],
) -> dict[str, Any]:
    payload = _build_save_preset_request(
        data_dir=data_dir,
        name=name,
        values=values,
        is_raw=is_raw,
        processing_version=processing_version,
        overwrite=overwrite,
        recipe_context=recipe_context,
        hdr_processing_version=hdr_processing_version,
    )
    encoded = _encode_request_json(payload)
    with tempfile.TemporaryDirectory(prefix="rawlab-mcp-preset-") as tmp_dir:
        req_file = Path(tmp_dir) / "request.json"
        req_file.write_text(encoded, encoding="utf-8")
        envelope = await cli_runner("save_preset", ["--save-preset", "--request", str(req_file), "--json"])
    return _unwrap_envelope(envelope)


async def sync_photo_edit_async(
    *,
    data_dir: Path,
    photo_canonical: Path,
    adjustments: dict[str, Any],
    is_raster: bool,
    film_id: str = "",
    master_recipe_id: str | None = None,
    from_original: bool = False,
    source_kind: str = "agent_mcp",
    source_note: str | None = None,
    source_timestamp_ms: int | None = None,
    auto_snapshot: bool | None = None,
    snapshot_session_id: str | None = None,
    snapshot_name: str | None = None,
    cli_runner: Callable[[str, list[str]], Awaitable[Any]],
) -> dict[str, Any]:
    payload = _build_sync_photo_edit_request(
        data_dir=data_dir,
        photo_canonical=photo_canonical,
        adjustments=adjustments,
        is_raster=is_raster,
        film_id=film_id,
        master_recipe_id=master_recipe_id,
        from_original=from_original,
        source_kind=source_kind,
        source_note=source_note,
        source_timestamp_ms=source_timestamp_ms,
        auto_snapshot=auto_snapshot,
        snapshot_session_id=snapshot_session_id,
        snapshot_name=snapshot_name,
    )
    encoded = _encode_request_json(payload)
    with tempfile.TemporaryDirectory(prefix="rawlab-mcp-sync-") as tmp_dir:
        req_file = Path(tmp_dir) / "request.json"
        req_file.write_text(encoded, encoding="utf-8")
        envelope = await cli_runner("sync_photo_edit", ["--sync-photo-edit", "--request", str(req_file), "--json"])
    return _unwrap_envelope(envelope)


def save_preset(
    *,
    data_dir: Path,
    name: str,
    values: dict[str, Any],
    is_raw: bool | None = None,
    processing_version: int = NEW_PHOTO_PROCESSING_VERSION,
    overwrite: bool = False,
    recipe_context: dict[str, Any] | None = None,
    hdr_processing_version: int | None = None,
    cli_runner: Callable[[str, list[str]], Any] | None = None,
) -> dict[str, Any]:
    payload = _build_save_preset_request(
        data_dir=data_dir,
        name=name,
        values=values,
        is_raw=is_raw,
        processing_version=processing_version,
        overwrite=overwrite,
        recipe_context=recipe_context,
        hdr_processing_version=hdr_processing_version,
    )
    encoded = _encode_request_json(payload)
    runner = cli_runner or _default_cli_runner
    with tempfile.TemporaryDirectory(prefix="rawlab-mcp-preset-") as tmp_dir:
        req_file = Path(tmp_dir) / "request.json"
        req_file.write_text(encoded, encoding="utf-8")
        envelope = runner("save_preset", ["--save-preset", "--request", str(req_file), "--json"])
    return _unwrap_envelope(envelope)


def sync_photo_edit(
    *,
    data_dir: Path,
    photo_canonical: Path,
    adjustments: dict[str, Any],
    is_raster: bool,
    film_id: str = "",
    master_recipe_id: str | None = None,
    from_original: bool = False,
    source_kind: str = "agent_mcp",
    source_note: str | None = None,
    source_timestamp_ms: int | None = None,
    auto_snapshot: bool | None = None,
    snapshot_session_id: str | None = None,
    snapshot_name: str | None = None,
    cli_runner: Callable[[str, list[str]], Any] | None = None,
) -> dict[str, Any]:
    payload = _build_sync_photo_edit_request(
        data_dir=data_dir,
        photo_canonical=photo_canonical,
        adjustments=adjustments,
        is_raster=is_raster,
        film_id=film_id,
        master_recipe_id=master_recipe_id,
        from_original=from_original,
        source_kind=source_kind,
        source_note=source_note,
        source_timestamp_ms=source_timestamp_ms,
        auto_snapshot=auto_snapshot,
        snapshot_session_id=snapshot_session_id,
        snapshot_name=snapshot_name,
    )
    encoded = _encode_request_json(payload)
    runner = cli_runner or _default_cli_runner
    with tempfile.TemporaryDirectory(prefix="rawlab-mcp-sync-") as tmp_dir:
        req_file = Path(tmp_dir) / "request.json"
        req_file.write_text(encoded, encoding="utf-8")
        envelope = runner("sync_photo_edit", ["--sync-photo-edit", "--request", str(req_file), "--json"])
    return _unwrap_envelope(envelope)


async def _run_staged_store_request_async(
    *,
    command: str,
    flag: str,
    prefix: str,
    payload: dict[str, Any],
    cli_runner: Callable[[str, list[str]], Awaitable[Any]],
) -> dict[str, Any]:
    encoded = _encode_request_json(payload)
    with tempfile.TemporaryDirectory(prefix=prefix) as tmp_dir:
        req_file = Path(tmp_dir) / "request.json"
        req_file.write_text(encoded, encoding="utf-8")
        envelope = await cli_runner(command, [flag, "--request", str(req_file), "--json"])
    return _unwrap_envelope(envelope)


async def list_edit_snapshots_async(
    *,
    data_dir: Path,
    photo_key: str,
    rendition: str = "",
    platform: str | None = None,
    cli_runner: Callable[[str, list[str]], Awaitable[Any]],
) -> dict[str, Any]:
    payload = _build_snapshots_list_request(
        data_dir=data_dir,
        photo_key=photo_key,
        rendition=rendition,
        platform=platform,
    )
    return await _run_staged_store_request_async(
        command="snapshots_list",
        flag="--snapshots-list",
        prefix="rawlab-mcp-snap-list-",
        payload=payload,
        cli_runner=cli_runner,
    )


async def create_edit_snapshot_async(
    *,
    data_dir: Path,
    photo_key: str,
    rendition: str,
    name: str,
    payload: dict[str, Any],
    schema_version: int = 23,
    snapshot_id: str | None = None,
    platform: str | None = None,
    cli_runner: Callable[[str, list[str]], Awaitable[Any]],
) -> dict[str, Any]:
    req = _build_snapshots_create_request(
        data_dir=data_dir,
        photo_key=photo_key,
        rendition=rendition,
        name=name,
        payload=payload,
        schema_version=schema_version,
        snapshot_id=snapshot_id,
        platform=platform,
    )
    return await _run_staged_store_request_async(
        command="snapshots_create",
        flag="--snapshots-create",
        prefix="rawlab-mcp-snap-create-",
        payload=req,
        cli_runner=cli_runner,
    )


async def get_edit_snapshot_async(
    *,
    data_dir: Path,
    snapshot_id: str,
    platform: str | None = None,
    cli_runner: Callable[[str, list[str]], Awaitable[Any]],
) -> dict[str, Any]:
    req = _build_snapshots_get_request(
        data_dir=data_dir,
        snapshot_id=snapshot_id,
        platform=platform,
    )
    return await _run_staged_store_request_async(
        command="snapshots_get",
        flag="--snapshots-get",
        prefix="rawlab-mcp-snap-get-",
        payload=req,
        cli_runner=cli_runner,
    )


async def rename_edit_snapshot_async(
    *,
    data_dir: Path,
    snapshot_id: str,
    name: str,
    platform: str | None = None,
    cli_runner: Callable[[str, list[str]], Awaitable[Any]],
) -> dict[str, Any]:
    req = _build_snapshots_rename_request(
        data_dir=data_dir,
        snapshot_id=snapshot_id,
        name=name,
        platform=platform,
    )
    return await _run_staged_store_request_async(
        command="snapshots_rename",
        flag="--snapshots-rename",
        prefix="rawlab-mcp-snap-rename-",
        payload=req,
        cli_runner=cli_runner,
    )


async def delete_edit_snapshot_async(
    *,
    data_dir: Path,
    snapshot_id: str,
    platform: str | None = None,
    cli_runner: Callable[[str, list[str]], Awaitable[Any]],
) -> dict[str, Any]:
    req = _build_snapshots_delete_request(
        data_dir=data_dir,
        snapshot_id=snapshot_id,
        platform=platform,
    )
    return await _run_staged_store_request_async(
        command="snapshots_delete",
        flag="--snapshots-delete",
        prefix="rawlab-mcp-snap-delete-",
        payload=req,
        cli_runner=cli_runner,
    )
