"""Tier 4 Opaque-Box E2E Suite — Realistic Multi-Feature End-to-End Application Workloads (T4-01 .. T4-12)."""

from __future__ import annotations

import base64
import json
import os
from pathlib import Path
import platform
import shutil
import sqlite3
import subprocess
import sys
from typing import Any

import pytest

from tests.e2e_perf.config import canonical_mac_path
from tests.e2e_perf.drivers.client_runners import F02_ANDROID_UNIT_TEST_FILTERS


def _write_json(path: Path, obj: Any) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(obj, indent=2), encoding="utf-8")
    return path


def _run_apple_script_cached(
    client_runners,
    e2e_config,
    *,
    is_ios: bool,
    script_name: str,
    work_dir: Path,
    args: list[str] | None = None,
    timeout: float = 900.0,
) -> Any:
    swiftpm_cache = e2e_config.tmp_root / "swiftpm_cache"
    swiftpm_cache.mkdir(parents=True, exist_ok=True)
    prev = os.environ.get("RAWLAB_SWIFTPM_CACHE")
    os.environ["RAWLAB_SWIFTPM_CACHE"] = str(swiftpm_cache)
    try:
        if is_ios:
            return client_runners.run_ios_script(script_name, args=args, work_dir=work_dir, timeout=timeout)
        return client_runners.run_mac_script(script_name, args=args, work_dir=work_dir, timeout=timeout)
    finally:
        if prev is None:
            os.environ.pop("RAWLAB_SWIFTPM_CACHE", None)
        else:
            os.environ["RAWLAB_SWIFTPM_CACHE"] = prev


def _has_unified_store(data_dir: Path) -> bool:
    for pattern in ("*.sqlite", "*.sqlite3", "*.db", "*.wal", "edits_v2*", "shards"):
        if list(data_dir.rglob(pattern)):
            return True
    return False


def _inspect_unified_store_records(data_dir: Path, photo_path: Path) -> tuple[list[str], int]:
    """Read back migrated records from SQLite or sharded JSON store for opaque-box verification."""
    needles = {str(photo_path), str(canonical_mac_path(photo_path)), photo_path.name}
    matched_blobs: list[str] = []
    total_rows = 0

    for db_pat in ("*.sqlite", "*.sqlite3", "*.db"):
        for db_path in sorted(data_dir.rglob(db_pat)):
            try:
                conn = sqlite3.connect(str(db_path))
            except sqlite3.OperationalError:
                conn = sqlite3.connect(f"file:{db_path}?mode=ro&immutable=1", uri=True)
            try:
                tables = [
                    r[0]
                    for r in conn.execute(
                        "SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%'"
                    ).fetchall()
                ]
                for tbl in tables:
                    rows = conn.execute(f'SELECT * FROM "{tbl}"').fetchall()
                    total_rows = max(total_rows, len(rows))
                    for row in rows:
                        blob = " ".join(str(col) for col in row if col is not None)
                        if any(n in blob for n in needles):
                            matched_blobs.append(blob)
            finally:
                conn.close()

    edits_dir = data_dir / "Edits"
    if edits_dir.is_dir():
        for json_path in sorted(edits_dir.rglob("*.json")):
            if json_path.name == "edits.json" or ".bak" in json_path.name:
                continue
            text = json_path.read_text(encoding="utf-8", errors="replace")
            total_rows += 1
            if any(n in text for n in needles):
                matched_blobs.append(text)

    return matched_blobs, total_rows


# ============================================================================
# T4-01: 60-120 Hz Interactive RAW Editing Drag Session
# ============================================================================


