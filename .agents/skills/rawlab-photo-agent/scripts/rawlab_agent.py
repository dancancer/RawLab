#!/usr/bin/env python3
"""RawLab Photo Agent CLI bridge & BSH quantitative analyzer (v25 edition).

Zero third-party dependencies (Python 3.9+ standard library only).
"""

from __future__ import annotations

import argparse
import fcntl
import json
import os
import platform
import shutil
import subprocess
import sys
import tempfile
import time
import unicodedata
import uuid
from pathlib import Path
from typing import Any

_SCRIPT_DIR = str(Path(__file__).resolve().parent)
if _SCRIPT_DIR not in sys.path:
    sys.path.insert(0, _SCRIPT_DIR)

from agent_discovery import (  # noqa: E402
    CATALOG_PATH,
    SKILL_ROOT,
    WHITESPACE_TRIM_CHARS,
    AgentError,
    default_data_dir,
    discover_cli,
    discover_look_dirs,
    find_look_file,
    load_catalog,
    probe_cli_capabilities,
    resolve_look,
    run_cli_json,
)
from agent_png_bsh import analyze_png, decode_png, parse_sample_arg  # noqa: E402
from agent_serializers import (  # noqa: E402
    atomic_write_bytes,
    recipe_schema_version,
    to_edit_json,
    to_mac_photo_edit_state,
    to_preset_values,
    to_sync_adjustments,
)
from agent_spec_norm import norm_from_edit_recipe, normalize_spec, use_pre_v5_start  # noqa: E402

__all__ = [
    "AgentError", "CATALOG_PATH", "SKILL_ROOT", "analyze_png", "atomic_write_bytes",
    "build_parser", "cmd_diagnose", "cmd_doctor", "cmd_read_edit", "cmd_render",
    "cmd_sync_edit", "cmd_sync_preset", "cmd_takeover", "decode_png", "default_data_dir",
    "discover_cli", "discover_look_dirs", "find_look_file", "load_catalog", "main",
    "norm_from_edit_recipe", "normalize_spec", "parse_sample_arg", "probe_cli_capabilities",
    "resolve_look", "run_cli_json", "to_edit_json", "to_mac_photo_edit_state",
    "to_preset_values", "to_sync_adjustments",
]


def _norm_from_args(args: argparse.Namespace, catalog: dict[str, Any], look_dirs: list[Path]) -> dict[str, Any]:
    input_path = getattr(args, "input", None) or getattr(args, "photo", None)
    if getattr(args, "spec", None):
        with open(args.spec, "r", encoding="utf-8") as fh:
            return normalize_spec(json.load(fh), input_path, look_dirs, catalog)
    if getattr(args, "recipe", None):
        with open(args.recipe, "r", encoding="utf-8") as fh:
            return norm_from_edit_recipe(json.load(fh), input_path, look_dirs, catalog)
    return normalize_spec({}, input_path, look_dirs, catalog)


def _compile_recipe(norm: dict[str, Any], cli_path: str, cap_info: dict[str, Any], work_dir: str, **output: Any) -> dict[str, Any]:
    if "wavelet" not in norm["stated"] and not ((cap_info["raw"] or {}).get("optional_features") or {}).get("wavelet_denoise"):
        norm["denoise"]["wavelet"]["enabled"] = False

    def compiled() -> dict[str, Any]:
        allow_v25 = int(cap_info.get("max_edit_schema_version") or 0) >= 25
        return to_edit_json(norm, schema_version=recipe_schema_version(norm, allow_v25), **output)

    doc = compiled()
    if "processing_version" in norm["stated"]:
        return doc
    # Capabilities do not list SDR processing versions, so ask the CLI itself.
    probe = Path(work_dir) / "probe.json"
    probe.write_text(json.dumps(doc, ensure_ascii=False), encoding="utf-8")
    if run_cli_json(cli_path, ["--recipe", str(probe), "--print-recipe", "--json"], allow_error=True).get("ok"):
        return doc
    use_pre_v5_start(norm)
    return compiled()


def _use_start_of_direct_json_writer(norm: dict[str, Any], cli_path: str | None, cap_info: dict[str, Any], command: str) -> None:
    # A CLI without the native store command belongs to an app that cannot read version 5 records.
    if cli_path and command not in cap_info["commands"] and "processing_version" not in norm["stated"]:
        use_pre_v5_start(norm)