@pytest.mark.tier4
@pytest.mark.feature("F01")
@pytest.mark.post_opt_strict
def test_t4_01(e2e_config, cabi_driver, mac_probe, e2e_tmp, phase) -> None:
    """T4-01: 60-step interactive drag (EV/WB/Tone/Straighten) with guidance + LUT + Mac clipping/Observable."""
    arw = e2e_config.sample_dsc06251_arw()
    look_cube = e2e_config.fixture("golden-srgb-look.cube")
    out_dummy = e2e_tmp / "drag_out.png"

    def _recipe(ev: float, temp_k: float, hl: float, sh: float, straighten: float) -> dict[str, Any]:
        return {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(arw), "type": "raw"},
            "edits": {
                "exposure": {"mode": "preview", "ev": ev},
                "white_balance": {"mode": "temperature", "temperature_kelvin": temp_k, "tint": 0.0},
                "look": {"path": str(look_cube), "strength": 0.75},
                "tone": {"highlights": hl, "shadows": sh, "contrast": 1.1},
                "effects": {"dehaze": 0.35, "clarity": 0.30},
                "geometry": {"straighten_degrees": straighten},
            },
            "output": {"path": str(out_dummy), "format": "png"},
        }

    fixed_wb_steps: list[dict[str, Any]] = []
    # 20 exposure drag steps (fixed WB -> zero raw re-decodes)
    for i in range(20):
        ev = round(-1.5 + (3.0 * i) / 19.0, 4)
        fixed_wb_steps.append(
            {
                "edit_json": _recipe(ev, 5500.0, -0.35, 0.45, 1.5),
                "compare_fresh": i in (0, 10, 19),
                "ref_gpu": "off",
            }
        )
    # 15 highlights/shadows drag steps (fixed WB)
    for i in range(15):
        hl = round(-0.6 + (1.2 * i) / 14.0, 4)
        sh = round(0.6 - (1.2 * i) / 14.0, 4)
        fixed_wb_steps.append({"edit_json": _recipe(0.25, 5500.0, hl, sh, 1.5)})
    # 10 straighten drag steps (fixed WB)
    for i in range(10):
        ang = round(-3.0 + (6.0 * i) / 9.0, 4)
        fixed_wb_steps.append(
            {
                "edit_json": _recipe(0.25, 5500.0, -0.35, 0.45, ang),
                "compare_fresh": i == 9,
                "ref_gpu": "off",
            }
        )

    # 15 WB temperature drag steps
    wb_steps: list[dict[str, Any]] = []
    for i in range(15):
        tk = round(4500.0 + (2500.0 * i) / 14.0, 2)
        wb_steps.append(
            {
                "edit_json": _recipe(0.25, tk, -0.35, 0.45, 1.5),
                "compare_fresh": i in (0, 14),
                "ref_gpu": "off",
            }
        )

    fixed_payload = {
        "input_path": str(arw),
        "gpu": "auto",
        "preview_long_edge": 1280,
        "interactive_preview": True,
        "viewport_preview": True,
        "warmup_json": _recipe(0.0, 5500.0, -0.35, 0.45, 1.5),
        "steps": fixed_wb_steps,
    }
    wb_payload = {
        "input_path": str(arw),
        "gpu": "auto",
        "preview_long_edge": 1280,
        "interactive_preview": True,
        "viewport_preview": True,
        "warmup_json": _recipe(0.25, 4500.0, -0.35, 0.45, 1.5),
        "steps": wb_steps,
    }
    drag_res = cabi_driver.run_json_payload("drag-loop", fixed_payload, e2e_tmp, timeout=300.0)
    wb_res = cabi_driver.run_json_payload("drag-loop", wb_payload, e2e_tmp, timeout=300.0)
    assert drag_res.ok and wb_res.ok, (drag_res.data, wb_res.data)

    fixed_rows = drag_res.data["steps"]
    wb_rows = wb_res.data["steps"]
    assert len(fixed_rows) == 45 and len(wb_rows) == 15
    assert all(s["status"] == 0 for s in fixed_rows + wb_rows)
    assert drag_res.data["raw_decode_delta"] == 0, "Session re-decoded RAW during fixed-WB 45-step drag"
    max_rmse = max(float(drag_res.data["max_rmse_u8_vs_ref"]), float(wb_res.data["max_rmse_u8_vs_ref"]))
    assert max_rmse <= 1.5

    all_times = sorted(float(s["elapsed_ms"]) for s in fixed_rows + wb_rows)
    ev_wb_times = sorted(float(s["elapsed_ms"]) for s in fixed_rows[:20] + wb_rows)
    ev_wb_p95 = ev_wb_times[min(len(ev_wb_times) - 1, int(0.95 * len(ev_wb_times)))]
    overall_median = all_times[len(all_times) // 2]
    overall_p95 = all_times[min(len(all_times) - 1, int(0.95 * len(all_times)))]

    gpu_def = cabi_driver.run("gpu-default", ["--input", str(arw)])
    bp = cabi_driver.run("binary-params")
    mac_stats_res, mac_stats = mac_probe.run("render-stats", ["--input", str(arw), "--long-edge", "1280"])
    mac_obs_res, mac_obs = mac_probe.run("observation")
    assert mac_stats_res.ok and mac_obs_res.ok

    repo = e2e_config.effective_repo_root
    apple_sources = [
        *list((repo / "RawLabMac/Sources").rglob("*.swift")),
        *list((repo / "Shared/RawLabAppleUI").rglob("*.swift")),
    ]
    joined_mac = "\n".join(p.read_text(encoding="utf-8", errors="replace") for p in apple_sources)
    has_iosurface = ("IOSurface" in joined_mac) and ("CAMetalLayer" in joined_mac or "MTKView" in joined_mac)

    phase.record_metrics(
        total_steps=len(fixed_rows) + len(wb_rows),
        overall_median_ms=round(overall_median, 3),
        overall_p95_ms=round(overall_p95, 3),
        ev_wb_p95_ms=round(ev_wb_p95, 3),
        max_rmse_u8=round(max_rmse, 4),
        raw_decode_delta=drag_res.data["raw_decode_delta"],
        gpu_default_backend=gpu_def.data.get("backend"),
        binary_params_supported=bp.data.get("supported", False),
        mac_supports_include_clipping=mac_stats.get("supports_include_clipping"),
        mac_clipping_nil_disabled=mac_stats.get("clipping_nil_when_disabled"),
        mac_is_observable=mac_obs.get("is_observable"),
        mac_has_iosurface=has_iosurface,
    )

    def _check() -> None:
        assert gpu_def.data.get("backend") in ("metal", "d3d11")
        assert bp.ok and bp.data.get("supported") is True
        assert mac_stats.get("supports_include_clipping") is True
        assert mac_stats.get("clipping_nil_when_disabled") is True
        assert mac_obs.get("is_observable") is True and mac_obs.get("published_count") == 0
        assert has_iosurface is True
        assert ev_wb_p95 <= 16.6, f"EV/WB drag p95 {ev_wb_p95:.2f}ms > 16.6ms (60 Hz target)"

    phase.strict_gate(
        "T4-01",
        _check,
        "60-120 Hz drag session requires Metal/D3D11 Auto default, binary params, <=16.6ms p95, zero clipping alloc, IOSurface & @Observable",
    )


# ============================================================================
# T4-02: Full Creative SDR Development & Multi-Format Export
# ============================================================================


@pytest.mark.tier4
@pytest.mark.feature("F05")
@pytest.mark.parity_always
def test_t4_02(e2e_config, cli_driver, cabi_driver, oracle, e2e_tmp, phase) -> None:
    """T4-02: Full v20 creative SDR recipe (LUT + C5 wavelet + grading + point/selective + sharpen_v2 + defringe + crop) -> JPEG/PNG/DNG."""
    arw = e2e_config.sample_dsc06251_arw()
    look_cube = e2e_config.sample_provia_lut()
    if not look_cube.is_file():
        look_cube = e2e_config.fixture("golden-flog2-look.cube")
    lens_db = e2e_config.lens_db_dir

    out_jpg = e2e_tmp / "creative.jpg"
    out_png = e2e_tmp / "creative.png"
    out_dng = e2e_tmp / "creative.dng"

    def _creative_recipe(out_path: Path, fmt: str) -> dict[str, Any]:
        out_obj: dict[str, Any] = {
            "path": str(out_path),
            "format": fmt,
            "size": {"mode": "limit_long_edge", "long_edge": 1024},
        }
        if fmt == "jpeg":
            out_obj["jpeg_quality"] = 95
            out_obj["output_sharpening"] = "standard"
        elif fmt == "png":
            out_obj["output_sharpening"] = "standard"
        return {
            "schema_version": 20,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(arw), "type": "raw"},
            "edits": {
                "exposure": {"mode": "preview", "ev": 0.25},
                "white_balance": {"mode": "camera"},
                "look": {"path": str(look_cube), "strength": 0.8},
                "geometry": {
                    "crop": {"x": 0.05, "y": 0.05, "width": 0.9, "height": 0.9},
                    "quarter_turns": 0,
                    "straighten_degrees": 1.8,
                    "perspective": {"horizontal": 0.08, "vertical": -0.04},
                },
                "tone": {
                    "contrast": 1.15,
                    "saturation": 1.05,
                    "highlights": -0.3,
                    "shadows": 0.35,
                    "black_point": -0.1,
                    "white_point": 0.15,
                    "curve": {
                        "mode": "custom",
                        "points": [[0.0, 0.0], [0.25, 0.28], [0.75, 0.78], [1.0, 1.0]],
                    },
                },
                "color_grading": {
                    "shadows": {"hue": 215.0, "saturation": 18.0, "luminance": -5.0},
                    "midtones": {"hue": 38.0, "saturation": 10.0, "luminance": 2.0},
                    "highlights": {"hue": 28.0, "saturation": 14.0, "luminance": 4.0},
                    "blending": 60.0,
                    "balance": -5.0,
                },
                "color": {
                    "vibrance": 0.18,
                    "point_color": {
                        "swatches": [
                            {
                                "src_hue": 210.0,
                                "src_saturation": 0.6,
                                "src_luminance": 0.5,
                                "hue_shift": -8.0,
                                "saturation_shift": 10.0,
                                "luminance_shift": -4.0,
                                "enabled": True,
                            }
                        ]
                    },
                    "selective_color": {
                        "method": "relative",
                        "bands": {"reds": {"cyan": -6.0, "magenta": 8.0, "yellow": 4.0, "black": 0.0}},
                    },
                },
                "detail": {
                    "sharpening": 0.65,
                    "luminance_v2": True,
                    "sharpening_radius": 1.2,
                    "sharpening_detail": 35.0,
                    "sharpening_masking": 20.0,
                },
                "effects": {
                    "dehaze": 0.2,
                    "clarity": 0.25,
                    "texture": 0.15,
                    "grain_amount": 12.0,
                    "grain_tone_curve": "negative_asymmetric",
                    "grain_format_preset": "135",
                    "vignette_amount": -15.0,
                },
                "denoise": {
                    "raw_level": 1,
                    "chroma_mode": 1,
                    "wavelet": {"enabled": True, "luma": 15.0, "chroma": 46.0, "coarse": 50.0},
                },
                "lens_correction": {
                    "distortion": True,
                    "tca": True,
                    "vignetting": True,
                    "auto_crop": True,
                    "defringe_purple_amount": 4.0,
                    "defringe_green_amount": 3.0,
                },
            },
            "output": out_obj,
        }

    r_jpg = _write_json(e2e_tmp / "creative_jpg.json", _creative_recipe(out_jpg, "jpeg"))
    r_png = _write_json(e2e_tmp / "creative_png.json", _creative_recipe(out_png, "png"))
    r_dng = _write_json(e2e_tmp / "creative_dng.json", _creative_recipe(out_dng, "dng"))

    res_jpg = cli_driver.export(r_jpg, lens_db=lens_db)
    res_png = cli_driver.export(r_png, lens_db=lens_db)
    res_dng = cli_driver.export(r_dng, lens_db=lens_db)
    assert res_jpg.ok, f"JPEG export failed: {res_jpg.stdout}\n{res_jpg.stderr}"
    assert res_png.ok, f"PNG export failed: {res_png.stdout}\n{res_png.stderr}"
    assert res_dng.ok, f"DNG export failed: {res_dng.stdout}\n{res_dng.stderr}"
    assert out_jpg.is_file() and out_png.is_file() and out_dng.is_file()

    jpg_markers = oracle.inspect_jpeg_markers(out_jpg)
    assert "0xFFE2" in jpg_markers["markers"], f"ICC profile APP2 marker missing in exported JPEG: {jpg_markers}"

    dng_info = cli_driver.info(out_dng)
    assert dng_info.ok and dng_info.envelope is not None
    dng_dims = dng_info.envelope["result"]["identified_size"]
    png_w, png_h, _ = oracle.decode_image_rgb8(out_png)
    jpg_w, jpg_h, _ = oracle.decode_image_rgb8(out_jpg)
    assert (jpg_w, jpg_h) == (png_w, png_h)
    assert (dng_dims["width"], dng_dims["height"]) == (png_w, png_h)

    cabi_off_png = e2e_tmp / "cabi_off.png"
    cabi_auto_png = e2e_tmp / "cabi_auto.png"
    cabi_off = cabi_driver.run(
        "render-sdr",
        [
            "--input", str(arw),
            "--gpu", "off",
            "--intent", "final",
            "--long-edge", "1024",
            "--lens-db", str(lens_db),
            "--output-format", "png",
            "--output", str(cabi_off_png),
            "--edit-json-file", str(r_png),
        ],
    )
    cabi_auto = cabi_driver.run(
        "render-sdr",
        [
            "--input", str(arw),
            "--gpu", "auto",
            "--intent", "final",
            "--long-edge", "1024",
            "--lens-db", str(lens_db),
            "--output-format", "png",
            "--output", str(cabi_auto_png),
            "--edit-json-file", str(r_png),
        ],
    )
    assert cabi_off.ok and cabi_auto.ok
    cmp_cli_off = oracle.compare_image_files(out_png, cabi_off_png)
    cmp_auto_off = oracle.compare_image_files(cabi_auto_png, cabi_off_png)
    phase.record_metrics(
        jpg_ms=res_jpg.wall_ms,
        png_ms=res_png.wall_ms,
        dng_ms=res_dng.wall_ms,
        output_w=png_w,
        output_h=png_h,
        cli_vs_off_rmse=round(cmp_cli_off.rmse_u8, 4),
        auto_vs_off_rmse=round(cmp_auto_off.rmse_u8, 4),
        auto_backend=cabi_auto.data.get("backend"),
    )
    assert cmp_cli_off.rmse_u8 <= 2.0
    assert cmp_auto_off.rmse_u8 <= 2.0


# ============================================================================
# T4-03: End-to-End HDR + AI DualDn Camera RAW Pipeline
# ============================================================================


@pytest.mark.tier4
@pytest.mark.feature("F13")
@pytest.mark.post_opt_strict
def test_t4_03(e2e_config, cabi_driver, cli_driver, oracle, e2e_tmp, phase) -> None:
    """T4-03: Camera RAW HDR AI + ProRAW HDR export, GainMap/headroom verification, and GPU HDR/isp.onnx strict checks."""
    arw = e2e_config.sample_dsc06251_arw()
    proraw = e2e_config.sample_iphone12_proraw()
    look_cube = e2e_config.fixture("hdr-look-linear.cube")
    model_dir = e2e_config.sample_ai_model_dir()
    ai_cache = e2e_tmp / "ai_cache"
    ai_cache.mkdir(parents=True, exist_ok=True)

    cam_hdr_jpg = e2e_tmp / "cam_hdr.jpg"
    cam_recipe = _write_json(
        e2e_tmp / "cam_hdr_v16.json",
        {
            "schema_version": 16,
            "processing": {"family": "rawlab_hdr", "version": 9, "quality": "standard"},
            "input": {"path": str(arw), "type": "raw"},
            "edits": {
                "exposure": {"ev": 0.3},
                "white_balance": {"mode": "relative", "relative_temperature": 6500.0, "relative_tint": 0.0},
                "tone": {"contrast": 1.1, "saturation": 1.05, "highlights": -0.2, "shadows": 0.25},
                "color_grading": {
                    "shadows": {"hue": 210.0, "saturation": 14.0, "luminance": -4.0},
                    "highlights": {"hue": 35.0, "saturation": 16.0, "luminance": 4.0},
                    "blending": 55.0,
                    "balance": 0.0,
                },
                "rendition": {"peak_limit_ev": 2.5},
                "detail": {"sharpening": 0.8, "clarity": 0.2, "dehaze": 0.15, "denoise": 0.3},
                "look": {"path": str(look_cube), "strength": 0.75},
            },
            "output": {"path": str(cam_hdr_jpg), "format": "hdr_jpeg", "base_color": "display_p3", "jpeg_quality": 93},
        },
    )
    cam_res = cabi_driver.run(
        "hdr-render",
        ["--input", str(arw), "--kind", "camera_raw", "--long-edge", "1024", "--gpu", "off", "--edit-json-file", str(cam_recipe)],
    )
    assert cam_res.ok, cam_res.data
    assert cam_res.data["source_immutability_ok"] is True

    proraw_hdr_jpg = e2e_tmp / "proraw_hdr.jpg"
    proraw_recipe = _write_json(
        e2e_tmp / "proraw_v19.json",
        {
            "schema_version": 19,
            "processing": {"family": "rawlab_hdr", "version": 10, "quality": "standard"},
            "input": {"path": str(proraw), "type": "proraw"},
            "edits": {
                "exposure": {"ev": 0.2},
                "white_balance": {"mode": "relative", "relative_temperature": 6500.0, "relative_tint": 0.0},
                "rendition": {"peak_limit_ev": 2.5},
            },
            "output": {
                "path": str(proraw_hdr_jpg),
                "format": "hdr_jpeg",
                "base_color": "display_p3",
                "jpeg_quality": 93,
                "size": {"mode": "limit_long_edge", "long_edge": 1024},
            },
        },
    )
    cli_hdr = cli_driver.export(proraw_recipe)
    assert cli_hdr.ok, cli_hdr.stderr
    assert proraw_hdr_jpg.is_file()
    assert oracle.has_gainmap_metadata(proraw_hdr_jpg)
    info_hdr = cli_driver.info(proraw_hdr_jpg)
    probe_hdr = cabi_driver.run("hdr-probe", ["--input", str(proraw_hdr_jpg)])
    assert info_hdr.ok and probe_hdr.ok
    assert float(probe_hdr.data["content_headroom"]) > 1.0

    # Strict GPU HDR + AI probes
    hdr_force = cabi_driver.run(
        "hdr-render",
        ["--input", str(proraw), "--kind", "proraw", "--long-edge", "1024", "--gpu", "force"],
    )
    ai_res = cabi_driver.run(
        "ai-probe",
        ["--input", str(arw), "--model-dir", str(model_dir), "--cache-dir", str(ai_cache)],
        timeout=360.0,
    )
    assert ai_res.ok, ai_res.data
    ai_backend = str(ai_res.data.get("ai_backend", ""))
    cam_decode_count = int(cam_res.data.get("raw_decode_count", 0))
    repo = e2e_config.effective_repo_root
    ai_srcs = "\n".join(
        (repo / rel).read_text(encoding="utf-8", errors="replace")
        for rel in ("lutools/src/backends/ai/dualdn_runtime.cpp", "lutools/src/backends/ai/onnx_graph.cpp", "lutools/src/backends/ai/network_graph.cpp")
        if (repo / rel).is_file()
    )
    has_hw_gpu_ai = (
        ("RAW=CoreML" in ai_backend and "RGB:CoreML" in ai_backend)
        or ("RAW=DirectML" in ai_backend and "RGB:DirectML" in ai_backend)
    )
    has_double_buf_ai = (
        "RgbSlotStage" in ai_srcs
        or "IoBinding" in ai_srcs
        or "double_buffer" in ai_srcs.lower()
    )

    phase.record_metrics(
        cam_decode_count=cam_decode_count,
        proraw_headroom=round(float(probe_hdr.data["content_headroom"]), 3),
        hdr_force_ok=hdr_force.ok,
        hdr_force_backend=hdr_force.data.get("backend"),
        ai_backend=ai_backend,
        has_hw_gpu_ai=has_hw_gpu_ai,
        ai_prepare_ms=round(float(ai_res.data["prepare_ms"]), 1),
        ai_process_ms=round(float(ai_res.data["process_ms"]), 1),
        has_double_buf_ai=has_double_buf_ai,
    )

    def _check() -> None:
        assert hdr_force.ok and hdr_force.data.get("backend") in ("metal", "d3d11")
        assert cam_decode_count == 1, f"Expected single demosaic decode_count=1, got {cam_decode_count}"
        assert has_hw_gpu_ai, (
            f"DualDn RAW/RGB networks must run on CoreML/DirectML GPU (ISP:CPU overlaps concurrently): {ai_backend!r}"
        )
        assert has_double_buf_ai

    phase.strict_gate(
        "T4-03",
        _check,
        "End-to-end HDR + AI DualDn pipeline must run HDR on Metal/D3D11, isp.onnx on GPU, and single demosaic",
    )


# ============================================================================
# T4-04: Multi-Photo 3-Stage Batch Export (Mac + Windows)
# ============================================================================