def _run_native_analyze(
    cli_path: str, recipe_path: str, sample_args: list[str], preview_out: str | None,
    long_edge: int, lens_database: str | None,
) -> dict[str, Any]:
    cmd = ["--recipe", recipe_path, "--analyze", "--long-edge", str(int(long_edge)), "--json"]
    if preview_out:
        cmd.extend(["--preview", preview_out])
    for s in sample_args:
        cmd.extend(["--sample", s])
    if lens_database:
        cmd.extend(["--lens-database", os.path.abspath(lens_database)])
    return run_cli_json(cli_path, cmd)


def cmd_doctor(args: argparse.Namespace) -> dict[str, Any]:
    catalog = load_catalog()
    cli_path = discover_cli(args.cli)
    data_dir = Path(args.data_dir) if args.data_dir else default_data_dir()
    look_dirs = discover_look_dirs(args.looks_dir, cli_path, data_dir)
    cap_info = probe_cli_capabilities(cli_path)
    caps, cmds = cap_info["raw"], cap_info["commands"]
    discovered_luts = {f.name for d in look_dirs for f in sorted(d.iterdir()) if f.is_file() and f.suffix.lower() in (".cube", ".rlook")}
    return {
        "ok": cli_path is not None and caps is not None,
        "platform": platform.system().lower(), "python": platform.python_version(),
        "cli_path": cli_path, "cli_error": cap_info.get("error"),
        "capabilities_summary": {
            "recipe_versions": caps.get("recipe_versions"), "max_edit_schema_version": cap_info["max_edit_schema_version"],
            "tone_curve": caps.get("tone_curve"), "color_grading": caps.get("color_grading"),
            "tone_controls": caps.get("tone_controls"), "atmosphere": caps.get("atmosphere"),
            "v25_capabilities": caps.get("v25_capabilities"),
            "native_commands": {k: (k in cmds) for k in ("analyze", "save_preset", "sync_photo_edit", "takeover")},
            "output_formats": caps.get("output_formats"),
        } if caps else None,
        "look_dirs": [str(d) for d in look_dirs], "discovered_lut_files_count": len(discovered_luts),
        "master_recipes_count": sum(1 for r in catalog["master_recipes"] if not r.get("retired")), "fuji_looks_count": len(catalog["fuji_flog2_looks"]),
        "bundled_looks_count": len(catalog["bundled_looks"]), "hdr_looks_count": len(catalog.get("hdr_looks", [])),
        "data_dir": str(data_dir), "presets_file_exists": (data_dir / "Presets" / "presets.json").is_file(),
        "edits_file_exists": (data_dir / "Edits" / "edits.json").is_file(), "edits_db_exists": (data_dir / "Edits" / "edits.db").is_file(),
    }