@pytest.mark.tier4
@pytest.mark.feature("F19")
@pytest.mark.post_opt_strict
def test_t4_04(e2e_config, mac_probe, client_runners, oracle, e2e_tmp, phase) -> None:
    """T4-04: 12-photo mixed RAW/DNG/ProRAW/X3F/PNG batch export with 3-stage pipeline overlap & bounded RSS."""
    in_dir = e2e_tmp / "batch12_in"
    in_dir.mkdir(parents=True, exist_ok=True)
    sources = [
        ("arw", e2e_config.sample_dsc06251_arw()),
        ("arw", e2e_config.sample_dsc06251_arw()),
        ("arw", e2e_config.sample_dsc06251_arw()),
        ("dng", e2e_config.fixture("linear-jxl.dng")),
        ("dng", e2e_config.fixture("linear-jxl.dng")),
        ("dng", e2e_config.fixture("linear-jxl.dng")),
        ("dng", e2e_config.sample_iphone12_proraw()),
        ("dng", e2e_config.sample_iphone12_proraw()),
        ("X3F", e2e_config.sample_x3f()),
        ("X3F", e2e_config.sample_x3f()),
        ("png", e2e_config.fixture("golden-raster.png")),
        ("png", e2e_config.fixture("golden-raster.png")),
    ]
    input_args: list[str] = []
    for idx, (ext, src) in enumerate(sources):
        dst = in_dir / f"mix_{idx:02d}.{ext}"
        shutil.copy2(src, dst)
        input_args.extend(["--input", str(dst)])

    # Single-item RSS anchor
    r1, d1 = mac_probe.run(
        "batch-export",
        [
            "--input", str(in_dir / "mix_00.arw"),
            "--out-dir", str(e2e_tmp / "out_single"),
            "--work-dir", str(e2e_tmp / "work_single"),
            "--format", "jpeg",
        ],
    )
    assert r1.ok and d1.get("ok"), d1

    out_serial = e2e_tmp / "out_serial"
    r_ser, d_ser = mac_probe.run(
        "batch-export",
        [
            "--serial", "--warmup",
            "--out-dir", str(out_serial),
            "--work-dir", str(e2e_tmp / "work_serial"),
            "--format", "jpeg",
            *input_args,
        ],
        timeout=600.0,
    )
    assert r_ser.ok and d_ser.get("ok"), d_ser
    assert d_ser["batch_succeeded_count"] == 12

    out_batch = e2e_tmp / "out_batch"
    work_batch = e2e_tmp / "work_batch"
    r_bat, d_bat = mac_probe.run(
        "batch-export",
        [
            "--warmup",
            "--out-dir", str(out_batch),
            "--work-dir", str(work_batch),
            "--format", "jpeg",
            *input_args,
        ],
        timeout=600.0,
    )
    assert r_bat.ok and d_bat.get("ok"), d_bat
    assert d_bat["batch_succeeded_count"] == 12
    assert d_bat["batch_failed_count"] == 0

    exported = sorted(out_batch.glob("*.jpg")) + sorted(out_batch.glob("*.jpeg"))
    assert len(exported) == 12
    for sample_jpg in (exported[0], exported[3], exported[8], exported[10]):
        w, h, _ = oracle.decode_image_rgb8(sample_jpg)
        assert w > 0 and h > 0
        assert oracle.inspect_jpeg_markers(sample_jpg)["has_exif"] is True

    journal_files = list((work_batch / "journal").rglob("*.json"))
    assert len(journal_files) >= 1

    serial_ms = max(1.0, float(d_ser["elapsed_ms"]))
    batch_ms = float(d_bat["elapsed_ms"])
    overlap_ratio = batch_ms / serial_ms
    single_rss = max(1.0, float(d1["max_rss_mib"]))
    batch_rss = float(d_bat["max_rss_mib"])
    rss_ratio = batch_rss / single_rss

    batch_src = (e2e_config.effective_repo_root / "RawLabMac/Sources/Export/BatchExportModel.swift").read_text(
        encoding="utf-8", errors="replace"
    )
    has_pipeline_stages = (
        ("TaskGroup" in batch_src)
        or ("withThrowingTaskGroup" in batch_src)
        or ("pipeline" in batch_src.lower() and "decode" in batch_src.lower())
    )

    phase.record_metrics(
        succeeded=12,
        serial_12_ms=round(serial_ms, 1),
        batch_12_ms=round(batch_ms, 1),
        overlap_ratio=round(overlap_ratio, 4),
        single_rss_mib=round(single_rss, 2),
        batch_12_rss_mib=round(batch_rss, 2),
        rss_ratio=round(rss_ratio, 3),
        has_pipeline_stages=has_pipeline_stages,
        win_profiles=",".join(client_runners.win_profiles) or "none",
    )

    def _check() -> None:
        assert has_pipeline_stages, "BatchExportModel still serial (concurrency=1)"
        assert overlap_ratio <= 0.75, f"12-photo overlap ratio {overlap_ratio:.3f} > 0.75"
        assert rss_ratio <= 2.5, f"12-photo batch RSS ratio {rss_ratio:.2f}x > 2.5x"
        arw = e2e_config.sample_dsc06251_arw()
        for prof in client_runners.win_profiles:
            wres = client_runners.run_windows_build_remote(
                prof, verify_args=["--v08-only", "batch-selection", "--raw", str(arw)]
            )
            assert wres.ok

    phase.strict_gate(
        "T4-04",
        _check,
        "12-photo mixed batch export must use 3-stage overlap (<=0.75x serial) with bounded peak RSS",
    )


# ============================================================================
# T4-05: MCP AI Agent Photo-Editing & GUI-Sync Session
# ============================================================================


@pytest.mark.tier4
@pytest.mark.feature("F04")
@pytest.mark.post_opt_strict
def test_t4_05(e2e_config, cli_driver, mcp_driver_factory, oracle, e2e_tmp, phase) -> None:
    """T4-05: Full 9-tool MCP agent workflow with isolated GUI sync & persistent worker reuse check."""
    arw = e2e_config.sample_dsc06251_arw()
    data_dir = e2e_tmp / "mcp_appdata"
    data_dir.mkdir(parents=True, exist_ok=True)
    mcp_preview = e2e_tmp / "mcp_preview.png"
    mcp_export = e2e_tmp / "mcp_export.png"
    cli_export = e2e_tmp / "cli_export.png"

    def _agent_recipe(out_path: Path) -> dict[str, Any]:
        return {
            "schema_version": 20,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(arw), "type": "raw"},
            "edits": {
                "exposure": {"mode": "preview", "ev": 0.35},
                "white_balance": {"mode": "camera"},
                "tone": {"contrast": 1.12, "highlights": -0.25, "shadows": 0.3},
                "effects": {"clarity": 0.2, "dehaze": 0.15, "texture": 0.15},
                "detail": {"sharpening": 0.5, "luminance_v2": True, "sharpening_masking": 25.0},
            },
            "output": {
                "path": str(out_path),
                "format": "png",
                "size": {"mode": "limit_long_edge", "long_edge": 1024},
            },
        }

    mcp_recipe = _write_json(e2e_tmp / "mcp_recipe.json", _agent_recipe(mcp_export))
    cli_recipe = _write_json(e2e_tmp / "cli_recipe.json", _agent_recipe(cli_export))

    cli_res = cli_driver.export(cli_recipe)
    assert cli_res.ok, cli_res.stderr

    with mcp_driver_factory.open(
        read_roots=[arw.parent, e2e_tmp],
        write_roots=[e2e_tmp],
        enable_gui_sync=True,
        data_dir=data_dir,
        work_dir=e2e_tmp / "mcp_work",
    ) as mcp:
        startup_spawns = mcp.spawn_count()

        r_caps = mcp.call_tool("capabilities")
        r_looks = mcp.call_tool("list_catalog_looks", {"category": "all"})
        r_info = mcp.call_tool("image_info", {"image_path": str(arw)})
        r_diag = mcp.call_tool(
            "diagnose_image",
            {"image_path": str(arw), "samples": ["0.5,0.5,center", "0.25,0.25,upper_left"], "long_edge": 1024},
        )
        r_val = mcp.call_tool("validate_recipe", {"recipe_path": str(mcp_recipe)})
        r_prev = mcp.call_tool(
            "render_preview",
            {"recipe_path": str(mcp_recipe), "output_path": str(mcp_preview), "long_edge": 1024},
        )
        r_sync = mcp.call_tool(
            "sync_photo_edit",
            {
                "photo_path": str(arw),
                "adjustments": {
                    "exposure": 0.35,
                    "contrast": 1.12,
                    "highlights": -0.25,
                    "shadows": 0.3,
                    "texture": 15.0,
                },
            },
        )
        r_preset = mcp.call_tool(
            "save_preset",
            {
                "name": "E2E T4 Agent Preset",
                "values": {
                    "light.exposure": 0.35,
                    "light.contrast": 1.12,
                    "effects.texture": 15.0,
                },
            },
        )
        r_exp = mcp.call_tool("export_photo", {"recipe_path": str(mcp_recipe)})
        total_spawns = mcp.spawn_count()
        tool_spawns = total_spawns - startup_spawns

    for tool_res in (r_caps, r_looks, r_info, r_diag, r_val, r_prev, r_sync, r_preset, r_exp):
        assert not tool_res.is_error, f"{tool_res.tool_name} failed: {tool_res.text}"
        assert tool_res.structured_content and tool_res.structured_content["ok"] is True

    assert mcp_preview.is_file() and mcp_export.is_file()
    cmp = oracle.compare_image_files(mcp_export, cli_export)
    assert cmp.max_diff == 0

    edits_exists = (data_dir / "Edits/edits.json").is_file() or _has_unified_store(data_dir)
    presets_exists = (data_dir / "Presets/presets.json").is_file() or bool(list((data_dir / "Presets").glob("*")))
    assert edits_exists and presets_exists

    phase.record_metrics(
        startup_spawns=startup_spawns,
        tool_spawns=tool_spawns,
        total_spawns=total_spawns,
        mcp_vs_cli_max_diff=cmp.max_diff,
        preview_ms=r_prev.elapsed_ms,
        export_ms=r_exp.elapsed_ms,
    )

    def _check() -> None:
        assert tool_spawns <= 1, (
            f"9-tool MCP agent session spawned {tool_spawns} CLI processes (expected <= 1 persistent worker)"
        )

    phase.strict_gate(
        "T4-05",
        _check,
        "MCP persistent worker must reuse single CLI/worker across 9-tool editing & GUI-sync workflow",
    )


# ============================================================================
# T4-06: Cross-Platform Persistence Migration & Transfer Round-Trip
# ============================================================================


@pytest.mark.tier4
@pytest.mark.feature("F15")
@pytest.mark.post_opt_strict
def test_t4_06(e2e_config, cabi_driver, cli_driver, client_runners, e2e_tmp, phase) -> None:
    """T4-06: 500x3 legacy store migration (Mac camelCase / Win PascalCase / Android properties) + transfer round-trip."""
    base_dng = e2e_config.fixture("linear-uncompressed.dng")
    dng_size = base_dng.stat().st_size

    # 1. Mac camelCase (500 records)
    mac_dir = e2e_tmp / "mac_500"
    mac_edits = mac_dir / "Edits"
    mac_edits.mkdir(parents=True, exist_ok=True)
    mac_p0 = e2e_tmp / "mac_000.dng"
    mac_p499 = e2e_tmp / "mac_499.dng"
    shutil.copy2(base_dng, mac_p0)
    shutil.copy2(base_dng, mac_p499)
    mac_records: dict[str, Any] = {}
    for i in range(500):
        p = str(mac_p0) if i == 0 else (str(mac_p499) if i == 499 else str(e2e_tmp / f"mac_syn_{i:03d}.dng"))
        mac_records[p] = {
            "identity": {"path": p, "size": dng_size, "modified": 750000000.0 + i, "fileNumber": 2000 + i},
            "state": {
                "filmID": "builtin:provia" if i == 499 else "",
                "filmStrength": 0.75,
                "hdr": {"enabled": False, "exposureEV": 0.4, "peakLimitEV": 2.5},
                "futureUnknown": {"tag": "t4-06", "seq": i},
                "settings": {
                    "exposure": round(0.005 * i, 4),
                    "contrast": 1.15,
                    "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
                },
            },
        }
    _write_json(mac_edits / "edits.json", {"version": 1, "records": mac_records})

    # 2. Windows PascalCase (500 records)
    win_dir = e2e_tmp / "win_500"
    win_edits = win_dir / "Edits"
    win_edits.mkdir(parents=True, exist_ok=True)
    win_p0 = e2e_tmp / "win_000.dng"
    shutil.copy2(base_dng, win_p0)
    win_records: dict[str, Any] = {}
    for i in range(500):
        p = str(win_p0) if i == 0 else str(e2e_tmp / f"win_syn_{i:03d}.dng")
        win_records[p] = {
            "Identity": {
                "Path": p,
                "Length": dng_size,
                "Modified": 638000000000000000 + i,
                "Created": 638000000000000000 + i,
            },
            "Settings": {
                "Values": [75, round(0.005 * i, 4), 5800, 0, 15, 0, 0, 0, 0, 0],
                "ExposureMode": 1,
                "CameraWhiteBalance": True,
            },
            "Look": "builtin:provia" if i == 0 else "",
        }
    _write_json(win_edits / "edits.json", {"Version": 1, "Records": win_records})

    # 3. Android edits.properties (500 records)
    and_dir = e2e_tmp / "and_500"
    and_edits = and_dir / "Edits"
    and_edits.mkdir(parents=True, exist_ok=True)
    and_p0 = e2e_tmp / "and_000.dng"
    shutil.copy2(base_dng, and_p0)
    prop_lines = ["format.version=1\n"]
    for i in range(500):
        p = str(and_p0) if i == 0 else str(e2e_tmp / f"and_syn_{i:03d}.dng")
        enc_id = base64.urlsafe_b64encode(p.encode("utf-8")).decode("ascii").rstrip("=")
        prop_lines.append(
            f"record.{enc_id}.values=0.75,{0.005 * i:.4f},-0.18,0.22,0.125,0.0,0.085,1.0,5800.0,4.5,0.25,0.0,0.0,0.0,0.0,0.0,0.0,50.0,0.0,50.0,0.0,0.0,25.0,50.0\n"
        )
    (and_edits / "edits.properties").write_text("".join(prop_lines), encoding="utf-8")

    r_mac = cabi_driver.run_json_payload(
        "gui-store", {"data_dir": str(mac_dir), "photo_path": str(mac_p0), "is_raster": False, "adjustments": {"exposure": 0.42}}, e2e_tmp
    )
    r_win = cabi_driver.run_json_payload(
        "gui-store", {"data_dir": str(win_dir), "photo_path": str(win_p0), "is_raster": False, "adjustments": {"exposure": 0.42}}, e2e_tmp
    )
    r_and = cabi_driver.run_json_payload(
        "gui-store", {"data_dir": str(and_dir), "photo_path": str(and_p0), "is_raster": False, "adjustments": {"exposure": 0.42}}, e2e_tmp
    )
    assert r_mac.ok, r_mac.data

    # Portable transfer & fixture parity across CLI / Apple / Android
    tr_recipe = _write_json(
        e2e_tmp / "tr_recipe.json",
        {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(base_dng), "type": "raw"},
            "edits": {
                "exposure": {"mode": "scene", "ev": 0.42},
                "tone": {"contrast": 1.15, "highlights": -0.2, "shadows": 0.25},
            },
            "output": {"path": str(e2e_tmp / "unused.png"), "format": "png"},
        },
    )
    cli_tr = cli_driver.print_transfer(tr_recipe)
    assert cli_tr.ok and cli_tr.envelope is not None
    assert abs(cli_tr.envelope["result"]["values"]["light.exposure"] - 0.42) < 1e-6

    swift_tr = client_runners.run_swift_test(filter_expr="CanonicalEditRecipeTests")
    and_tr = client_runners.run_android_unit_tests(["--tests", "*EditRecordFixtureTest*", "--tests", "*AdjustmentTransferTest*"])
    assert swift_tr.ok, swift_tr.stdout[-1500:]
    assert and_tr.ok, and_tr.stdout[-1500:]

    repo = e2e_config.effective_repo_root
    spec_doc = json.loads(e2e_config.spec("adjustment-fields-v1.json").read_text(encoding="utf-8"))
    div_count = int(spec_doc["summary"]["divergent_fields"])
    max_cap = int(spec_doc["divergence_policy"]["max_divergent_fields"])
    cabi_hdr = (repo / "lutools/include/sony2fuji/ffi/sony2fuji_c.h").read_text(encoding="utf-8", errors="replace")
    missing_f16 = [
        p for p in ("sony2fuji_transfer_", "sony2fuji_batch_journal_", "sony2fuji_sony_ptpip_")
        if p not in cabi_hdr
    ]
    android_connect_retired = not (repo / "android-connect").exists()

    mac_unified = _has_unified_store(mac_dir)
    win_unified = _has_unified_store(win_dir)
    and_unified = _has_unified_store(and_dir)
    phase.record_metrics(
        mac_sync_ok=r_mac.ok,
        win_sync_ok=r_win.ok,
        and_sync_ok=r_and.ok,
        mac_unified=mac_unified,
        win_unified=win_unified,
        and_unified=and_unified,
        divergent_fields=div_count,
        missing_f16_cabi=",".join(missing_f16) or "none",
        android_connect_retired=android_connect_retired,
    )

    def _check() -> None:
        assert r_win.ok and r_and.ok
        assert mac_unified and win_unified and and_unified
        mac_blobs_499, mac_rows = _inspect_unified_store_records(mac_dir, mac_p499)
        _, win_rows = _inspect_unified_store_records(win_dir, win_p0)
        _, and_rows = _inspect_unified_store_records(and_dir, and_p0)
        assert mac_rows >= 500 and win_rows >= 500 and and_rows >= 500
        joined_499 = " ".join(mac_blobs_499)
        assert "futureUnknown" in joined_499 and "peakLimitEV" in joined_499
        assert max_cap == 60 and div_count <= 60
        assert not missing_f16, f"Missing F16 core consolidation C ABI prefixes: {missing_f16}"
        assert android_connect_retired, "Legacy android-connect/ should be retired"

    phase.strict_gate(
        "T4-06",
        _check,
        "500x3 legacy persistence stores must migrate to unified store with 0 loss and reconciled adjustment-fields spec",
    )


# ============================================================================
# T4-07: Mac 1:1 Inspection Loupe + Zero-Copy Display + Overlays
# ============================================================================