def cmd_diagnose(args: argparse.Namespace) -> dict[str, Any]:
    catalog = load_catalog()
    cli_path = discover_cli(args.cli)
    if not cli_path:
        raise AgentError("missing_cli", "sony2fuji CLI executable not found. Pass --cli or set RAWLAB_CLI.")
    cap_info = probe_cli_capabilities(cli_path)
    look_dirs = discover_look_dirs(args.looks_dir, cli_path, Path(args.data_dir) if args.data_dir else default_data_dir())
    input_path = os.path.abspath(args.input)
    if not os.path.isfile(input_path):
        raise AgentError("missing_input", f"Input photo does not exist: {input_path}")
    info_res = run_cli_json(cli_path, ["--info", input_path, "--json"], allow_error=True)
    info_data = info_res.get("result") if info_res.get("ok") else {"note": info_res.get("error")}
    sample_args = list(args.sample or [])
    sample_points = [parse_sample_arg(s) for s in sample_args]
    norm = _norm_from_args(args, catalog, look_dirs)
    cleanup_dir = None if args.preview_out else tempfile.mkdtemp(prefix="rawlab_diag_")
    preview_out = os.path.abspath(args.preview_out) if args.preview_out else os.path.join(cleanup_dir or "", "preview.png")
    Path(preview_out).parent.mkdir(parents=True, exist_ok=True)
    recipe_dir = tempfile.mkdtemp(prefix="rawlab_recipe_")
    try:
        recipe_path = os.path.join(recipe_dir, "recipe.json")
        if args.recipe and not args.spec:
            with open(args.recipe, "r", encoding="utf-8") as fh:
                recipe_doc = json.load(fh)
        else:
            recipe_doc = _compile_recipe(norm, cli_path, cap_info, recipe_dir, output_path=os.path.join(recipe_dir, "unused.jpg"))
        Path(recipe_path).write_text(json.dumps(recipe_doc, ensure_ascii=False, indent=2), encoding="utf-8")
        if "analyze" in cap_info["commands"]:
            payload = (_run_native_analyze(cli_path, recipe_path, sample_args, preview_out if args.preview_out else None, int(args.long_edge), args.lens_database)).get("result") or {}
            return {"ok": True, "backend": "native_cli_analyze", "input_path": input_path, "preview_path": preview_out if args.preview_out else None, "info": info_data, "preview_result": payload, "diagnostics": payload.get("diagnostics") or payload, "warnings": norm.get("warnings", [])}
        prev_cmd = ["--recipe", recipe_path, "--preview", preview_out, "--long-edge", str(int(args.long_edge)), "--json"]
        if args.lens_database:
            prev_cmd.extend(["--lens-database", os.path.abspath(args.lens_database)])
        prev_res = run_cli_json(cli_path, prev_cmd)
        return {"ok": True, "backend": "python_png_fallback", "input_path": input_path, "preview_path": preview_out if args.preview_out else None, "info": info_data, "preview_result": prev_res.get("result"), "diagnostics": analyze_png(preview_out, sample_points), "warnings": norm.get("warnings", [])}
    finally:
        shutil.rmtree(recipe_dir, ignore_errors=True)
        if cleanup_dir:
            shutil.rmtree(cleanup_dir, ignore_errors=True)