@pytest.mark.tier4
@pytest.mark.feature("F18")
@pytest.mark.post_opt_strict
def test_t4_07(e2e_config, cabi_driver, mac_probe, client_runners, e2e_tmp, phase) -> None:
    """T4-07: 60MP/100MB DNG 1:1 viewport tiling + inspection overlay + clipping OFF/ON/OFF + IOSurface + @Observable."""
    dng60 = e2e_config.sample_60mp_dng()

    pyr = cabi_driver.run("pyramid", ["--width", "9504", "--height", "6336", "--zoom", "1.0", "--base-scale", "0.25"])
    insp = cabi_driver.run("inspection")
    assert pyr.ok and insp.ok

    # Pan across 8 viewport tile ROIs at 1:1
    tile_rois = [
        f"{0.25 * c:.2f},{0.5 * r:.2f},{0.25 * (c + 1):.2f},{0.5 * (r + 1):.2f},1024"
        for r in range(2)
        for c in range(4)
    ]
    tile_ms: list[float] = []
    for roi_str in tile_rois:
        tr = cabi_driver.run(
            "render-sdr",
            ["--input", str(dng60), "--gpu", "auto", "--viewport-preview", "--roi", roi_str],
        )
        assert tr.ok, f"Tile ROI {roi_str} failed: {tr.data}"
        assert tr.data["roi_active"] is True
        tile_ms.append(float(tr.data["elapsed_ms"]))

    stats_off_res, stats_off = mac_probe.run("render-stats", ["--input", str(dng60), "--long-edge", "1280"])
    stats_on_res, stats_on = mac_probe.run(
        "render-stats", ["--input", str(dng60), "--long-edge", "1280", "--include-clipping", "true"]
    )
    tile_res, tile_data = mac_probe.run("tile-cache")
    obs_res, obs_data = mac_probe.run("observation")
    assert stats_off_res.ok and stats_on_res.ok and tile_res.ok and obs_res.ok

    insp_script = _run_apple_script_cached(
        client_runners, e2e_config, is_ios=False, script_name="mac-inspection-suite.sh", work_dir=e2e_tmp / "insp"
    )
    assert insp_script.ok, f"mac-inspection-suite.sh failed:\n{insp_script.stderr[-1500:]}"

    repo = e2e_config.effective_repo_root
    apple_sources = [
        *list((repo / "RawLabMac/Sources").rglob("*.swift")),
        *list((repo / "Shared/RawLabAppleUI").rglob("*.swift")),
    ]
    joined_mac = "\n".join(p.read_text(encoding="utf-8", errors="replace") for p in apple_sources)
    has_iosurface = ("IOSurface" in joined_mac) and ("CAMetalLayer" in joined_mac or "MTKView" in joined_mac)
    uses_tile_cache = ("ViewportTileCache" in joined_mac) and ("sony2fuji_pyramid_tiles" in joined_mac)

    phase.record_metrics(
        tile_count=len(tile_ms),
        tile_median_ms=round(sorted(tile_ms)[len(tile_ms) // 2], 2),
        supports_include_clipping=stats_off.get("supports_include_clipping"),
        clipping_nil_disabled=stats_off.get("clipping_nil_when_disabled"),
        clipping_present_enabled=stats_on.get("clipping_present_when_enabled"),
        has_iosurface_layer=has_iosurface,
        uses_tile_cache=uses_tile_cache,
        is_observable=obs_data.get("is_observable"),
        unrelated_fired=obs_data.get("unrelated_on_change_fired"),
    )

    def _check() -> None:
        assert stats_off.get("supports_include_clipping") is True
        assert stats_off.get("clipping_nil_when_disabled") is True
        assert stats_on.get("clipping_present_when_enabled") is True
        assert has_iosurface, "Mac IOSurface + CAMetalLayer zero-copy display not wired"
        assert uses_tile_cache, "Mac 1:1 inspection does not use ViewportTileCache + sony2fuji_pyramid_tiles"
        assert obs_data.get("is_observable") is True and obs_data.get("unrelated_on_change_fired") is False

    phase.strict_gate(
        "T4-07",
        _check,
        "Mac 1:1 inspection requires ViewportTileCache, conditional clipping, IOSurface pass-through, and @Observable",
    )


# ============================================================================
# T4-08: Windows Hardware D3D11 + DirectML (125) vs WARP (207)
# ============================================================================


@pytest.mark.tier4
@pytest.mark.feature("F10")
@pytest.mark.post_opt_strict
@pytest.mark.remote_win
def test_t4_08(e2e_config, cabi_driver, client_runners, e2e_tmp, phase) -> None:
    """T4-08: Host parity baseline + remote Windows WARP (207) & hardware D3D11/DirectML (125) gate."""
    arw = e2e_config.sample_dsc06251_arw()
    host_ref = cabi_driver.run("render-sdr", ["--input", str(arw), "--gpu", "off", "--preview-edge", "512", "--chroma-mode", "2"])
    assert host_ref.ok

    ct = subprocess.run(
        ["ctest", "--test-dir", str(e2e_config.build_dir), "--output-on-failure", "-R", "^d3d11_shader_cache$"],
        cwd=str(e2e_config.effective_repo_root),
        capture_output=True,
        text=True,
        check=False,
    )
    assert ct.returncode == 0

    repo = e2e_config.effective_repo_root
    ctrl_dir = repo / "RawLabWindows/MainWindow/Controllers"
    expected_ctrls = (
        "EditorDocumentController.cs",
        "PreviewRenderCoordinator.cs",
        "InspectorToolController.cs",
        "ToolPaletteBuilder.cs",
        "CanvasInteractionController.cs",
        "WorkspaceLibraryController.cs",
    )
    missing_ctrls = [c for c in expected_ctrls if not (ctrl_dir / c).is_file()]
    has_decomp_tests = (repo / "RawLabWindows/tests/MainWindowDecompositionTests.cs").is_file()
    phase.record_metrics(
        host_ref_fnv=host_ref.data["fnv1a64"],
        d3d11_cache_ctest_rc=ct.returncode,
        decomposed_controller_count=len(expected_ctrls) - len(missing_ctrls),
        missing_controllers=",".join(missing_ctrls) or "none",
        has_decomp_tests=has_decomp_tests,
        win_profiles=",".join(client_runners.win_profiles) or "none",
    )

    has_win = client_runners.has_win_profile("207") or client_runners.has_win_profile("125")
    phase.require_env(
        "T4-08",
        "windows",
        has_win,
        f"win_profiles={client_runners.win_profiles!r}",
        "Remote Windows profiles (207/125) not requested; pass --win-profiles 207,125 to run D3D11/DirectML verification",
    )

    def _check() -> None:
        if client_runners.has_win_profile("207"):
            r207 = client_runners.run_windows_build_remote(
                "207",
                models=True,
                verify_args=["--ctest-filter", "^(gpu_photo|d3d11_shader|d3d11_shader_cache|d3d11_wave3b_gpu)$"],
            )
            assert r207.ok, f"Windows 207 failed:\n{r207.stdout[-1500:]}"
        if client_runners.has_win_profile("125"):
            r125 = client_runners.run_windows_build_remote(
                "125",
                models=True,
                verify_args=[
                    "--ctest-filter",
                    "^(gpu_photo|d3d11_shader|d3d11_shader_cache|d3d11_wave3b_gpu|dualdn_gpu_policy|dualdn_geometry|dualdn_package)$",
                ],
            )
            assert r125.ok, f"Windows 125 failed:\n{r125.stdout[-1500:]}"
        assert not missing_ctrls, f"Missing decomposed WPF MainWindow controllers: {missing_ctrls}"
        assert has_decomp_tests, "MainWindowDecompositionTests.cs missing"

    phase.strict_gate(
        "T4-08",
        _check,
        "Windows D3D11 + DirectML (125) and WARP (207) must pass GPU Force + DualDn + decomposed WPF checks",
    )


# ============================================================================
# T4-09: Android Host + NDK + HDR Native + Camera JNI Workflow
# ============================================================================


@pytest.mark.tier4
@pytest.mark.feature("F02")
@pytest.mark.post_opt_strict
@pytest.mark.hw_device("android")
def test_t4_09(e2e_config, cabi_driver, client_runners, e2e_tmp, phase) -> None:
    """T4-09: Android Gradle unit/host-JNI + jni-session-lock + NDK build + HDR native bridge + optional adb device."""
    gradle_res = client_runners.run_android_unit_tests(["--max-workers=1", *F02_ANDROID_UNIT_TEST_FILTERS])
    lock_res = client_runners.run_android_script("jni-session-lock.sh")
    ndk_res = client_runners.run_android_script("ndk-compile.sh")
    assert gradle_res.ok, f"Gradle :app:testDebugUnitTest failed:\n{gradle_res.stdout[-2000:]}\n{gradle_res.stderr[-1000:]}"
    assert (gradle_res.tests_executed or 0) > 0, (
        f"Expected >0 Android F02 HDR/JNI unit tests to execute, got {gradle_res.tests_executed}"
    )
    assert lock_res.ok, f"jni-session-lock.sh failed:\n{lock_res.stdout}\n{lock_res.stderr}"
    assert ndk_res.ok, f"ndk-compile.sh failed:\n{ndk_res.stderr[-1500:]}"

    disp_res = cabi_driver.run_json_payload(
        "hdr-display",
        {
            "width": 2,
            "height": 1,
            "hdr": [0.002, 0.005, 0.001, 1.5, 1.4, 1.2],
            "sdr": [0.002, 0.005, 0.001, 1.0, 0.9, 0.8],
            "display_headroom": 4.0,
            "content_headroom": 4.0,
            "flags": 12,
        },
        e2e_tmp,
    )
    assert disp_res.ok and disp_res.data["display_status"] == 0

    hdr_native_kt = (e2e_config.effective_repo_root / "RawLabAndroid/app/src/main/java/com/rawlab/android/engine/HDRNative.kt").read_text(
        encoding="utf-8"
    )
    jni_hdr_cpp = (e2e_config.effective_repo_root / "RawLabAndroid/app/src/main/cpp/jni_hdr_display.cpp").read_text(
        encoding="utf-8"
    )
    gpu_dir = e2e_config.effective_repo_root / "lutools/src/backends/gpu/gles"
    gles_txt = "\n".join(
        (gpu_dir / fname).read_text(encoding="utf-8", errors="replace")
        for fname in ("gles_photo_context.cpp", "gles_program_cache.h")
        if (gpu_dir / fname).is_file()
    )

    uses_jvm_arrays = "fun displayRows(hdr: FloatArray" in hdr_native_kt and "fun hdrPlane(): FloatArray" in hdr_native_kt
    has_direct_native = (
        "AndroidBitmap_lockPixels" in jni_hdr_cpp or "AHardwareBuffer_lock" in jni_hdr_cpp
    ) and "sony2fuji_hdr_display_into" in jni_hdr_cpp
    has_prog_bin = "glProgramBinary" in gles_txt

    avail, probe_out = client_runners.probe_adb_physical_device(adb_port=5039)
    if not avail:
        avail, probe_out = client_runners.probe_adb_physical_device(adb_port=5037)

    phase.record_metrics(
        gradle_ms=gradle_res.wall_ms,
        gradle_tests_executed=gradle_res.tests_executed,
        jni_lock_ms=lock_res.wall_ms,
        ndk_compile_ms=ndk_res.wall_ms,
        uses_jvm_array_roundtrip=uses_jvm_arrays,
        has_direct_native_hdr_output=has_direct_native,
        has_glProgramBinary=has_prog_bin,
        adb_device_attached=avail,
    )

    def _check() -> None:
        assert not uses_jvm_arrays, "HDRNative.kt still performs JVM FloatArray/ShortArray round-trip"
        assert has_direct_native, "jni_hdr_display.cpp lacks direct Bitmap/AHardwareBuffer HDR output"
        assert has_prog_bin, "gles_photo_context.cpp / gles_program_cache.h lacks glProgramBinary persistent shader cache"

    phase.strict_gate(
        "T4-09",
        _check,
        "Android HDR native bridge must bypass JVM FloatArray/ShortArray and enable glProgramBinary shader cache",
    )

    phase.require_hw(
        "T4-09",
        "android",
        avail,
        probe_out,
        "No physical Android device attached for on-device AHardwareBuffer/GLES execution",
    )


# ============================================================================
# T4-10: iOS Simulator + Core/RawLabKit + Viewport Tile Workflow
# ============================================================================


@pytest.mark.tier4
@pytest.mark.feature("F20")
@pytest.mark.post_opt_strict
def test_t4_10(e2e_config, client_runners, e2e_tmp, phase) -> None:
    """T4-10: iOS model/viewport/batch/camera scripts + RawLabKit swift test + iOS Simulator build-for-testing + F18/F20 checks."""
    ios_scripts = (
        "viewing-state.sh",
        "ios-inspection-suite.sh",
        "editor-coordinator.sh",
        "retention.sh",
        "batch-export.sh",
        "edit-records.sh",
        "camera-protocol.sh",
    )
    ios_script_ms: dict[str, float] = {}
    for sname in ios_scripts:
        sres = _run_apple_script_cached(
            client_runners,
            e2e_config,
            is_ios=True,
            script_name=sname,
            work_dir=e2e_tmp / f"ios_{sname.removesuffix('.sh')}",
            timeout=900.0,
        )
        assert sres.ok, f"RawLab/tests/{sname} failed:\n{sres.stdout[-1500:]}\n{sres.stderr[-1500:]}"
        ios_script_ms[sname] = sres.wall_ms

    swift_res = client_runners.run_swift_test()
    assert swift_res.ok, f"swift test failed:\n{swift_res.stdout[-1500:]}"

    # Verify iOS Simulator build-for-testing compiles cleanly against RawLab.xcodeproj
    derived_dir = e2e_tmp / "ios_derived"
    xb_cmd = [
        "xcodebuild",
        "-project", str(e2e_config.effective_repo_root / "RawLab/RawLab.xcodeproj"),
        "-scheme", "RawLab",
        "-configuration", "Debug",
        "-sdk", "iphonesimulator",
        "-destination", "generic/platform=iOS Simulator",
        "-derivedDataPath", str(derived_dir),
        "ARCHS=arm64",
        "ONLY_ACTIVE_ARCH=YES",
        "CODE_SIGNING_ALLOWED=NO",
        "build-for-testing",
    ]
    xb_res = subprocess.run(xb_cmd, cwd=str(e2e_config.effective_repo_root), capture_output=True, text=True, timeout=900.0, check=False)
    assert xb_res.returncode == 0, f"xcodebuild build-for-testing failed:\n{xb_res.stdout[-1500:]}\n{xb_res.stderr[-1500:]}"

    vp_engine = (e2e_config.effective_repo_root / "RawLab/RawLab/Core/ViewModel/ViewportRenderEngine.swift").read_text(
        encoding="utf-8", errors="replace"
    )
    pins_parent_cg = "fullCG.cropping(to:" in vp_engine

    ios_coord = (e2e_config.effective_repo_root / "RawLab/RawLab/UI/EditorState/EditorCoordinator.swift").read_text(
        encoding="utf-8", errors="replace"
    )
    ios_vms = list((e2e_config.effective_repo_root / "RawLab/RawLab").rglob("*ViewModel*.swift"))
    ios_published = ios_coord.count("@Published") + sum(
        p.read_text(encoding="utf-8", errors="replace").count("@Published") for p in ios_vms
    )

    phys_avail, phys_out = client_runners.probe_ios_physical_device()
    phase.record_metrics(
        ios_scripts_count=len(ios_scripts),
        ios_scripts_total_ms=round(sum(ios_script_ms.values()), 1),
        swift_test_ms=swift_res.wall_ms,
        xcodebuild_ok=True,
        pins_parent_cgimage=pins_parent_cg,
        ios_published_count=ios_published,
        ios_physical_device_attached=phys_avail,
    )

    def _check() -> None:
        assert not pins_parent_cg, "iOS ViewportRenderEngine still uses fullCG.cropping(to:) pinning parent buffer"
        assert ios_published == 0, f"iOS EditorCoordinator/ViewModels still declare {ios_published} @Published fields"

    phase.strict_gate(
        "T4-10",
        _check,
        "iOS ViewportRenderEngine must detach tile CGImage from parent buffer and adopt @Observable (0 @Published)",
    )


# ============================================================================
# T4-11: Sigma X3F (normal-v1 + legacy) & JXL-DNG Mixed Library Stress
# ============================================================================


@pytest.mark.tier4
@pytest.mark.feature("F09")
@pytest.mark.post_opt_strict
def test_t4_11(e2e_config, cli_driver, cabi_driver, oracle, e2e_tmp, phase) -> None:
    """T4-11: 5 X3F + 5 JXL-DNG concurrent library stress + normal-v1/legacy X3F + isolated GUI sync."""
    x3f_candidates = sorted(e2e_config.cache_raw_reference_dir.glob("*.X3F"))[:5]
    if not x3f_candidates:
        x3f_candidates = [e2e_config.sample_x3f()]
    while len(x3f_candidates) < 5:
        x3f_candidates.append(x3f_candidates[0])

    jxl_names = (
        "linear-jxl.dng",
        "linear-jxl-gain.dng",
        "linear-jxl-channel-levels.dng",
        "linear-jxl-crop-gain.dng",
        "linear-jxl-stage1.dng",
    )
    jxl_candidates = [e2e_config.fixture(n) for n in jxl_names]
    all_10 = [*x3f_candidates, *jxl_candidates]

    args = ["--gpu", "off", "--long-edge", "512"]
    for p in all_10:
        args.extend(["--path", str(p)])

    res_def = cabi_driver.run("concurrent-sessions", args, timeout=300.0)
    res_cap = cabi_driver.run("concurrent-sessions", args, env={"SONY2FUJI_MAX_THREADS": "2", "RAWLAB_MAX_THREADS": "2"}, timeout=300.0)
    assert res_def.ok and res_cap.ok
    assert res_def.data["statuses"] == [0] * 10
    assert res_cap.data["statuses"] == [0] * 10

    # Verify CLI X3F normal-v1 & legacy plus JXL-DNG vs uncompressed DNG parity
    x3f_sample = x3f_candidates[0]
    out_nv1 = e2e_tmp / "x3f_nv1.png"
    out_leg = e2e_tmp / "x3f_leg.png"
    for mode, out_p in (("normal-v1", out_nv1), ("legacy", out_leg)):
        rec = _write_json(
            e2e_tmp / f"x3f_{mode}.json",
            {
                "schema_version": 7,
                "processing": {"family": "rawlab", "version": 2, "quality": "standard"},
                "x3f_mode": mode,
                "input": {"path": str(x3f_sample), "type": "raw"},
                "edits": {"exposure": {"mode": "preview", "ev": 0.0}},
                "output": {"path": str(out_p), "format": "png"},
            },
        )
        pr = cli_driver.preview(rec, out_p, long_edge=512)
        assert pr.ok, pr.stderr
        w, h, _ = oracle.decode_image_rgb8(out_p)
        assert w > 0 and h > 0

    out_jxl = e2e_tmp / "jxl.png"
    out_unc = e2e_tmp / "unc.png"
    for inp, out_p, tag in ((e2e_config.fixture("linear-jxl.dng"), out_jxl, "jxl"), (e2e_config.fixture("linear-uncompressed.dng"), out_unc, "unc")):
        rec = _write_json(
            e2e_tmp / f"{tag}.json",
            {
                "schema_version": 5,
                "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
                "input": {"path": str(inp), "type": "raw"},
                "edits": {"exposure": {"mode": "scene", "ev": 0.0}},
                "output": {"path": str(out_p), "format": "png"},
            },
        )
        assert cli_driver.export(rec).ok
    jxl_cmp = oracle.compare_image_files(out_jxl, out_unc)
    assert jxl_cmp.max_diff == 0

    # Sync edits for all 10 files into an isolated store with zero cross-contamination
    data_dir = e2e_tmp / "mixed_appdata"
    for idx, p in enumerate(all_10):
        # Create unique copy paths in e2e_tmp if any duplicate fallback paths exist
        copy_p = e2e_tmp / f"lib_{idx:02d}{p.suffix}"
        shutil.copy2(p, copy_p)
        req = _write_json(
            e2e_tmp / f"sync_{idx:02d}.json",
            {
                "data_dir": str(data_dir),
                "photo_path": str(copy_p),
                "is_raster": False,
                "adjustments": {"exposure": round(0.1 * idx, 2), "processing_version": 2 if p.suffix.lower() == ".x3f" else 3},
            },
        )
        sr = cli_driver.sync_photo_edit(req)
        assert sr.ok, sr.stderr

    cpu_cnt = os.cpu_count() or 4
    thread_cap = 3 * cpu_cnt + 8
    peak_def = int(res_def.data["peak_live_threads"])
    peak_cap = int(res_cap.data["peak_live_threads"])
    has_global_pool = any(
        (e2e_config.effective_repo_root / rel).is_file()
        for rel in (
            "lutools/src/base/cpu_executor.h",
            "lutools/src/core/thread_pool.h",
            "lutools/src/core/global_thread_pool.h",
        )
    )

    phase.record_metrics(
        cpu_count=cpu_cnt,
        thread_bound=thread_cap,
        peak_threads_default=peak_def,
        peak_threads_max2=peak_cap,
        default_rss_mib=round(float(res_def.data["max_rss_mib"]), 2),
        jxl_vs_unc_max_diff=jxl_cmp.max_diff,
        has_global_pool=has_global_pool,
    )

    def _check() -> None:
        assert peak_def <= thread_cap, f"peak_live_threads {peak_def} > {thread_cap}"
        assert has_global_pool and peak_cap < peak_def, (
            "Global thread pool unification not active under mixed X3F/JXL-DNG stress"
        )

    phase.strict_gate(
        "T4-11",
        _check,
        "10-session X3F + JXL-DNG stress must obey unified global thread-pool concurrency budget",
    )


# ============================================================================
# T4-12: Full CI Contract & Regression Shield Gate
# ============================================================================


@pytest.mark.tier4
@pytest.mark.feature("F16")
@pytest.mark.parity_always
def test_t4_12(e2e_config, client_runners, e2e_tmp, phase) -> None:
    """T4-12: Full structural CI contract & generator gate (non-recursive; safe inside pytest)."""
    repo = e2e_config.effective_repo_root

    # 1. Spec, localization, version, and catalog --check gates
    gen_checks = [
        "scripts/specs/generate.py",
        "scripts/localization/generate.py",
        "scripts/version/generate.py",
        "scripts/catalog/generate.py",
    ]
    for script_rel in gen_checks:
        res = subprocess.run(
            [sys.executable, str(repo / script_rel), "--check"],
            cwd=str(repo),
            capture_output=True,
            text=True,
            timeout=60.0,
            check=False,
        )
        assert res.returncode == 0, f"{script_rel} --check failed:\n{res.stdout}\n{res.stderr}"

    # 2. CTest inventory check against build_dir
    plat = "macos" if platform.system() == "Darwin" else ("windows" if platform.system() == "Windows" else "linux")
    ctest_inv = subprocess.run(
        [
            sys.executable,
            str(repo / "scripts/ci/check_ctest_inventory.py"),
            "--build-dir", str(e2e_config.build_dir),
            "--platform", plat,
        ],
        cwd=str(repo),
        capture_output=True,
        text=True,
        timeout=60.0,
        check=False,
    )
    assert ctest_inv.returncode == 0, f"check_ctest_inventory.py failed:\n{ctest_inv.stdout}\n{ctest_inv.stderr}"

    # 3. ABI layout generator diff check into isolated e2e_tmp
    abi_out = e2e_tmp / "abi-layout-v1.json"
    abi_proc = subprocess.run(
        ["bash", str(e2e_config.shared_fixture("generate-abi-layout.sh"))],
        cwd=str(repo),
        env={**os.environ, "ABI_LAYOUT_OUT": str(abi_out)},
        capture_output=True,
        text=True,
        timeout=60.0,
        check=False,
    )
    assert abi_proc.returncode == 0, f"generate-abi-layout.sh failed:\n{abi_proc.stderr}"
    assert abi_out.read_text(encoding="utf-8") == e2e_config.shared_fixture("abi-layout-v1.json").read_text(
        encoding="utf-8"
    ), "Generated ABI layout differs from Shared/fixtures/abi-layout-v1.json"

    # 4. MCP unit test suite (if tools/mcp/tests is present)
    mcp_tests_dir = repo / "tools/mcp/tests"
    mcp_rc = 0
    if mcp_tests_dir.is_dir():
        venv_candidates = (
            repo / "tools/mcp/.venv/bin/python",
            e2e_config.repo_root / "tools/mcp/.venv/bin/python",
        )
        mcp_py = next((str(p) for p in venv_candidates if p.is_file()), sys.executable)
        mcp_proc = subprocess.run(
            [mcp_py, "-m", "unittest", "discover", "-s", str(mcp_tests_dir), "-v"],
            cwd=str(repo),
            env={**os.environ, "PYTHONPATH": str(repo / "tools/mcp/src")},
            capture_output=True,
            text=True,
            timeout=180.0,
            check=False,
        )
        mcp_rc = mcp_proc.returncode
        assert mcp_rc == 0, f"tools/mcp/tests failed:\n{mcp_proc.stdout[-1500:]}\n{mcp_proc.stderr[-1500:]}"

    # 5. Non-recursive CI contract pytest modules (excludes tests/e2e_perf/suites/ to prevent recursive deadlock)
    ci_test_files = [
        "scripts/ci/test_adjustment_fields_spec.py",
        "scripts/ci/test_decimal_transfer_vectors.py",
        "scripts/ci/test_transfer_scenarios.py",
        "scripts/ci/test_edit_records.py",
        "scripts/ci/test_reset_scenarios.py",
        "scripts/ci/test_abi_layout.py",
        "scripts/ci/test_single_param_channel.py",
        "scripts/ci/test_python_discovery.py",
        "scripts/ci/test_repo_paths.py",
        "scripts/ci/test_doc_links.py",
        "scripts/ci/test_ctest_inventory.py",
        "scripts/ci/test_cpp_portability_guards.py",
        "scripts/ci/test_apple_shell_ownership.py",
        "scripts/ci/test_mac_shell_hygiene.py",
        "scripts/ci/test_versioning.py",
    ]
    ci_res = client_runners.run_ci_pytest(ci_test_files)
    assert ci_res.ok, f"CI contract pytest failed:\n{ci_res.stdout[-2000:]}\n{ci_res.stderr[-1000:]}"

    win_contract_rc = None
    if client_runners.win_profiles:
        for prof in client_runners.win_profiles:
            wres = client_runners.run_windows_build_remote(prof, verify_args=["--models"])
            win_contract_rc = wres.returncode
            assert wres.ok, f"Windows {prof} contract checks failed:\n{wres.stdout[-1500:]}"

    phase.record_metrics(
        gen_checks=len(gen_checks),
        ctest_inventory_rc=ctest_inv.returncode,
        abi_layout_identical=True,
        mcp_tests_rc=mcp_rc,
        ci_pytest_files=len(ci_test_files),
        ci_pytest_ms=ci_res.wall_ms,
        win_contract_rc=win_contract_rc,
    )