def cmd_render(args: argparse.Namespace) -> dict[str, Any]:
    catalog = load_catalog()
    cli_path = discover_cli(args.cli)
    if not cli_path:
        raise AgentError("missing_cli", "sony2fuji CLI executable not found. Pass --cli or set RAWLAB_CLI.")
    cap_info = probe_cli_capabilities(cli_path)
    look_dirs = discover_look_dirs(args.looks_dir, cli_path, Path(args.data_dir) if args.data_dir else default_data_dir())
    sample_args = list(args.sample or [])
    sample_points = [parse_sample_arg(s) for s in sample_args]
    norm = _norm_from_args(args, catalog, look_dirs)
    if not norm["input_path"] or not os.path.isfile(os.path.abspath(norm["input_path"])):
        raise AgentError("missing_input", f"Input photo missing or not found: {norm['input_path']}")
    temp_dir = tempfile.mkdtemp(prefix="rawlab_render_")
    try:
        export_out = os.path.abspath(args.export_out) if args.export_out else os.path.join(temp_dir, "unused.jpg")
        fmt = args.format or ({".png": "png", ".dng": "dng"}.get(Path(export_out).suffix.lower(), "jpeg") if args.export_out else "jpeg")
        if args.recipe and not args.spec:
            with open(args.recipe, "r", encoding="utf-8") as fh:
                recipe_doc = json.load(fh)
            if args.export_out:
                recipe_doc.setdefault("output", {}).update({"path": export_out, "format": fmt})
        else:
            recipe_doc = _compile_recipe(norm, cli_path, cap_info, temp_dir, output_path=export_out, fmt=fmt, jpeg_quality=int(args.jpeg_quality), long_edge=int(args.export_long_edge) if args.export_long_edge else None)
        recipe_path = os.path.abspath(args.recipe_out) if args.recipe_out else os.path.join(temp_dir, "recipe.json")
        Path(recipe_path).parent.mkdir(parents=True, exist_ok=True)
        Path(recipe_path).write_text(json.dumps(recipe_doc, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        validated = run_cli_json(cli_path, ["--recipe", recipe_path, "--print-recipe", "--json"])
        extra = ["--lens-database", os.path.abspath(args.lens_database)] if args.lens_database else []
        preview_out = os.path.abspath(args.preview_out) if args.preview_out else None
        preview_res = diagnostics = diag_backend = None
        if preview_out or args.diagnose:
            if preview_out:
                Path(preview_out).parent.mkdir(parents=True, exist_ok=True)
            if "analyze" in cap_info["commands"]:
                payload = (_run_native_analyze(cli_path, recipe_path, sample_args, preview_out, int(args.long_edge), args.lens_database)).get("result") or {}
                preview_res, diagnostics, diag_backend = payload, payload.get("diagnostics") or payload, "native_cli_analyze"
            else:
                diag_preview = preview_out or os.path.join(temp_dir, "diag_preview.png")
                Path(diag_preview).parent.mkdir(parents=True, exist_ok=True)
                preview_res = run_cli_json(cli_path, ["--recipe", recipe_path, "--preview", diag_preview, "--long-edge", str(int(args.long_edge)), "--json"] + extra).get("result")
                diagnostics, diag_backend = analyze_png(diag_preview, sample_points), "python_png_fallback"
        export_res = None
        if args.export_out:
            Path(export_out).parent.mkdir(parents=True, exist_ok=True)
            export_res = run_cli_json(cli_path, ["--recipe", recipe_path, "--json"] + extra).get("result")
        return {"ok": True, "recipe_path": recipe_path if args.recipe_out else None, "normalized_recipe_summary": {"schema_version": recipe_doc.get("schema_version"), "input_type": norm["input_type"], "look": norm["film_id"] or "neutral", "strength_pct": norm["strength_pct"], "exposure_ev": norm["exposure_ev"]}, "validated_recipe_ok": bool(validated.get("ok")), "preview_path": preview_out, "preview_result": preview_res, "export_result": export_res, "diagnostics": diagnostics, "diagnostics_backend": diag_backend, "warnings": norm.get("warnings", [])}
    finally:
        shutil.rmtree(temp_dir, ignore_errors=True)


def _normalize_preset_name(name: str) -> str:
    return unicodedata.normalize("NFC", name.strip(WHITESPACE_TRIM_CHARS))


def cmd_sync_preset(args: argparse.Namespace) -> dict[str, Any]:
    catalog = load_catalog()
    cli_path = discover_cli(args.cli)
    data_dir = Path(os.path.expanduser(args.data_dir)) if args.data_dir else default_data_dir()
    look_dirs = discover_look_dirs(args.looks_dir, cli_path, data_dir)
    name = _normalize_preset_name(args.name)
    if not name:
        raise AgentError("empty_name", "Preset name cannot be empty.")
    norm = _norm_from_args(args, catalog, look_dirs)
    cap_info = probe_cli_capabilities(cli_path)
    _use_start_of_direct_json_writer(norm, cli_path, cap_info, "save_preset")
    values, notes = to_preset_values(norm, include_geometry=bool(args.include_geometry))
    if cli_path and "save_preset" in cap_info["commands"] and not getattr(args, "legacy_json_write", False):
        req = {"data_dir": str(data_dir), "name": name, "values": values, "is_raw": bool(norm["input_type"] == "raw"), "overwrite": bool(args.overwrite)}
        if "processing_version" in norm["stated"]:
            req["processing_version"] = int(norm["processing_version"])
        if norm.get("master_recipe_id") and isinstance(norm.get("recipe_overlay"), dict):
            req["recipe_context"] = {
                "id": norm["master_recipe_id"],
                "strength": round(norm["strength_pct"] / 100.0, 6),
                "settings_version": int(norm.get("master_recipe_settings_version") or 6),
                "recipe_overlay": norm["recipe_overlay"],
            }
        with tempfile.TemporaryDirectory(prefix="rawlab_preset_") as td:
            req_path = Path(td) / "request.json"
            req_path.write_text(json.dumps(req, ensure_ascii=False), encoding="utf-8")
            out = dict((run_cli_json(cli_path, ["--save-preset", "--request", str(req_path), "--json"])).get("result") or {})
            out.update({"ok": True, "backend": "native_cli_save_preset", "notes": notes + norm.get("warnings", [])})
            return out
    presets_dir = data_dir / "Presets"
    presets_dir.mkdir(parents=True, exist_ok=True)
    presets_file = presets_dir / "presets.json"
    with open(presets_dir / ".presets.lock", "a+", encoding="utf-8") as lfh:
        fcntl.flock(lfh.fileno(), fcntl.LOCK_EX)
        try:
            registry = json.loads(presets_file.read_text(encoding="utf-8")) if presets_file.is_file() else {"presets": [], "registry_version": 1, "retired_ids": []}
            if int(registry.get("registry_version", 0)) != 1 or not isinstance(registry.get("presets"), list):
                raise AgentError("corrupt_library", f"Unsupported or corrupt presets.json at {presets_file}")
            presets, retired = registry["presets"], list(registry.get("retired_ids") or [])
            used_ids = {p.get("id") for p in presets} | set(retired)
            idx = next((i for i, p in enumerate(presets) if p.get("name") == name), None)
            now_ms = int(time.time() * 1000)
            if idx is not None:
                if not args.overwrite:
                    raise AgentError("duplicate_name", f"Preset '{name}' already exists. Pass --overwrite to update it.")
                pid, created_at, updated_at, action = str(presets[idx]["id"]), int(presets[idx]["created_at"]), max(now_ms, int(presets[idx]["updated_at"]) + 1), "updated"
            else:
                pid = next((c for c in (str(uuid.uuid4()).lower() for _ in range(16)) if c not in used_ids), "")
                if not pid:
                    raise AgentError("identity_collision", "Failed to generate unique preset UUID.")
                created_at = updated_at = now_ms
                action = "created"
            entry = {"created_at": created_at, "id": pid, "name": name, "payload": {"payload_version": 1, "scope_version": 1, "source": {"identifier": f"preset:{pid}", "is_raw": bool(norm["input_type"] == "raw"), "processing_version": int(norm["processing_version"])}, "values": values}, "updated_at": updated_at}
            if idx is not None:
                presets[idx] = entry
            else:
                presets.append(entry)
            atomic_write_bytes(presets_file, json.dumps({"presets": presets, "registry_version": 1, "retired_ids": retired}, ensure_ascii=False, separators=(",", ":"), sort_keys=True).encode("utf-8"))
        finally:
            fcntl.flock(lfh.fileno(), fcntl.LOCK_UN)
    return {"ok": True, "action": action, "preset_id": pid, "name": name, "presets_file": str(presets_file), "notes": notes + norm.get("warnings", [])}


def _mac_foundation_canonical_path(photo_path: str) -> str:
    real = os.path.realpath(os.path.expanduser(photo_path))
    if sys.platform == "darwin":
        for prefix in ("/private/tmp", "/private/var", "/private/etc"):
            if real == prefix or real.startswith(prefix + "/"):
                return real[len("/private"):]
    return real


def _swift_identity_for_file(photo_path: str) -> dict[str, Any]:
    real = _mac_foundation_canonical_path(photo_path)
    if not os.path.isfile(real):
        raise AgentError("missing_photo", f"Photo does not exist: {photo_path}")
    st = os.stat(real)
    modified_cf = float(st.st_mtime_ns // 1_000_000_000 - 978307200) + (float(st.st_mtime_ns % 1_000_000_000) / 1e9)
    return {"fileNumber": int(st.st_ino), "modified": modified_cf, "path": real, "size": int(st.st_size)}


def cmd_sync_edit(args: argparse.Namespace) -> dict[str, Any]:
    catalog = load_catalog()
    cli_path = discover_cli(args.cli)
    data_dir = Path(os.path.expanduser(args.data_dir)) if args.data_dir else default_data_dir()
    look_dirs = discover_look_dirs(args.looks_dir, cli_path, data_dir)
    cap_info = probe_cli_capabilities(cli_path)
    norm = _norm_from_args(args, catalog, look_dirs)
    if cli_path and "sync_photo_edit" in cap_info["commands"] and not getattr(args, "legacy_json_write", False):
        master_id = norm.get("master_recipe_id")
        req: dict[str, Any] = {"data_dir": str(data_dir), "photo_path": os.path.abspath(os.path.expanduser(args.photo)), "adjustments": to_sync_adjustments(norm), "is_raster": bool(norm["input_type"] == "raster"), "film_id": "" if master_id else norm["film_id"], "master_recipe_id": master_id, "source_kind": getattr(args, "source_kind", None) or "agent_cli"}
        if norm.get("from_original") or getattr(args, "from_original", False):
            req["from_original"] = True
        for key in ("source_note", "snapshot_session_id", "snapshot_name"):
            if getattr(args, key, None):
                req[key] = getattr(args, key)
        if getattr(args, "auto_snapshot", None) is not None:
            req["auto_snapshot"] = bool(args.auto_snapshot)
        with tempfile.TemporaryDirectory(prefix="rawlab_sync_") as td:
            req_path = Path(td) / "request.json"
            req_path.write_text(json.dumps(req, ensure_ascii=False), encoding="utf-8")
            out = dict((run_cli_json(cli_path, ["--sync-photo-edit", "--request", str(req_path), "--json"])).get("result") or {})
            out.update({"ok": True, "backend": "native_cli_sync_photo_edit", "warnings": norm.get("warnings", [])})
            return out
    if sys.platform != "darwin":
        raise AgentError("platform_unsupported", "Direct edits.json sync targets macOS RawLab.")
    _use_start_of_direct_json_writer(norm, cli_path, cap_info, "sync_photo_edit")
    identity = _swift_identity_for_file(args.photo)
    edits_dir = data_dir / "Edits"
    edits_dir.mkdir(parents=True, exist_ok=True)
    edits_file = edits_dir / "edits.json"
    with open(edits_dir / ".edits.lock", "a+", encoding="utf-8") as lfh:
        fcntl.flock(lfh.fileno(), fcntl.LOCK_EX)
        try:
            registry = json.loads(edits_file.read_text(encoding="utf-8")) if edits_file.is_file() else {"records": {}, "version": 1}
            if int(registry.get("version", 0)) != 1 or not isinstance(registry.get("records"), dict):
                raise AgentError("corrupt_edits", f"Unsupported or corrupt edits.json at {edits_file}")
            records = registry["records"]
            had = identity["path"] in records
            saved = ((records.get(identity["path"]) or {}).get("state") or {}).get("settings")
            state = to_mac_photo_edit_state(norm, saved if isinstance(saved, dict) else None)
            records[identity["path"]] = {"identity": identity, "state": state}
            out_reg: dict[str, Any] = {"records": records, "version": 1}
            if registry.get("processingMigrations") is not None:
                out_reg["processingMigrations"] = registry["processingMigrations"]
            atomic_write_bytes(edits_file, json.dumps(out_reg, ensure_ascii=False, separators=(",", ":"), sort_keys=True).encode("utf-8"))
        finally:
            fcntl.flock(lfh.fileno(), fcntl.LOCK_UN)
    gui_running = any(subprocess.run(["pgrep", "-x", n], capture_output=True, check=False).returncode == 0 for n in ("RawLab Mac", "RawLab"))
    return {"ok": True, "action": "updated" if had else "created", "photo_path": identity["path"], "edits_file": str(edits_file), "filmID": state["filmID"], "rawlab_gui_running": gui_running, "warnings": norm.get("warnings", [])}


def cmd_takeover(args: argparse.Namespace) -> dict[str, Any]:
    cli_path = discover_cli(args.cli)
    if not cli_path:
        raise AgentError("missing_cli", "sony2fuji CLI executable not found. Pass --cli or set RAWLAB_CLI.")
    cmd = ["--takeover", "--method", args.method, "--json"]
    for flag, val in [("--window-id", args.window_id), ("--ipc-dir", os.path.abspath(os.path.expanduser(args.ipc_dir)) if args.ipc_dir else None), ("--request", os.path.abspath(os.path.expanduser(args.request)) if args.request else None), ("--source-kind", args.source_kind), ("--source-note", args.source_note)]:
        if val:
            cmd.extend([flag, val])
    return {"ok": True, "method": args.method, "result": run_cli_json(cli_path, cmd).get("result")}


def cmd_read_edit(args: argparse.Namespace) -> dict[str, Any]:
    data_dir = Path(os.path.expanduser(args.data_dir)) if args.data_dir else default_data_dir()
    edits_file = data_dir / "Edits" / "edits.json"
    real = _mac_foundation_canonical_path(args.photo)
    if not edits_file.is_file():
        return {"ok": True, "found": False, "photo_path": real, "edits_file": str(edits_file)}
    entry = (json.loads(edits_file.read_text(encoding="utf-8")).get("records") or {}).get(real)
    return {"ok": True, "found": entry is not None, "photo_path": real, "edits_file": str(edits_file), "record": entry}


def _add_common_discovery_args(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--cli", help="Explicit path to sony2fuji executable")
    parser.add_argument("--looks-dir", action="append", help="Extra directory to search for .cube/.rlook files")
    parser.add_argument("--data-dir", help="RawLab data directory override")


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description="RawLab Photo Agent CLI & Quantitative BSH Analyzer")
    sub = p.add_subparsers(dest="command", required=True)
    doc_p = sub.add_parser("doctor", help="Check CLI, capabilities, look dirs, and RawLab data store")
    _add_common_discovery_args(doc_p)
    doc_p.add_argument("--json", action="store_true")
    diag_p = sub.add_parser("diagnose", help="Inspect photo metadata and compute BSH diagnostics")
    _add_common_discovery_args(diag_p)
    diag_p.add_argument("--input", required=True)
    diag_p.add_argument("--spec")
    diag_p.add_argument("--recipe")
    diag_p.add_argument("--preview-out")
    diag_p.add_argument("--long-edge", type=int, default=1024)
    diag_p.add_argument("--lens-database")
    diag_p.add_argument("--sample", action="append")
    ren_p = sub.add_parser("render", help="Compile UI spec -> Edit JSON v25/v5/v7, validate, render, and diagnose")
    _add_common_discovery_args(ren_p)
    ren_p.add_argument("--input")
    ren_p.add_argument("--spec")
    ren_p.add_argument("--recipe")
    ren_p.add_argument("--recipe-out")
    ren_p.add_argument("--preview-out")
    ren_p.add_argument("--long-edge", type=int, default=1280)
    ren_p.add_argument("--export-out")
    ren_p.add_argument("--format", choices=["jpeg", "png", "dng"])
    ren_p.add_argument("--jpeg-quality", type=int, default=95)
    ren_p.add_argument("--export-long-edge", type=int)
    ren_p.add_argument("--lens-database")
    ren_p.add_argument("--sample", action="append")
    ren_p.add_argument("--diagnose", action="store_true")
    pre_p = sub.add_parser("sync-preset", help="Write or update a named user preset")
    _add_common_discovery_args(pre_p)
    pre_p.add_argument("--name", required=True)
    pre_p.add_argument("--spec")
    pre_p.add_argument("--recipe")
    pre_p.add_argument("--input")
    pre_p.add_argument("--overwrite", action="store_true")
    pre_p.add_argument("--include-geometry", action="store_true")
    pre_p.add_argument("--legacy-json-write", action="store_true")
    edt_p = sub.add_parser("sync-edit", help="Write photo edits via SQLite WAL or legacy edits.json")
    _add_common_discovery_args(edt_p)
    edt_p.add_argument("--photo", required=True)
    edt_p.add_argument("--spec")
    edt_p.add_argument("--recipe")
    edt_p.add_argument("--source-kind", default="agent_cli")
    edt_p.add_argument("--source-note")
    edt_p.add_argument("--auto-snapshot", dest="auto_snapshot", action="store_true", default=None)
    edt_p.add_argument("--no-auto-snapshot", dest="auto_snapshot", action="store_false")
    edt_p.add_argument("--snapshot-session-id")
    edt_p.add_argument("--snapshot-name")
    edt_p.add_argument("--from-original", action="store_true", help="Reset 5 base adjustments to photo defaults before applying recipe")
    edt_p.add_argument("--legacy-json-write", action="store_true")
    tk_p = sub.add_parser("takeover", help="Invoke live desktop window takeover IPC")
    _add_common_discovery_args(tk_p)
    tk_p.add_argument("--method", required=True)
    tk_p.add_argument("--window-id")
    tk_p.add_argument("--ipc-dir")
    tk_p.add_argument("--request")
    tk_p.add_argument("--source-kind", default="agent_cli")
    tk_p.add_argument("--source-note")
    red_p = sub.add_parser("read-edit", help="Read existing macOS edits.json entry")
    _add_common_discovery_args(red_p)
    red_p.add_argument("--photo", required=True)
    return p


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    try:
        dispatch = {"doctor": cmd_doctor, "diagnose": cmd_diagnose, "render": cmd_render, "sync-preset": cmd_sync_preset, "sync-edit": cmd_sync_edit, "takeover": cmd_takeover, "read-edit": cmd_read_edit}
        result = dispatch[args.command](args)
        print(json.dumps(result, ensure_ascii=False, indent=2))
        return 0 if result.get("ok", True) else 1
    except AgentError as exc:
        print(json.dumps({"ok": False, "error": {"code": exc.code, "message": exc.message, "detail": exc.detail}}, ensure_ascii=False, indent=2))
        return 2
    except Exception as exc:  # noqa: BLE001
        print(json.dumps({"ok": False, "error": {"code": "unexpected_error", "message": str(exc)}}, ensure_ascii=False, indent=2))
        return 3


if __name__ == "__main__":
    raise SystemExit(main())
