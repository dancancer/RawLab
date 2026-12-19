"""Tier 3 Opaque-Box E2E Suite — Pairwise Cross-Feature Combination Tests (T3-01..T3-24)."""

from __future__ import annotations

import base64
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
from typing import Any

import pytest

from tests.e2e_perf.config import canonical_mac_path

_AI_PROBE_CACHE: dict[str, Any] = {}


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
) -> Any:
    swiftpm_cache = e2e_config.tmp_root / "swiftpm_cache"
    swiftpm_cache.mkdir(parents=True, exist_ok=True)
    prev = os.environ.get("RAWLAB_SWIFTPM_CACHE")
    os.environ["RAWLAB_SWIFTPM_CACHE"] = str(swiftpm_cache)
    try:
        if is_ios:
            return client_runners.run_ios_script(script_name, args=args, work_dir=work_dir)
        return client_runners.run_mac_script(script_name, args=args, work_dir=work_dir)
    finally:
        if prev is None:
            os.environ.pop("RAWLAB_SWIFTPM_CACHE", None)
        else:
            os.environ["RAWLAB_SWIFTPM_CACHE"] = prev


def _get_or_run_ai_probe(e2e_config, cabi_driver) -> Any:
    cached = _AI_PROBE_CACHE.get("dsc06251")
    if cached is not None:
        return cached
    arw = e2e_config.sample_dsc06251_arw()
    model_dir = e2e_config.sample_ai_model_dir()
    cache_dir = e2e_config.tmp_root / "ai_cache_shared"
    cache_dir.mkdir(parents=True, exist_ok=True)
    res = cabi_driver.run(
        "ai-probe",
        [
            "--input", str(arw),
            "--model-dir", str(model_dir),
            "--cache-dir", str(cache_dir),
        ],
        timeout=360.0,
    )
    _AI_PROBE_CACHE["dsc06251"] = res
    return res


def _has_unified_store(data_dir: Path) -> bool:
    for pattern in ("*.sqlite", "*.sqlite3", "*.db", "*.wal", "edits_v2*", "shards"):
        if list(data_dir.rglob(pattern)):
            return True
    return False


def _inspect_unified_store_records(data_dir: Path, photo_path: Path) -> tuple[list[str], int]:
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


def _v5_guidance_recipe(
    input_path: Path,
    out_path: Path,
    *,
    ev: float = 0.0,
    highlights: float = -0.4,
    shadows: float = 0.5,
    temp_k: float | None = None,
    dehaze: float = 0.4,
    clarity: float = 0.35,
    chroma_mode: int = 1,
) -> dict[str, Any]:
    wb: dict[str, Any] = {"mode": "camera"}
    if temp_k is not None:
        wb = {"mode": "temperature", "temperature_kelvin": temp_k, "tint": 0.0}
    return {
        "schema_version": 5,
        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
        "input": {"path": str(input_path), "type": "raw"},
        "edits": {
            "exposure": {"mode": "preview", "ev": ev},
            "white_balance": wb,
            "tone": {"highlights": highlights, "shadows": shadows},
            "effects": {"dehaze": dehaze, "clarity": clarity},
            "denoise": {"chroma_mode": chroma_mode},
        },
        "output": {"path": str(out_path), "format": "png"},
    }


# ============================================================================
# T3-01: F01 x F10 — basicToneFieldCache_ EV drag + GPU guidance/chromaDenoise
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F01")
@pytest.mark.feature("F10")
@pytest.mark.post_opt_strict
def test_t3_01(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    dummy_out = e2e_tmp / "out.png"

    ev_steps = [
        {
            "edit_json": _v5_guidance_recipe(arw, dummy_out, ev=ev, highlights=-0.45, shadows=0.55),
            "compare_fresh": (idx in (0, 2, 5)),
            "ref_gpu": "off",
        }
        for idx, ev in enumerate([-0.6, -0.3, 0.0, 0.3, 0.6, 0.9])
    ]
    ev_res = cabi_driver.run_json_payload(
        "drag-loop",
        {
            "input_path": str(arw),
            "gpu": "auto",
            "preview_long_edge": 1280,
            "warmup_json": _v5_guidance_recipe(arw, dummy_out, ev=0.0, highlights=-0.45, shadows=0.55),
            "steps": ev_steps,
        },
        e2e_tmp,
    )
    assert ev_res.ok, ev_res.data
    assert all(s["status"] == 0 for s in ev_res.data["steps"])
    assert ev_res.data["raw_decode_delta"] == 0
    assert ev_res.data["max_rmse_u8_vs_ref"] <= 1.5

    ev_off_steps = [
        {"edit_json": _v5_guidance_recipe(arw, dummy_out, ev=ev, highlights=-0.45, shadows=0.55)}
        for ev in (-0.6, -0.3, 0.0, 0.3, 0.6, 0.9)
    ]
    ev_off_res = cabi_driver.run_json_payload(
        "drag-loop",
        {
            "input_path": str(arw),
            "gpu": "off",
            "preview_long_edge": 1280,
            "warmup_json": _v5_guidance_recipe(arw, dummy_out, ev=0.0, highlights=-0.45, shadows=0.55),
            "steps": ev_off_steps,
        },
        e2e_tmp,
    )
    assert ev_off_res.ok, ev_off_res.data
    assert ev_off_res.data["raw_decode_delta"] == 0

    rebuild_steps = [
        {
            "edit_json": _v5_guidance_recipe(arw, dummy_out, ev=0.0, highlights=-0.5 + 0.1 * i, shadows=0.5 - 0.1 * i),
        }
        for i in range(6)
    ]
    rebuild_res = cabi_driver.run_json_payload(
        "drag-loop",
        {
            "input_path": str(arw),
            "gpu": "off",
            "preview_long_edge": 1280,
            "warmup_json": _v5_guidance_recipe(arw, dummy_out, ev=0.0, highlights=-0.6, shadows=0.6),
            "steps": rebuild_steps,
        },
        e2e_tmp,
    )
    assert rebuild_res.ok, rebuild_res.data

    ct = subprocess.run(
        ["ctest", "--test-dir", str(e2e_config.build_dir), "--output-on-failure", "-R", "^basic_tone_field_cache$"],
        cwd=str(e2e_config.effective_repo_root),
        capture_output=True,
        text=True,
        check=False,
    )

    force_recipe = _write_json(
        e2e_tmp / "t3_01_force.json",
        _v5_guidance_recipe(arw, dummy_out, ev=0.25, highlights=-0.45, shadows=0.55, chroma_mode=2),
    )
    force_res = cabi_driver.run(
        "render-sdr",
        ["--input", str(arw), "--gpu", "force", "--preview-edge", "512", "--chroma-mode", "2", "--edit-json-file", str(force_recipe)],
    )
    fast_q = cabi_driver.run(
        "render-sdr",
        ["--input", str(arw), "--width", "4672", "--height", "7008", "--gpu", "force", "--chroma-mode", "2", "--check-fast-gpu", "--edit-json-file", str(force_recipe)],
    )

    ev_med = float(ev_res.data["stats"]["median_ms"])
    ev_off_med = float(ev_off_res.data["stats"]["median_ms"])
    reb_med = float(rebuild_res.data["stats"]["median_ms"])
    speed_ratio = ev_med / max(reb_med, 1e-6)
    fast_supported = bool(fast_q.data.get("fast_full_res_gpu_supported"))

    phase.record_metrics(
        max_rmse_u8=round(ev_res.data["max_rmse_u8_vs_ref"], 4),
        ev_drag_median_ms=round(ev_med, 2),
        ev_off_median_ms=round(ev_off_med, 2),
        rebuild_off_median_ms=round(reb_med, 2),
        speedup_ratio=round(speed_ratio, 4),
        basic_tone_cache_ctest_rc=ct.returncode,
        force_status=force_res.data.get("status"),
        force_backend=force_res.data.get("backend"),
        fast_full_res_gpu_supported=fast_supported,
    )

    def _check() -> None:
        assert ct.returncode == 0, f"basic_tone_field_cache CTest failed:\n{ct.stdout}\n{ct.stderr}"
        assert force_res.ok and force_res.data.get("status") == 0
        assert force_res.data.get("backend") in ("metal", "d3d11")
        assert fast_supported is True, "GPU guidance + chromaDenoise still triggers CPU readback"
        assert speed_ratio <= 0.60, f"Metal EV drag {ev_med:.2f}ms / CPU render {reb_med:.2f}ms = {speed_ratio:.3f} > 0.60"

    phase.strict_gate(
        "T3-01",
        _check,
        "F01 x F10: EV drag must hit basicToneFieldCache_ while guidance + chromaDenoise execute on GPU",
    )


# ============================================================================
# T3-02: F01 x F17 — 60-frame EV/WB drag via binary param channel
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F01")
@pytest.mark.feature("F17")
@pytest.mark.post_opt_strict
def test_t3_02(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    dummy_out = e2e_tmp / "out.png"

    def _tone_wb_recipe(ev: float, temp_k: float) -> dict[str, Any]:
        return {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(arw), "type": "raw"},
            "edits": {
                "exposure": {"mode": "preview", "ev": ev},
                "white_balance": {"mode": "temperature", "temperature_kelvin": temp_k, "tint": 0.0},
                "tone": {"highlights": -0.5, "shadows": 0.6},
            },
            "output": {"path": str(dummy_out), "format": "png"},
        }

    steps = [
        {
            "edit_json": _tone_wb_recipe(-0.8 + 0.03 * i, 4800.0 + 40.0 * i),
            "compare_fresh": (i in (0, 29, 59)),
            "ref_gpu": "off",
        }
        for i in range(60)
    ]
    drag_res = cabi_driver.run_json_payload(
        "drag-loop",
        {
            "input_path": str(arw),
            "gpu": "auto",
            "preview_long_edge": 512,
            "interactive_preview": True,
            "viewport_preview": True,
            "warmup_json": _tone_wb_recipe(0.0, 5500.0),
            "steps": steps,
        },
        e2e_tmp,
        timeout=240.0,
    )
    assert drag_res.ok, drag_res.data
    assert all(s["status"] == 0 for s in drag_res.data["steps"])
    assert drag_res.data["max_rmse_u8_vs_ref"] <= 1.5

    bp = cabi_driver.run("binary-params")
    us = cabi_driver.run("unified-session")
    med_ms = float(drag_res.data["stats"]["median_ms"])
    p95_ms = float(drag_res.data["stats"]["p95_ms"])

    phase.record_metrics(
        frames=len(steps),
        drag_median_ms=round(med_ms, 2),
        drag_p95_ms=round(p95_ms, 2),
        raw_decode_delta=drag_res.data["raw_decode_delta"],
        max_rmse_u8=round(drag_res.data["max_rmse_u8_vs_ref"], 4),
        binary_params_supported=bp.data.get("supported", False),
        unified_session_supported=us.data.get("supported", False),
    )

    def _check() -> None:
        assert bp.ok and bp.data.get("supported") is True, bp.data
        assert us.ok and us.data.get("supported") is True, us.data
        assert med_ms <= 5.0, f"60-frame EV/WB drag median {med_ms:.2f}ms > 5.0ms"

    phase.strict_gate(
        "T3-02",
        _check,
        "F01 x F17: 60-frame EV/WB drag with highlights/shadows must use binary param channel at <= 5 ms/frame",
    )


# ============================================================================
# T3-03: F01 x F03 — Mac EditorModel EV drag with clipping overlay OFF vs ON
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F01")
@pytest.mark.feature("F03")
@pytest.mark.post_opt_strict
def test_t3_03(e2e_config, mac_probe, cabi_driver, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    mac_res, mac_data = mac_probe.run("render-stats", ["--input", str(arw), "--long-edge", "1280"])
    assert mac_res.ok, mac_data
    assert mac_data.get("clipping_present_when_enabled") is True
    assert float(mac_data.get("histogram_sum", 0.0)) > 0.0
    assert mac_data.get("shadows") is not None and mac_data.get("highlights") is not None

    dummy = e2e_tmp / "out.png"

    def _rec(ev: float, hi: float) -> dict[str, Any]:
        return {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(arw), "type": "raw"},
            "edits": {
                "exposure": {"mode": "preview", "ev": ev},
                "tone": {"highlights": hi, "shadows": 0.5},
            },
            "output": {"path": str(dummy), "format": "png"},
        }

    ev_res = cabi_driver.run_json_payload(
        "drag-loop",
        {
            "input_path": str(arw),
            "gpu": "auto",
            "preview_long_edge": 1280,
            "warmup_json": _rec(0.0, -0.5),
            "steps": [{"edit_json": _rec(-0.5 + 0.25 * i, -0.5)} for i in range(6)],
        },
        e2e_tmp,
    )
    ev_off_res = cabi_driver.run_json_payload(
        "drag-loop",
        {
            "input_path": str(arw),
            "gpu": "off",
            "preview_long_edge": 1280,
            "warmup_json": _rec(0.0, -0.5),
            "steps": [{"edit_json": _rec(-0.5 + 0.25 * i, -0.5)} for i in range(6)],
        },
        e2e_tmp,
    )
    reb_res = cabi_driver.run_json_payload(
        "drag-loop",
        {
            "input_path": str(arw),
            "gpu": "off",
            "preview_long_edge": 1280,
            "warmup_json": _rec(0.0, -0.6),
            "steps": [{"edit_json": _rec(0.0, -0.5 + 0.1 * i)} for i in range(6)],
        },
        e2e_tmp,
    )
    assert ev_res.ok and ev_off_res.ok and reb_res.ok
    ct = subprocess.run(
        ["ctest", "--test-dir", str(e2e_config.build_dir), "--output-on-failure", "-R", "^basic_tone_field_cache$"],
        cwd=str(e2e_config.effective_repo_root),
        capture_output=True,
        text=True,
        check=False,
    )
    ev_med = float(ev_res.data["stats"]["median_ms"])
    ev_off_med = float(ev_off_res.data["stats"]["median_ms"])
    reb_med = float(reb_res.data["stats"]["median_ms"])
    ratio = ev_med / max(reb_med, 1e-6)

    phase.record_metrics(
        supports_include_clipping=mac_data.get("supports_include_clipping"),
        clipping_nil_when_disabled=mac_data.get("clipping_nil_when_disabled"),
        ev_drag_median_ms=round(ev_med, 2),
        ev_off_median_ms=round(ev_off_med, 2),
        rebuild_off_median_ms=round(reb_med, 2),
        speedup_ratio=round(ratio, 4),
        basic_tone_cache_ctest_rc=ct.returncode,
    )

    def _check() -> None:
        assert mac_data.get("supports_include_clipping") is True
        assert mac_data.get("clipping_nil_when_disabled") is True
        assert ct.returncode == 0, f"basic_tone_field_cache CTest failed:\n{ct.stdout}\n{ct.stderr}"
        assert ev_res.data["raw_decode_delta"] == 0 and ev_off_res.data["raw_decode_delta"] == 0
        assert ratio <= 0.45, f"Metal EV drag {ev_med:.2f}ms / CPU render {reb_med:.2f}ms = {ratio:.3f} > 0.45"

    phase.strict_gate(
        "T3-03",
        _check,
        "F01 x F03: EV drag with clipping overlay OFF must skip both basicToneFieldCache_ rebuild and clipping mask alloc",
    )


# ============================================================================
# T3-04: F02 x F13 — Android HDR GPU pipeline + direct Bitmap/HardwareBuffer output
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F02")
@pytest.mark.feature("F13")
@pytest.mark.post_opt_strict
def test_t3_04(e2e_config, cabi_driver, client_runners, e2e_tmp, phase) -> None:
    hdr_jpg = e2e_config.fixture("hdr/apple-legacy-macos26.jpg")
    hdr_ref = cabi_driver.run("hdr-render", ["--input", str(hdr_jpg), "--gpu", "off"])
    assert hdr_ref.ok, hdr_ref.data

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
    assert disp_res.ok, disp_res.data

    and_unit = client_runners.run_android_unit_tests(
        ["--tests", "*HDRDisplayControllerTest*", "--tests", "*HDRNativeRequestTest*"]
    )
    assert and_unit.ok, f"Android HDR unit tests failed:\n{and_unit.stdout[-1500:]}"

    ndk_res = client_runners.run_android_script("ndk-compile.sh")
    assert ndk_res.ok, f"ndk-compile.sh failed:\n{ndk_res.stderr[-1500:]}"

    jni_cpp = (e2e_config.effective_repo_root / "RawLabAndroid/app/src/main/cpp/jni_hdr_display.cpp").read_text(encoding="utf-8")
    hdr_native_kt = (e2e_config.effective_repo_root / "RawLabAndroid/app/src/main/java/com/rawlab/android/engine/HDRNative.kt").read_text(encoding="utf-8")
    hdr_render_cpp = (e2e_config.effective_repo_root / "lutools/src/pipeline/hdr/hdr_rendering.cpp").read_text(encoding="utf-8")

    has_direct_native = (
        ("AndroidBitmap_lockPixels" in jni_cpp or "AHardwareBuffer_lock" in jni_cpp)
        and "sony2fuji_hdr_display_into" in jni_cpp
    )
    avoids_jvm_arrays = not (
        "fun displayRows(hdr: FloatArray" in hdr_native_kt and "fun hdrPlane(): FloatArray" in hdr_native_kt
    )
    has_gles_hdr = ("gles" in hdr_render_cpp.lower() and "gpu" in hdr_render_cpp.lower()) or bool(
        list((e2e_config.effective_repo_root / "lutools/src/backends/gpu/gles").glob("*hdr*"))
    )

    phase.record_metrics(
        and_unit_rc=and_unit.returncode,
        ndk_compile_ms=ndk_res.wall_ms,
        has_direct_native_output=has_direct_native,
        avoids_jvm_array_roundtrip=avoids_jvm_arrays,
        has_gles_hdr_gpu=has_gles_hdr,
    )

    def _check() -> None:
        assert has_direct_native, "jni_hdr_display.cpp lacks direct Bitmap/AHardwareBuffer output"
        assert avoids_jvm_arrays, "HDRNative.kt still performs JVM FloatArray/ShortArray round-trip"
        assert has_gles_hdr, "Android GLES HDR GPU pipeline not yet ported"

    phase.strict_gate(
        "T3-04",
        _check,
        "F02 x F13: Android HDR GPU pipeline must feed direct native Bitmap/AHardwareBuffer output",
    )


# ============================================================================
# T3-05: F04 x F10 — CLI Auto + MCP persistent worker with chromaDenoise + clarity + dehaze
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F04")
@pytest.mark.feature("F10")
@pytest.mark.post_opt_strict
def test_t3_05(e2e_config, cli_driver, cabi_driver, mcp_driver_factory, oracle, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    dng = e2e_config.fixture("linear-uncompressed.dng")
    cli_png = e2e_tmp / "cli_prev.png"
    mcp_png_1 = e2e_tmp / "mcp_prev_1.png"
    mcp_png_2 = e2e_tmp / "mcp_prev_2.png"

    recipe_path = _write_json(
        e2e_tmp / "f04_f10.json",
        _v5_guidance_recipe(arw, e2e_tmp / "unused.png", ev=0.1, highlights=-0.35, shadows=0.45, dehaze=0.4, clarity=0.35, chroma_mode=1),
    )
    cli_res = cli_driver.preview(recipe_path, cli_png, long_edge=512)
    assert cli_res.ok and cli_png.is_file(), cli_res.stderr

    with mcp_driver_factory.open(
        read_roots=[arw.parent, e2e_tmp],
        write_roots=[e2e_tmp],
        work_dir=e2e_tmp / "mcp_work",
    ) as mcp:
        startup_spawns = mcp.spawn_count()
        r1 = mcp.call_tool("render_preview", {"recipe_path": str(recipe_path), "output_path": str(mcp_png_1), "long_edge": 512})
        r2 = mcp.call_tool("render_preview", {"recipe_path": str(recipe_path), "output_path": str(mcp_png_2), "long_edge": 512})
        tool_spawns = mcp.spawn_count() - startup_spawns

    assert not r1.is_error and not r2.is_error
    assert mcp_png_1.is_file() and mcp_png_2.is_file()
    cmp = oracle.compare_image_files(cli_png, mcp_png_1)
    assert cmp.max_diff == 0

    gpu_def = cabi_driver.run("gpu-default", ["--input", str(dng)])
    fast_q = cabi_driver.run(
        "render-sdr",
        ["--input", str(arw), "--width", "4672", "--height", "7008", "--gpu", "force", "--chroma-mode", "1", "--check-fast-gpu", "--edit-json-file", str(recipe_path)],
    )
    fast_supported = bool(fast_q.data.get("fast_full_res_gpu_supported"))

    phase.record_metrics(
        cli_vs_mcp_max_diff=cmp.max_diff,
        tool_spawns=tool_spawns,
        gpu_default_backend=gpu_def.data.get("backend"),
        fast_full_res_gpu_supported=fast_supported,
    )

    def _check() -> None:
        assert tool_spawns <= 1, f"MCP spawned {tool_spawns} workers (>1)"
        assert gpu_def.ok and gpu_def.data.get("backend") in ("metal", "d3d11")
        assert fast_supported is True

    phase.strict_gate(
        "T3-05",
        _check,
        "F04 x F10: MCP persistent worker + GpuMode::Auto default must run guidance + chromaDenoise on GPU",
    )


# ============================================================================
# T3-06: F04 x F15 — MCP --enable-gui-sync persistent worker + unified persistence
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F04")
@pytest.mark.feature("F15")
@pytest.mark.post_opt_strict
def test_t3_06(e2e_config, mcp_driver_factory, e2e_tmp, phase) -> None:
    photo = e2e_tmp / "sync_target.dng"
    shutil.copy2(e2e_config.fixture("linear-uncompressed.dng"), photo)
    data_dir = e2e_tmp / "appdata"
    data_dir.mkdir(parents=True, exist_ok=True)
    prev_out = e2e_tmp / "mcp_prev.png"

    recipe_path = _write_json(
        e2e_tmp / "mcp_sync.json",
        {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(photo), "type": "raw"},
            "edits": {"exposure": {"mode": "preview", "ev": 0.45}},
            "output": {"path": str(e2e_tmp / "exp.png"), "format": "png"},
        },
    )

    with mcp_driver_factory.open(
        read_roots=[e2e_tmp],
        write_roots=[e2e_tmp],
        enable_gui_sync=True,
        data_dir=data_dir,
        work_dir=e2e_tmp / "mcp_work",
    ) as mcp:
        startup_spawns = mcp.spawn_count()
        s1 = mcp.call_tool(
            "sync_photo_edit",
            {"photo_path": str(photo), "adjustments": {"exposure": 0.45, "contrast": 1.1}},
        )
        p1 = mcp.call_tool(
            "save_preset",
            {"name": "T3-06 Preset", "values": {"light.exposure": 0.45, "light.contrast": 1.1}, "is_raw": True, "processing_version": 3},
        )
        r1 = mcp.call_tool(
            "render_preview",
            {"recipe_path": str(recipe_path), "output_path": str(prev_out), "long_edge": 128},
        )
        s2 = mcp.call_tool(
            "sync_photo_edit",
            {"photo_path": str(photo), "adjustments": {"exposure": 0.65}},
        )
        tool_spawns = mcp.spawn_count() - startup_spawns

    assert not s1.is_error, s1.text
    assert not p1.is_error, p1.text
    assert not r1.is_error and prev_out.is_file(), r1.text
    assert not s2.is_error, s2.text
    assert (data_dir / "Presets/presets.json").is_file() or _has_unified_store(data_dir)

    has_unified = _has_unified_store(data_dir)
    phase.record_metrics(
        startup_spawns=startup_spawns,
        tool_spawns=tool_spawns,
        has_unified_store=has_unified,
    )

    def _check() -> None:
        assert tool_spawns <= 1, f"MCP spawned {tool_spawns} processes (>1)"
        assert has_unified, "gui_store did not persist into unified M4 store"

    phase.strict_gate(
        "T3-06",
        _check,
        "F04 x F15: MCP --enable-gui-sync must reuse persistent worker over unified M4 persistence store",
    )


# ============================================================================
# T3-07: F05 x F09 — C5 wavelet parallel tiles across 4 concurrent photos under global pool
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F05")
@pytest.mark.feature("F09")
@pytest.mark.post_opt_strict
def test_t3_07(e2e_config, cli_driver, cabi_driver, oracle, e2e_tmp, phase) -> None:
    inputs = [
        e2e_config.sample_dsc06251_arw(),
        e2e_config.fixture("linear-jxl.dng"),
        e2e_config.sample_xtrans_raf(),
        e2e_config.fixture("bayer-demosaic.dng"),
    ]
    recipes: list[tuple[Path, Path]] = []
    for idx, inp in enumerate(inputs):
        out_p = e2e_tmp / f"c5_out_{idx}.png"
        rec_p = _write_json(
            e2e_tmp / f"c5_rec_{idx}.json",
            {
                "schema_version": 5,
                "processing": {"family": "rawlab", "version": 2, "quality": "standard"},
                "input": {"path": str(inp), "type": "raw"},
                "edits": {
                    "exposure": {"mode": "preview", "ev": 0.0},
                    "denoise": {"wavelet": {"enabled": True, "luma": 40, "chroma": 50, "coarse": 50}},
                },
                "output": {"path": str(out_p), "format": "png"},
            },
        )
        recipes.append((rec_p, out_p))

    with ThreadPoolExecutor(max_workers=4) as pool:
        futs = [pool.submit(cli_driver.preview, rec_p, out_p, long_edge=1024) for rec_p, out_p in recipes]
        cli_results = [f.result() for f in futs]

    for idx, r in enumerate(cli_results):
        assert r.ok, f"Concurrent C5 preview {idx} failed: {r.stderr}"
        w, h, _ = oracle.decode_image_rgb8(recipes[idx][1])
        assert w > 0 and h > 0

    arw = e2e_config.sample_dsc06251_arw()
    c5_args = ["--input", str(arw), "--version", "2", "--gpu", "off", "--intent", "final", "--long-edge", "0", "--luma", "40", "--chroma", "50", "--coarse", "50"]
    c5_1t = cabi_driver.run("wavelet-c5", c5_args, env={"SONY2FUJI_MAX_THREADS": "1", "RAWLAB_MAX_THREADS": "1", "OMP_NUM_THREADS": "1"})
    c5_mt = cabi_driver.run("wavelet-c5", c5_args)
    assert c5_1t.ok and c5_mt.ok
    c5_ratio = float(c5_mt.data["elapsed_ms"]) / max(float(c5_1t.data["elapsed_ms"]), 1e-6)

    cpu_cnt = os.cpu_count() or 4
    thread_cap = 3 * cpu_cnt + 8
    conc_args = ["--gpu", "off", "--long-edge", "512"]
    for p in inputs:
        conc_args.extend(["--path", str(p)])
    conc_def = cabi_driver.run("concurrent-sessions", conc_args)
    conc_cap = cabi_driver.run("concurrent-sessions", conc_args, env={"SONY2FUJI_MAX_THREADS": "2", "RAWLAB_MAX_THREADS": "2"})
    assert conc_def.ok and conc_cap.ok

    peak_def = int(conc_def.data["peak_live_threads"])
    peak_cap = int(conc_cap.data["peak_live_threads"])
    has_pool = any(
        (e2e_config.effective_repo_root / rel).is_file()
        for rel in (
            "lutools/src/base/cpu_executor.h",
            "lutools/src/core/thread_pool.h",
            "lutools/src/core/global_thread_pool.h",
        )
    )

    phase.record_metrics(
        c5_ratio=round(c5_ratio, 4),
        peak_threads_default=peak_def,
        peak_threads_max2=peak_cap,
        thread_bound=thread_cap,
        has_global_pool=has_pool,
    )

    def _check() -> None:
        assert c5_1t.data["fnv1a64"] == c5_mt.data["fnv1a64"]
        assert c5_ratio < 0.55, f"C5 multi-thread ratio {c5_ratio:.3f} >= 0.55"
        assert peak_def <= thread_cap
        assert peak_cap < peak_def or has_pool

    phase.strict_gate(
        "T3-07",
        _check,
        "F05 x F09: C5 wavelet 512x512 tiles must scale multi-core under unified global thread pool budget",
    )


# ============================================================================
# T3-08: F05 x F13 — C5 6-level wavelet compute shaders (Force) vs CPU parallel C5
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F05")
@pytest.mark.feature("F13")
@pytest.mark.post_opt_strict
def test_t3_08(e2e_config, cabi_driver, oracle, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    recipe = _write_json(
        e2e_tmp / "c5_v2.json",
        {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 2, "quality": "standard"},
            "input": {"path": str(arw), "type": "raw"},
            "edits": {
                "exposure": {"mode": "preview", "ev": 0.0},
                "denoise": {"wavelet": {"enabled": True, "luma": 40, "chroma": 50, "coarse": 50}},
            },
            "output": {"path": str(e2e_tmp / "out.png"), "format": "png"},
        },
    )
    raw_off = e2e_tmp / "off.rgb8"
    raw_auto = e2e_tmp / "auto.rgb8"
    raw_force = e2e_tmp / "force.rgb8"

    r_off = cabi_driver.run(
        "render-sdr",
        ["--input", str(arw), "--gpu", "off", "--preview-edge", "512", "--output-format", "rgb8", "--dump-raw", str(raw_off), "--edit-json-file", str(recipe)],
    )
    r_auto = cabi_driver.run(
        "render-sdr",
        ["--input", str(arw), "--gpu", "auto", "--preview-edge", "512", "--output-format", "rgb8", "--dump-raw", str(raw_auto), "--edit-json-file", str(recipe)],
    )
    assert r_off.ok and r_auto.ok
    w, h = r_off.data["width"], r_off.data["height"]
    cmp_auto = oracle.compare_rgb8(raw_auto.read_bytes(), raw_off.read_bytes(), w, h, channels=3)
    assert cmp_auto.rmse_u8 <= 1.5

    r_force = cabi_driver.run(
        "render-sdr",
        ["--input", str(arw), "--gpu", "force", "--preview-edge", "512", "--output-format", "rgb8", "--dump-raw", str(raw_force), "--edit-json-file", str(recipe)],
    )
    wc_force = cabi_driver.run("wavelet-c5", ["--input", str(arw), "--version", "2", "--long-edge", "512", "--gpu", "force"])

    phase.record_metrics(
        auto_rmse_u8=round(cmp_auto.rmse_u8, 4),
        force_status=r_force.data.get("status"),
        force_backend=r_force.data.get("backend"),
        wc_force_status=wc_force.data.get("status"),
        wc_force_backend=wc_force.data.get("backend"),
    )

    def _check() -> None:
        assert r_force.ok and r_force.data.get("status") == 0
        assert r_force.data.get("backend") in ("metal", "d3d11")
        assert wc_force.ok and wc_force.data.get("backend") in ("metal", "d3d11")
        cmp_force = oracle.compare_rgb8(raw_force.read_bytes(), raw_off.read_bytes(), w, h, channels=3)
        assert cmp_force.rmse_u8 <= 1.5

    phase.strict_gate(
        "T3-08",
        _check,
        "F05 x F13: C5 6-level wavelet must run on GPU compute shaders matching CPU C5 (RMSE <= 1.5/255)",
    )


# ============================================================================
# T3-09: F06 x F07 — Strip-mined CPU chain + ToneCurve 1D LUT + Highway + lensfun SIMD
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F06")
@pytest.mark.feature("F07")
@pytest.mark.parity_always
def test_t3_09(e2e_config, cli_driver, cabi_driver, oracle, e2e_tmp, phase) -> None:
    lens_dng = e2e_config.fixture("linear-lens.dng")
    lens_xml = e2e_config.fixture("lenses.xml")
    lut = e2e_config.fixture("golden-flog2-look.cube")
    cli_png = e2e_tmp / "t3_09_cli.png"
    cabi_png = e2e_tmp / "t3_09_cabi.png"

    recipe_obj = {
        "schema_version": 20,
        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
        "input": {"path": str(lens_dng), "type": "raw"},
        "edits": {
            "exposure": {"mode": "scene", "ev": 0.15},
            "white_balance": {"mode": "camera"},
            "tone": {
                "highlights": -0.25,
                "shadows": 0.3,
                "curve": {"mode": "custom", "points": [[0.0, 0.05], [0.5, 0.56], [1.0, 0.96]]},
            },
            "detail": {"sharpening": 0.75, "luminance_v2": True, "sharpening_radius": 1.1, "sharpening_detail": 30, "sharpening_masking": 10},
            "effects": {"dehaze": 0.3, "clarity": 0.35, "vignette_amount": -20, "grain_amount": 15},
            "lens_correction": {"distortion": True, "tca": True, "vignetting": True, "auto_crop": True, "defringe_purple_amount": 5},
            "look": {"path": str(lut), "strength": 0.8},
        },
        "output": {"path": str(cli_png), "format": "png"},
    }
    rec_path = _write_json(e2e_tmp / "t3_09.json", recipe_obj)

    cli_res = cli_driver.export(rec_path, lens_db=lens_xml)
    assert cli_res.ok, cli_res.stderr
    assert cli_res.envelope["result"]["lens_correction"]["state"] == "matched"

    cabi_res = cabi_driver.run(
        "render-sdr",
        [
            "--input", str(lens_dng),
            "--gpu", "off",
            "--intent", "final",
            "--lens-db", str(lens_xml),
            "--output-format", "png",
            "--output", str(cabi_png),
            "--edit-json-file", str(rec_path),
        ],
    )
    assert cabi_res.ok, cabi_res.data
    cmp = oracle.compare_image_files(cli_png, cabi_png)

    phase.record_metrics(
        lens_state=cli_res.envelope["result"]["lens_correction"]["state"],
        max_diff=cmp.max_diff,
        rmse_u8=round(cmp.rmse_u8, 4),
    )
    assert cmp.max_diff <= 1
    assert cmp.rmse_u8 <= 0.5


# ============================================================================
# T3-10: F06 x F12 — GPU end-of-pipeline geometry + sharpen + dither vs CPU strip-mined chain
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F06")
@pytest.mark.feature("F12")
@pytest.mark.post_opt_strict
def test_t3_10(e2e_config, cabi_driver, oracle, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    lut = e2e_config.fixture("golden-flog2-look.cube")
    recipe = _write_json(
        e2e_tmp / "t3_10.json",
        {
            "schema_version": 20,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(arw), "type": "raw"},
            "edits": {
                "exposure": {"mode": "preview", "ev": 0.1},
                "detail": {"sharpening": 0.8, "luminance_v2": True},
                "effects": {"dehaze": 0.35, "clarity": 0.4, "vignette_amount": -20, "grain_amount": 15},
                "look": {"path": str(lut), "strength": 0.7},
                "geometry": {
                    "crop": {"x": 0.1, "y": 0.1, "width": 0.8, "height": 0.8},
                    "straighten_degrees": 2.5,
                    "perspective": {"horizontal": 0.15, "vertical": 0.0},
                },
            },
            "output": {"path": str(e2e_tmp / "out.png"), "format": "png", "output_sharpening": "high"},
        },
    )

    raw_off = e2e_tmp / "off.rgb8"
    raw_auto = e2e_tmp / "auto.rgb8"
    raw_force = e2e_tmp / "force.rgb8"

    r_off = cabi_driver.run("render-sdr", ["--input", str(arw), "--gpu", "off", "--preview-edge", "512", "--output-format", "rgb8", "--dump-raw", str(raw_off), "--edit-json-file", str(recipe)])
    r_auto = cabi_driver.run("render-sdr", ["--input", str(arw), "--gpu", "auto", "--preview-edge", "512", "--output-format", "rgb8", "--dump-raw", str(raw_auto), "--edit-json-file", str(recipe)])
    assert r_off.ok and r_auto.ok
    w, h = r_off.data["width"], r_off.data["height"]
    assert (w, h) == (r_auto.data["width"], r_auto.data["height"])
    assert r_off.data["geometry_status"] == 0 and r_auto.data["geometry_status"] == 0
    assert r_off.data["geometry_width"] > 0 and r_off.data["geometry_height"] > 0
    assert (r_off.data["geometry_width"], r_off.data["geometry_height"]) == (
        r_auto.data["geometry_width"],
        r_auto.data["geometry_height"],
    )
    cmp_auto = oracle.compare_rgb8(raw_auto.read_bytes(), raw_off.read_bytes(), w, h, channels=3)
    assert cmp_auto.rmse_u8 <= 1.5

    r_force = cabi_driver.run("render-sdr", ["--input", str(arw), "--gpu", "force", "--preview-edge", "512", "--output-format", "rgb8", "--dump-raw", str(raw_force), "--edit-json-file", str(recipe)])
    fast_q = cabi_driver.run("render-sdr", ["--input", str(arw), "--gpu", "force", "--check-fast-gpu", "--edit-json-file", str(recipe)])
    fast_supported = bool(fast_q.data.get("fast_full_res_gpu_supported"))

    phase.record_metrics(
        auto_rmse_u8=round(cmp_auto.rmse_u8, 4),
        force_status=r_force.data.get("status"),
        force_backend=r_force.data.get("backend"),
        fast_full_res_gpu_supported=fast_supported,
    )

    def _check() -> None:
        assert r_force.ok and r_force.data.get("status") == 0
        assert r_force.data.get("backend") in ("metal", "d3d11")
        assert fast_supported is True
        cmp_force = oracle.compare_rgb8(raw_force.read_bytes(), raw_off.read_bytes(), w, h, channels=3)
        assert cmp_force.rmse_u8 <= 1.5

    phase.strict_gate(
        "T3-10",
        _check,
        "F06 x F12: GPU Force geometry + output sharpening + dithering must match CPU strip-mined chain",
    )


# ============================================================================
# T3-11: F07 x F13 — HDR GPU pipeline + libultrahdr Display P3 / BT.2100 GainMap JPEG export
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F07")
@pytest.mark.feature("F13")
@pytest.mark.post_opt_strict
def test_t3_11(e2e_config, cli_driver, cabi_driver, oracle, e2e_tmp, phase) -> None:
    proraw = e2e_config.sample_iphone12_proraw()
    out_p3 = e2e_tmp / "hdr_p3.jpg"
    recipe_p3 = _write_json(
        e2e_tmp / "hdr_p3.json",
        {
            "schema_version": 19,
            "processing": {"family": "rawlab_hdr", "version": 10, "quality": "standard"},
            "input": {"path": str(proraw), "type": "proraw"},
            "edits": {
                "exposure": {"ev": 0.2},
                "white_balance": {"mode": "relative", "relative_temperature": 6500, "relative_tint": 0},
            },
            "output": {
                "path": str(out_p3),
                "format": "hdr_jpeg",
                "base_color": "display_p3",
                "jpeg_quality": 93,
                "size": {"mode": "limit_long_edge", "long_edge": 1024},
            },
        },
    )
    exp_res = cli_driver.export(recipe_p3)
    assert exp_res.ok and out_p3.is_file(), exp_res.stderr
    assert oracle.has_gainmap_metadata(out_p3)
    assert cli_driver.info(out_p3).ok

    r_cpu = cabi_driver.run("hdr-render", ["--input", str(proraw), "--kind", "proraw", "--long-edge", "1024", "--gpu", "off"])
    assert r_cpu.ok, r_cpu.data

    r_gpu = cabi_driver.run("hdr-render", ["--input", str(proraw), "--kind", "proraw", "--long-edge", "1024", "--gpu", "force"])
    caps = cli_driver.capabilities()
    assert caps.ok and caps.envelope is not None
    hdr_caps = caps.envelope["result"]["hdr"]

    phase.record_metrics(
        export_ms=exp_res.wall_ms,
        hdr_gpu_status=r_gpu.data.get("status"),
        hdr_gpu_backend=r_gpu.data.get("backend"),
        caps_hdr_backend=hdr_caps.get("backend"),
        caps_hdr_gpu_force=hdr_caps.get("gpu_force"),
    )

    def _check() -> None:
        assert r_gpu.ok and r_gpu.data.get("backend") in ("metal", "d3d11")
        assert hdr_caps.get("backend") != "cpu"
        assert hdr_caps.get("gpu_force") != "unsupported"

    phase.strict_gate(
        "T3-11",
        _check,
        "F07 x F13: HDR GPU pipeline must drive libultrahdr Display P3 GainMap JPEG export on GPU",
    )


# ============================================================================
# T3-12: F08 x F09 — Concurrent rendered_dng + bsh_diagnostics + JXL-DNG under global pool
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F08")
@pytest.mark.feature("F09")
@pytest.mark.post_opt_strict
def test_t3_12(e2e_config, cli_driver, cabi_driver, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    jxl_dng = e2e_config.fixture("linear-jxl.dng")
    x3f = e2e_config.sample_x3f()
    png = e2e_config.fixture("golden-raster.png")
    out_dng = e2e_tmp / "geo_out.dng"

    dng_recipe = _write_json(
        e2e_tmp / "dng_geo.json",
        {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(arw), "type": "raw"},
            "edits": {
                "exposure": {"mode": "preview", "ev": 0.0},
                "geometry": {"quarter_turns": 1, "straighten_degrees": 3.0},
            },
            "output": {"path": str(out_dng), "format": "dng", "size": {"mode": "limit_long_edge", "long_edge": 1024}},
        },
    )

    exp_dng = cli_driver.export(dng_recipe)
    assert exp_dng.ok and out_dng.is_file(), exp_dng.stderr
    assert cli_driver.info(out_dng).ok

    diag_res = cabi_driver.run("diagnose-image", ["--input", str(png)])
    assert diag_res.ok, diag_res.data

    cpu_cnt = os.cpu_count() or 4
    thread_cap = 3 * cpu_cnt + 8
    conc_args = ["--gpu", "off", "--long-edge", "512", "--path", str(jxl_dng), "--path", str(arw), "--path", str(x3f), "--path", str(e2e_config.fixture("bayer-demosaic.dng"))]
    conc_def = cabi_driver.run("concurrent-sessions", conc_args)
    conc_cap = cabi_driver.run("concurrent-sessions", conc_args, env={"SONY2FUJI_MAX_THREADS": "2", "RAWLAB_MAX_THREADS": "2"})
    assert conc_def.ok and conc_cap.ok
    assert conc_def.data["statuses"] == [0, 0, 0, 0]

    peak_def = int(conc_def.data["peak_live_threads"])
    peak_cap = int(conc_cap.data["peak_live_threads"])
    has_pool = any(
        (e2e_config.effective_repo_root / rel).is_file()
        for rel in (
            "lutools/src/base/cpu_executor.h",
            "lutools/src/core/thread_pool.h",
            "lutools/src/core/global_thread_pool.h",
        )
    )
    bsh_cpp = (e2e_config.effective_repo_root / "lutools/src/domain/recipe/bsh_diagnostics.cpp").read_text(encoding="utf-8", errors="replace")
    bsh_parallel = "parallel" in bsh_cpp.lower() or "thread" in bsh_cpp.lower()

    phase.record_metrics(
        dng_export_ms=exp_dng.wall_ms,
        peak_threads_default=peak_def,
        peak_threads_max2=peak_cap,
        has_global_pool=has_pool,
        bsh_parallel=bsh_parallel,
    )

    def _check() -> None:
        assert peak_def <= thread_cap
        assert peak_cap < peak_def or has_pool
        assert bsh_parallel, "bsh_diagnostics.cpp still single-threaded"

    phase.strict_gate(
        "T3-12",
        _check,
        "F08 x F09: Parallelized rendered_dng/bsh_diagnostics + JXL-DNG must stay bounded under global pool",
    )


# ============================================================================
# T3-13: F08 x F14 — Camera RAW HDR AI single demosaic + lock-free parallel hdr_rendering
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F08")
@pytest.mark.feature("F14")
@pytest.mark.post_opt_strict
def test_t3_13(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    recipe = _write_json(
        e2e_tmp / "cam_hdr_ai.json",
        {
            "schema_version": 16,
            "processing": {"family": "rawlab_hdr", "version": 9, "quality": "standard"},
            "input": {"path": str(arw), "type": "raw"},
            "edits": {"exposure": {"ev": 0.0}},
            "output": {"path": str(e2e_tmp / "out.jpg"), "format": "hdr_jpeg"},
        },
    )
    res = cabi_driver.run(
        "hdr-render",
        ["--input", str(arw), "--kind", "camera_raw", "--long-edge", "1280", "--repeats", "2", "--edit-json-file", str(recipe)],
    )
    assert res.ok, res.data
    assert res.data["source_immutability_ok"] is True

    decode_cnt = int(res.data.get("raw_decode_count", 0))
    repo = e2e_config.effective_repo_root
    ai_srcs = "\n".join(
        (repo / rel).read_text(encoding="utf-8", errors="replace")
        for rel in ("lutools/src/backends/ai/dualdn_runtime.cpp", "lutools/src/backends/ai/onnx_graph.cpp", "lutools/src/backends/ai/network_graph.cpp")
        if (repo / rel).is_file()
    )
    hdr_rend_cpp = (repo / "lutools/src/pipeline/hdr/hdr_rendering.cpp").read_text(encoding="utf-8", errors="replace")
    has_double_buf_ai = (
        "RgbSlotStage" in ai_srcs
        or "IoBinding" in ai_srcs
        or "double_buffer" in ai_srcs.lower()
    )
    hdr_mutex_count = hdr_rend_cpp.count("std::mutex")

    phase.record_metrics(
        raw_decode_count=decode_cnt,
        has_double_buffered_ai=has_double_buf_ai,
        hdr_rendering_mutex_count=hdr_mutex_count,
    )

    def _check() -> None:
        assert decode_cnt == 1, f"Expected single demosaic, got {decode_cnt}"
        assert has_double_buf_ai, "Double-buffered GPU AI DualDn pipeline missing"
        assert hdr_mutex_count == 0, f"hdr_rendering.cpp still contains {hdr_mutex_count} mutexes"

    phase.strict_gate(
        "T3-13",
        _check,
        "F08 x F14: Camera RAW HDR AI must perform single demosaic with lock-free parallel hdr_rendering",
    )


# ============================================================================
# T3-14: F10 x F11 — Metal rawCache_ BytesNoCopy + .metallib + GPU guidance/chromaDenoise
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F10")
@pytest.mark.feature("F11")
@pytest.mark.post_opt_strict
def test_t3_14(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    rec_obj = _v5_guidance_recipe(arw, e2e_tmp / "out.png", ev=0.2, highlights=-0.4, shadows=0.5, dehaze=0.45, clarity=0.35, chroma_mode=2)
    rec_path = _write_json(e2e_tmp / "t3_14.json", rec_obj)

    drag_res = cabi_driver.run_json_payload(
        "drag-loop",
        {
            "input_path": str(arw),
            "gpu": "auto",
            "preview_long_edge": 512,
            "steps": [{"edit_json": rec_obj}, {"edit_json": rec_obj}],
        },
        e2e_tmp,
    )
    assert drag_res.ok, drag_res.data
    s0, s1 = drag_res.data["steps"]
    assert s0["status"] == 0 and s1["status"] == 0
    assert s0["fnv1a64"] == s1["fnv1a64"]
    assert drag_res.data["raw_decode_delta"] <= 1

    fast_q = cabi_driver.run(
        "render-sdr",
        ["--input", str(arw), "--width", "4672", "--height", "7008", "--gpu", "force", "--chroma-mode", "2", "--check-fast-gpu", "--edit-json-file", str(rec_path)],
    )
    gpu_dir = e2e_config.effective_repo_root / "lutools/src/backends/gpu/metal"
    metal_mm = (gpu_dir / "metal_photo_resident.mm").read_text(encoding="utf-8", errors="replace")
    metal_gpu_text = "\n".join(
        p.read_text(encoding="utf-8", errors="replace")
        for pat in ("metal*.mm", "metal*.h", "metal*.cpp")
        for p in sorted(gpu_dir.glob(pat))
    )
    uses_nocopy = "newBufferWithBytesNoCopy" in metal_mm
    has_metallib = any(e2e_config.build_dir.glob("**/*.metallib*")) or any(
        tok in metal_gpu_text
        for tok in ("metal_library_loader.h", "newLibraryWithData", "newLibraryWithURL", "metallibarchive", "metallib")
    )
    fast_supported = bool(fast_q.data.get("fast_full_res_gpu_supported"))

    phase.record_metrics(
        warm_ms=s1["elapsed_ms"],
        fast_full_res_gpu_supported=fast_supported,
        uses_bytes_nocopy=uses_nocopy,
        has_metallib=has_metallib,
    )

    def _check() -> None:
        assert fast_supported is True
        assert uses_nocopy, "metal_photo_resident.mm does not use newBufferWithBytesNoCopy:"
        assert has_metallib, "Precompiled .metallib not yet wired"

    phase.strict_gate(
        "T3-14",
        _check,
        "F10 x F11: Metal BytesNoCopy rawCache_ + .metallib must keep guidance + chromaDenoise GPU-resident",
    )


# ============================================================================
# T3-15: F11 x F12 — Metal rawCache_ zero-copy + GPU geometry/crop/sharpen/dither
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F11")
@pytest.mark.feature("F12")
@pytest.mark.post_opt_strict
def test_t3_15(e2e_config, cabi_driver, oracle, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    recipe = _write_json(
        e2e_tmp / "t3_15.json",
        {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(arw), "type": "raw"},
            "edits": {
                "exposure": {"mode": "preview", "ev": 0.0},
                "geometry": {
                    "crop": {"x": 0.1, "y": 0.1, "width": 0.8, "height": 0.8},
                    "straighten_degrees": 3.2,
                    "perspective": {"horizontal": 0.15, "vertical": 0.0},
                },
            },
            "output": {"path": str(e2e_tmp / "out.png"), "format": "png", "output_sharpening": "high"},
        },
    )
    raw_off = e2e_tmp / "off.rgb8"
    raw_auto = e2e_tmp / "auto.rgb8"
    r_off = cabi_driver.run("render-sdr", ["--input", str(arw), "--gpu", "off", "--preview-edge", "512", "--output-format", "rgb8", "--dump-raw", str(raw_off), "--edit-json-file", str(recipe)])
    r_auto = cabi_driver.run("render-sdr", ["--input", str(arw), "--gpu", "auto", "--preview-edge", "512", "--output-format", "rgb8", "--dump-raw", str(raw_auto), "--edit-json-file", str(recipe)])
    assert r_off.ok and r_auto.ok
    w, h = r_off.data["width"], r_off.data["height"]
    assert (w, h) == (r_auto.data["width"], r_auto.data["height"])
    assert r_off.data["geometry_status"] == 0 and r_auto.data["geometry_status"] == 0
    assert r_auto.data["geometry_width"] > 0 and r_auto.data["geometry_height"] > 0
    assert (r_off.data["geometry_width"], r_off.data["geometry_height"]) == (
        r_auto.data["geometry_width"],
        r_auto.data["geometry_height"],
    )
    cmp_auto = oracle.compare_rgb8(raw_auto.read_bytes(), raw_off.read_bytes(), w, h, channels=3)
    assert cmp_auto.rmse_u8 <= 1.5

    r_force = cabi_driver.run("render-sdr", ["--input", str(arw), "--gpu", "force", "--preview-edge", "512", "--edit-json-file", str(recipe)])
    fast_q = cabi_driver.run("render-sdr", ["--input", str(arw), "--gpu", "force", "--check-fast-gpu", "--edit-json-file", str(recipe)])
    metal_mm = (e2e_config.effective_repo_root / "lutools/src/backends/gpu/metal/metal_photo_resident.mm").read_text(encoding="utf-8", errors="replace")
    uses_nocopy = "newBufferWithBytesNoCopy" in metal_mm
    fast_supported = bool(fast_q.data.get("fast_full_res_gpu_supported"))

    phase.record_metrics(
        auto_rmse_u8=round(cmp_auto.rmse_u8, 4),
        force_status=r_force.data.get("status"),
        force_backend=r_force.data.get("backend"),
        fast_full_res_gpu_supported=fast_supported,
        uses_bytes_nocopy=uses_nocopy,
    )

    def _check() -> None:
        assert r_force.ok and r_force.data.get("status") == 0
        assert r_force.data.get("backend") in ("metal", "d3d11")
        assert fast_supported is True
        assert uses_nocopy

    phase.strict_gate(
        "T3-15",
        _check,
        "F11 x F12: Metal zero-copy rawCache_ + GPU geometry/crop/sharpen/dither in single resident pass",
    )


# ============================================================================
# T3-16: F11 x F18 — Metal fullResident -> IOSurface + CAMetalLayer + metal_stats GPU histogram
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F11")
@pytest.mark.feature("F18")
@pytest.mark.post_opt_strict
def test_t3_16(e2e_config, mac_probe, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    res, data = mac_probe.run("render-stats", ["--input", str(arw), "--long-edge", "1280", "--include-clipping", "true"])
    assert res.ok, data
    assert int(data.get("width", 0)) > 0 and int(data.get("height", 0)) > 0
    assert float(data.get("histogram_sum", 0.0)) > 0.0
    assert data.get("clipping_present_when_enabled") is True

    repo = e2e_config.effective_repo_root
    apple_sources = [
        *list((repo / "RawLabMac/Sources").rglob("*.swift")),
        *list((repo / "Shared/RawLabAppleUI").rglob("*.swift")),
    ]
    mac_sources = "\n".join(p.read_text(encoding="utf-8", errors="replace") for p in apple_sources)
    cabi_hdr = (repo / "lutools/include/sony2fuji/ffi/sony2fuji_c.h").read_text(encoding="utf-8")
    metal_mm = (repo / "lutools/src/backends/gpu/metal/metal_photo_resident.mm").read_text(encoding="utf-8", errors="replace")

    has_iosurface = ("IOSurface" in mac_sources) and ("CAMetalLayer" in mac_sources or "MTKView" in mac_sources)
    has_gpu_hist = ("sony2fuji_session_render_surface" in cabi_hdr) and (repo / "lutools/src/backends/gpu/metal/metal_stats.mm").is_file()
    uses_nocopy = "newBufferWithBytesNoCopy" in metal_mm

    phase.record_metrics(
        backend=data.get("backend"),
        has_iosurface_layer=has_iosurface,
        has_gpu_histogram_abi=has_gpu_hist,
        uses_bytes_nocopy=uses_nocopy,
    )

    def _check() -> None:
        assert uses_nocopy
        assert has_iosurface and has_gpu_hist

    phase.strict_gate(
        "T3-16",
        _check,
        "F11 x F18: Metal fullResident zero-copy must feed IOSurface + CAMetalLayer + metal_stats GPU histogram",
    )


# ============================================================================
# T3-17: F12 x F18 — Mac 1:1 ViewportTileCache + active crop/straighten/perspective
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F12")
@pytest.mark.feature("F18")
@pytest.mark.post_opt_strict
def test_t3_17(e2e_config, mac_probe, cabi_driver, e2e_tmp, phase) -> None:
    dng = e2e_config.fixture("bayer-demosaic.dng")
    geo_recipe = _write_json(
        e2e_tmp / "t3_17_geo.json",
        {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(dng), "type": "raw"},
            "edits": {
                "exposure": {"mode": "preview", "ev": 0.0},
                "geometry": {
                    "crop": {"x": 0.1, "y": 0.1, "width": 0.8, "height": 0.8},
                    "straighten_degrees": 2.0,
                    "perspective": {"horizontal": 0.1, "vertical": 0.0},
                },
            },
            "output": {"path": str(e2e_tmp / "out.png"), "format": "png"},
        },
    )
    pyr = cabi_driver.run("pyramid", ["--zoom", "1.0", "--base-scale", "0.25"])
    roi_auto = cabi_driver.run(
        "render-sdr",
        ["--input", str(dng), "--gpu", "auto", "--roi", "0.2,0.2,0.7,0.7,512", "--edit-json-file", str(geo_recipe)],
    )
    tile_res, tile_data = mac_probe.run("tile-cache")
    assert pyr.ok and roi_auto.ok and tile_res.ok and tile_data.get("ok")

    # Per PR #766 contract, ViewportROI + active geometry runs applyGeometryROI on CPU under Auto;
    # verify GPU Force with active geometry on full-frame SDR returns metal/d3d11, while ViewportROI
    # under Auto + ViewportTileCache + sony2fuji_pyramid_tiles succeeds.
    geo_force = cabi_driver.run(
        "render-sdr",
        ["--input", str(dng), "--gpu", "force", "--edit-json-file", str(geo_recipe)],
    )
    repo = e2e_config.effective_repo_root
    apple_sources = [
        *list((repo / "RawLabMac/Sources").rglob("*.swift")),
        *list((repo / "Shared/RawLabAppleUI").rglob("*.swift")),
    ]
    mac_sources = "\n".join(p.read_text(encoding="utf-8", errors="replace") for p in apple_sources)
    uses_tile_cache = "ViewportTileCache" in mac_sources and "sony2fuji_pyramid_tiles" in mac_sources

    phase.record_metrics(
        roi_active=roi_auto.data.get("roi_active"),
        tile_cache_bytes=tile_data.get("tile_cache_total_bytes"),
        force_status=geo_force.data.get("status"),
        force_backend=geo_force.data.get("backend"),
        uses_tile_cache=uses_tile_cache,
    )

    def _check() -> None:
        assert geo_force.ok and geo_force.data.get("backend") in ("metal", "d3d11"), geo_force.data
        assert roi_auto.ok and roi_auto.data.get("roi_active") is True, roi_auto.data
        assert uses_tile_cache, (
            "Mac 1:1 inspection (RawLabMac/Sources + Shared/RawLabAppleUI) does not wire ViewportTileCache + sony2fuji_pyramid_tiles"
        )

    phase.strict_gate(
        "T3-17",
        _check,
        "F12 x F18: Mac 1:1 ViewportTileCache must operate with GPU Force geometry/crop/perspective",
    )


# ============================================================================
# T3-18: F13 x F14 — Camera RAW HDR AI (isp.onnx GPU + DualDn) into HDR GPU pipeline
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F13")
@pytest.mark.feature("F14")
@pytest.mark.post_opt_strict
def test_t3_18(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    ai_res = _get_or_run_ai_probe(e2e_config, cabi_driver)
    assert ai_res.ok, ai_res.data
    assert ai_res.data["ai_available"] is True and ai_res.data["ai_hardware_available"] is True

    arw = e2e_config.sample_dsc06251_arw()
    recipe = _write_json(
        e2e_tmp / "t3_18_hdr_ai.json",
        {
            "schema_version": 16,
            "processing": {"family": "rawlab_hdr", "version": 9, "quality": "standard"},
            "input": {"path": str(arw), "type": "raw"},
            "edits": {"exposure": {"ev": 0.15}},
            "output": {"path": str(e2e_tmp / "out.jpg"), "format": "hdr_jpeg"},
        },
    )
    hdr_cpu = cabi_driver.run("hdr-render", ["--input", str(arw), "--kind", "camera_raw", "--long-edge", "1280", "--gpu", "off", "--edit-json-file", str(recipe)])
    assert hdr_cpu.ok, hdr_cpu.data

    hdr_gpu = cabi_driver.run("hdr-render", ["--input", str(arw), "--kind", "camera_raw", "--long-edge", "1280", "--gpu", "force", "--edit-json-file", str(recipe)])
    ai_backend = str(ai_res.data.get("ai_backend", ""))
    decode_cnt = int(hdr_cpu.data.get("raw_decode_count", 0))
    repo = e2e_config.effective_repo_root
    ai_srcs = "\n".join(
        (repo / rel).read_text(encoding="utf-8", errors="replace")
        for rel in ("lutools/src/backends/ai/dualdn_runtime.cpp", "lutools/src/backends/ai/onnx_graph.cpp")
        if (repo / rel).is_file()
    )
    has_hw_gpu_ai = (
        ("RAW=CoreML" in ai_backend and "RGB:CoreML" in ai_backend)
        or ("RAW=DirectML" in ai_backend and "RGB:DirectML" in ai_backend)
    )
    has_hetero_ring = ("RgbSlotStage" in ai_srcs) or ("IoBinding" in ai_srcs)

    phase.record_metrics(
        ai_backend=ai_backend,
        has_hw_gpu_ai=has_hw_gpu_ai,
        has_hetero_ring=has_hetero_ring,
        raw_decode_count=decode_cnt,
        hdr_gpu_status=hdr_gpu.data.get("status"),
        hdr_gpu_backend=hdr_gpu.data.get("backend"),
    )

    def _check() -> None:
        assert has_hw_gpu_ai and has_hetero_ring, (
            f"DualDn RAW/RGB networks must run on CoreML/DirectML GPU with heterogeneous overlap: {ai_backend!r}"
        )
        assert decode_cnt == 1
        assert hdr_gpu.ok and hdr_gpu.data.get("backend") in ("metal", "d3d11")

    phase.strict_gate(
        "T3-18",
        _check,
        "F13 x F14: Camera RAW HDR AI (GPU isp.onnx + single demosaic) must feed HDR GPU pipeline",
    )


# ============================================================================
# T3-19: F14 x F19 — 3-stage batch export over 4 RAWs with AI DualDn enabled
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F14")
@pytest.mark.feature("F19")
@pytest.mark.post_opt_strict
def test_t3_19(e2e_config, mac_probe, cabi_driver, e2e_tmp, phase) -> None:
    ai_res = _get_or_run_ai_probe(e2e_config, cabi_driver)
    assert ai_res.ok, ai_res.data

    src = e2e_config.sample_dsc06251_arw()
    in_4 = e2e_config.tmp_root / "inputs_t3_19_in4"
    in_4.mkdir(parents=True, exist_ok=True)
    input_args: list[str] = []
    input_paths: list[Path] = []
    for i in range(4):
        pi = in_4 / f"arw_{i:02d}.arw"
        if not pi.is_file() or pi.stat().st_size != src.stat().st_size:
            shutil.copy2(src, pi)
        input_paths.append(pi)
        input_args.extend(["--input", str(pi)])

    ai_backend = str(ai_res.data.get("ai_backend", ""))
    has_hw_gpu_ai = (
        ("RAW=CoreML" in ai_backend and "RGB:CoreML" in ai_backend)
        or ("RAW=DirectML" in ai_backend and "RGB:DirectML" in ai_backend)
    )
    ai_args: list[str] = []
    if has_hw_gpu_ai:
        model_dir = e2e_config.sample_ai_model_dir()
        ai_cache_dir = e2e_config.tmp_root / "ai_cache_mac_batch"
        ai_args = ["--ai-denoise", "--ai-model-dir", str(model_dir), "--ai-cache-dir", str(ai_cache_dir)]
        # Pre-warm DualDn disk cache per input so serial vs 3-stage pipeline comparison measures
        # overlapped AI-RAW demosaic + Metal + encode without exceeding single-call cold CoreML budgets.
        for idx, pi in enumerate(input_paths):
            w_res, w_data = mac_probe.run(
                "batch-export",
                ["--serial", *ai_args, "--out-dir", str(e2e_tmp / f"prewarm_out_{idx}"), "--work-dir", str(e2e_tmp / f"prewarm_w_{idx}"), "--format", "jpeg", "--input", str(pi)],
                timeout=360.0,
            )
            assert w_res.ok and w_data.get("ok"), w_data

    r_ser, d_ser = mac_probe.run(
        "batch-export",
        ["--serial", "--warmup", *ai_args, "--out-dir", str(e2e_tmp / "out_ser"), "--work-dir", str(e2e_tmp / "w_ser"), "--format", "jpeg", *input_args],
        timeout=600.0,
    )
    r_bat, d_bat = mac_probe.run(
        "batch-export",
        ["--warmup", *ai_args, "--out-dir", str(e2e_tmp / "out_bat"), "--work-dir", str(e2e_tmp / "w_bat"), "--format", "jpeg", *input_args],
        timeout=600.0,
    )
    assert r_ser.ok and d_ser.get("ok") and d_ser.get("batch_succeeded_count") == 4
    assert r_bat.ok and d_bat.get("ok") and d_bat.get("batch_succeeded_count") == 4

    overlap_ratio = float(d_bat["elapsed_ms"]) / max(1.0, float(d_ser["elapsed_ms"]))
    repo = e2e_config.effective_repo_root
    ai_srcs = "\n".join(
        (repo / rel).read_text(encoding="utf-8", errors="replace")
        for rel in ("lutools/src/backends/ai/dualdn_runtime.cpp", "lutools/src/backends/ai/onnx_graph.cpp", "lutools/src/backends/ai/network_graph.cpp")
        if (repo / rel).is_file()
    )
    has_double_buf = (
        "RgbSlotStage" in ai_srcs
        or "IoBinding" in ai_srcs
        or "double_buffer" in ai_srcs.lower()
    )

    phase.record_metrics(
        batch_4_ms=d_bat["elapsed_ms"],
        serial_4_ms=d_ser["elapsed_ms"],
        overlap_ratio=round(overlap_ratio, 4),
        batch_rss_mib=d_bat["max_rss_mib"],
        ai_backend=ai_backend,
        has_hw_gpu_ai=has_hw_gpu_ai,
        has_double_buf_ai=has_double_buf,
    )

    def _check() -> None:
        assert overlap_ratio <= 0.75, f"Batch overlap ratio {overlap_ratio:.3f} > 0.75"
        assert has_hw_gpu_ai and has_double_buf, (
            f"Hardware GPU DualDn + overlapped heterogeneous ring required: ai_backend={ai_backend!r}"
        )

    phase.strict_gate(
        "T3-19",
        _check,
        "F14 x F19: 3-stage batch export + double-buffered GPU AI DualDn must overlap cleanly with bounded RSS",
    )


# ============================================================================
# T3-20: F15 x F16 — Legacy 3-format persistence migration + reconciled AdjustmentTransfer round-trip
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F15")
@pytest.mark.feature("F16")
@pytest.mark.post_opt_strict
def test_t3_20(e2e_config, cli_driver, cabi_driver, client_runners, e2e_tmp, phase) -> None:
    spec_res = client_runners.run_spec_check()
    assert spec_res.ok, spec_res.stderr

    dng_src = e2e_config.fixture("linear-uncompressed.dng")
    lut = e2e_config.fixture("golden-srgb-look.cube")
    tr_recipe = _write_json(
        e2e_tmp / "tr.json",
        {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(dng_src), "type": "raw"},
            "edits": {
                "exposure": {"mode": "scene", "ev": 0.5},
                "tone": {"contrast": 1.2, "highlights": -0.3, "shadows": 0.4},
                "look": {"path": str(lut), "strength": 0.75},
            },
            "output": {"path": str(e2e_tmp / "out.png"), "format": "png"},
        },
    )
    tr_res = cli_driver.print_transfer(tr_recipe)
    assert tr_res.ok and tr_res.envelope is not None

    # Seed Mac camelCase, Windows PascalCase, and Android edits.properties
    mac_dir = e2e_tmp / "mac_store"
    win_dir = e2e_tmp / "win_store"
    and_dir = e2e_tmp / "and_store"
    for d in (mac_dir / "Edits", win_dir / "Edits", and_dir / "Edits"):
        d.mkdir(parents=True, exist_ok=True)

    p_mac = e2e_tmp / "p_mac.dng"
    p_win = e2e_tmp / "p_win.dng"
    p_and = e2e_tmp / "p_and.dng"
    for p in (p_mac, p_win, p_and):
        shutil.copy2(dng_src, p)

    p_mac_size = p_mac.stat().st_size
    p_win_size = p_win.stat().st_size
    _write_json(
        mac_dir / "Edits/edits.json",
        {
            "version": 1,
            "records": {
                str(p_mac): {
                    "identity": {
                        "path": str(p_mac),
                        "size": p_mac_size,
                        "modified": 750000000.0,
                        "fileNumber": 2000,
                    },
                    "state": {
                        "filmID": "",
                        "filmStrength": 0.75,
                        "settings": {"exposure": 0.5, "contrast": 1.2},
                    },
                }
            },
        },
    )
    _write_json(
        win_dir / "Edits/edits.json",
        {
            "Version": 1,
            "Records": {
                str(p_win): {
                    "Identity": {
                        "Path": str(p_win),
                        "Length": p_win_size,
                        "Modified": 638000000000000000,
                        "Created": 638000000000000000,
                    },
                    "Settings": {
                        "Values": [90, 0.5, 5500, 0, 0, 0, 0, 0, 0, 0],
                        "ExposureMode": 1,
                        "CameraWhiteBalance": True,
                    },
                    "Look": "",
                }
            },
        },
    )
    enc_id = base64.urlsafe_b64encode(str(p_and).encode("utf-8")).decode("ascii").rstrip("=")
    (and_dir / "Edits/edits.properties").write_text(
        f"format.version=1\nrecord.{enc_id}.values=0.9,0.5,0.0,0.0,0.2,0.0,0.0,1.0,5500.0,0.0,0.0,0.0,0.0,0.0,0.0,0.0,0.0,50.0,0.0,50.0,0.0,0.0,25.0,50.0\n",
        encoding="utf-8",
    )

    r_mac = cabi_driver.run_json_payload("gui-store", {"data_dir": str(mac_dir), "photo_path": str(p_mac), "is_raster": False, "adjustments": {"exposure": 0.5}}, e2e_tmp)
    r_win = cabi_driver.run_json_payload("gui-store", {"data_dir": str(win_dir), "photo_path": str(p_win), "is_raster": False, "adjustments": {"exposure": 0.5}}, e2e_tmp)
    r_and = cabi_driver.run_json_payload("gui-store", {"data_dir": str(and_dir), "photo_path": str(p_and), "is_raster": False, "adjustments": {"exposure": 0.5}}, e2e_tmp)
    assert r_mac.ok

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

    all_unified = _has_unified_store(mac_dir) and _has_unified_store(win_dir) and _has_unified_store(and_dir)
    phase.record_metrics(
        mac_unified=_has_unified_store(mac_dir),
        win_unified=_has_unified_store(win_dir),
        and_unified=_has_unified_store(and_dir),
        win_sync_ok=r_win.ok,
        and_sync_ok=r_and.ok,
        divergent_fields=div_count,
        missing_f16_cabi=",".join(missing_f16) or "none",
        android_connect_retired=android_connect_retired,
    )

    def _check() -> None:
        assert r_win.ok and r_and.ok
        assert all_unified, "All 3 legacy persistence formats must migrate to unified M4 store"
        assert max_cap == 60 and div_count <= 60, f"Spec divergent_fields={div_count} > 60"
        assert not missing_f16, f"Missing F16 core consolidation C ABI prefixes: {missing_f16}"
        assert android_connect_retired, "Legacy android-connect/ should be retired"

    phase.strict_gate(
        "T3-20",
        _check,
        "F15 x F16: 3-format persistence migration + reconciled AdjustmentTransfer round-trip required",
    )


# ============================================================================
# T3-21: F15 x F19 — 3-stage batch export updating journal + 1000-photo unified store under lock
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F15")
@pytest.mark.feature("F19")
@pytest.mark.post_opt_strict
def test_t3_21(e2e_config, mac_probe, cabi_driver, e2e_tmp, phase) -> None:
    dng = e2e_config.fixture("linear-uncompressed.dng")
    data_dir = e2e_tmp / "store_1k"
    edits_dir = data_dir / "Edits"
    edits_dir.mkdir(parents=True, exist_ok=True)

    photo_0 = e2e_tmp / "batch_00.dng"
    in_args: list[str] = []
    for i in range(4):
        pi = photo_0 if i == 0 else (e2e_tmp / f"batch_{i:02d}.dng")
        shutil.copy2(dng, pi)
        in_args.extend(["--input", str(pi)])

    records: dict[str, Any] = {}
    for i in range(1000):
        p = str(photo_0) if i == 0 else f"/synthetic/p_{i:04d}.dng"
        records[p] = {
            "identity": {"path": p, "size": photo_0.stat().st_size, "modified": 750000000.0, "fileNumber": i},
            "state": {"filmID": "", "settings": {"exposure": 0.0}},
        }
    _write_json(edits_dir / "edits.json", {"version": 1, "records": records})

    req_file = _write_json(
        e2e_tmp / "req_1k.json",
        {"data_dir": str(data_dir), "photo_path": str(photo_0), "is_raster": False, "adjustments": {"exposure": 0.35}},
    )
    # Complete one-time legacy JSON->SQLite migration before measuring concurrent steady-state O(1) writes.
    warm_store = cabi_driver.run("gui-store", ["--input-json", str(req_file), "--repeats", "1"])
    assert warm_store.ok, warm_store.data

    with ThreadPoolExecutor(max_workers=2) as pool:
        f_batch = pool.submit(
            mac_probe.run,
            "batch-export",
            ["--out-dir", str(e2e_tmp / "out_batch"), "--work-dir", str(e2e_tmp / "w_batch"), "--format", "jpeg", *in_args],
        )
        f_store = pool.submit(cabi_driver.run, "gui-store", ["--input-json", str(req_file), "--repeats", "10"])
        (r_bat, d_bat), r_store = f_batch.result(), f_store.result()

    assert r_bat.ok and d_bat.get("ok") and d_bat.get("batch_succeeded_count") == 4, d_bat
    assert r_store.ok, r_store.data

    p95_ms = float(r_store.data["stats"]["p95_ms"])
    has_unified = _has_unified_store(data_dir)
    batch_src = (e2e_config.effective_repo_root / "RawLabMac/Sources/Export/BatchExportModel.swift").read_text(encoding="utf-8", errors="replace")
    kit_batch_src = (e2e_config.effective_repo_root / "Shared/RawLabKit/BatchExport.swift").read_text(encoding="utf-8", errors="replace")
    has_pipeline_stages = (
        ("TaskGroup" in batch_src)
        or ("withThrowingTaskGroup" in batch_src)
        or (
            "BatchPipelineBudget.fromCoreExecutor()" in batch_src
            and "stage1Queue" in kit_batch_src
            and "stage2Queue" in kit_batch_src
            and "stage3Queue" in kit_batch_src
        )
    )

    phase.record_metrics(
        batch_succeeded=d_bat["batch_succeeded_count"],
        store_1k_p95_ms=round(p95_ms, 3),
        has_unified_store=has_unified,
        has_pipeline_stages=has_pipeline_stages,
    )

    def _check() -> None:
        assert has_unified and p95_ms <= 5.0
        assert has_pipeline_stages

    phase.strict_gate(
        "T3-21",
        _check,
        "F15 x F19: 3-stage batch export + 1000-photo unified store writes must stay O(1) under lock",
    )


# ============================================================================
# T3-22: F16 x F17 — Reconciled adjustment-fields-v1.json mapped through unified session + binary params
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F16")
@pytest.mark.feature("F17")
@pytest.mark.post_opt_strict
def test_t3_22(e2e_config, cabi_driver, client_runners, phase) -> None:
    spec_res = client_runners.run_spec_check()
    ci_res = client_runners.run_ci_pytest(
        ["scripts/ci/test_adjustment_fields_spec.py", "scripts/ci/test_single_param_channel.py"]
    )
    assert spec_res.ok and ci_res.ok

    bp = cabi_driver.run("binary-params")
    us = cabi_driver.run("unified-session")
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

    phase.record_metrics(
        divergent_fields=div_count,
        max_divergent_fields=max_cap,
        missing_f16_cabi=",".join(missing_f16) or "none",
        android_connect_retired=android_connect_retired,
        binary_params_supported=bp.data.get("supported", False),
        unified_session_supported=us.data.get("supported", False),
    )

    def _check() -> None:
        assert max_cap == 60 and div_count <= 60
        assert not missing_f16, f"Missing F16 core consolidation C ABI prefixes: {missing_f16}"
        assert android_connect_retired, "Legacy android-connect/ should be retired"
        assert bp.ok and bp.data.get("supported") is True
        assert us.ok and us.data.get("supported") is True

    phase.strict_gate(
        "T3-22",
        _check,
        "F16 x F17: Reconciled adjustment-fields-v1.json must map through unified session + binary param channel",
    )


# ============================================================================
# T3-23: F18 x F20 — Mac @Observable EditorModel driving IOSurface + CAMetalLayer + GPU histogram
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F18")
@pytest.mark.feature("F20")
@pytest.mark.post_opt_strict
def test_t3_23(e2e_config, mac_probe, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    obs_res, obs_data = mac_probe.run("observation")
    ren_res, ren_data = mac_probe.run("render-stats", ["--input", str(arw), "--long-edge", "1280"])
    assert obs_res.ok and obs_data.get("ok"), obs_data
    assert ren_res.ok and float(ren_data.get("histogram_sum", 0.0)) > 0.0

    repo = e2e_config.effective_repo_root
    apple_sources = [
        *list((repo / "RawLabMac/Sources").rglob("*.swift")),
        *list((repo / "Shared/RawLabAppleUI").rglob("*.swift")),
    ]
    mac_sources = "\n".join(p.read_text(encoding="utf-8", errors="replace") for p in apple_sources)
    cabi_hdr = (repo / "lutools/include/sony2fuji/ffi/sony2fuji_c.h").read_text(encoding="utf-8")
    has_iosurface = ("IOSurface" in mac_sources) and ("CAMetalLayer" in mac_sources or "MTKView" in mac_sources)
    has_gpu_hist = ("sony2fuji_session_render_surface" in cabi_hdr) and (repo / "lutools/src/backends/gpu/metal/metal_stats.mm").is_file()

    phase.record_metrics(
        is_observable=obs_data.get("is_observable"),
        published_count=obs_data.get("published_count"),
        unrelated_on_change_fired=obs_data.get("unrelated_on_change_fired"),
        has_iosurface_layer=has_iosurface,
        has_gpu_histogram_abi=has_gpu_hist,
    )

    def _check() -> None:
        assert obs_data.get("is_observable") is True
        assert obs_data.get("is_observable_object") is False
        assert obs_data.get("published_count") == 0
        assert obs_data.get("exposure_on_change_fired") is True
        assert obs_data.get("unrelated_on_change_fired") is False
        assert has_iosurface and has_gpu_hist

    phase.strict_gate(
        "T3-23",
        _check,
        "F18 x F20: @Observable EditorModel must drive IOSurface + CAMetalLayer + GPU histogram with selective invalidation",
    )


# ============================================================================
# T3-24: F19 x F20 — Windows decomposed MainWindow/Batch controller + 3-stage BatchRunner
# ============================================================================


@pytest.mark.tier3
@pytest.mark.feature("F19")
@pytest.mark.feature("F20")
@pytest.mark.post_opt_strict
@pytest.mark.remote_win
def test_t3_24(e2e_config, client_runners, phase) -> None:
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
        decomposed_controller_count=len(expected_ctrls) - len(missing_ctrls),
        missing_controllers=",".join(missing_ctrls) or "none",
        has_decomp_tests=has_decomp_tests,
    )

    has_win = bool(client_runners.win_profiles)
    phase.require_env(
        "T3-24",
        "windows",
        has_win,
        f"controllers={len(expected_ctrls) - len(missing_ctrls)}/{len(expected_ctrls)}, win_profiles={client_runners.win_profiles!r}",
        "Windows remote profile not requested; pass --win-profiles to run Windows Batch + WpfModel verification",
    )

    def _check() -> None:
        assert not missing_ctrls, f"Missing decomposed WPF MainWindow controllers: {missing_ctrls}"
        assert has_decomp_tests, "MainWindowDecompositionTests.cs missing"
        arw = e2e_config.sample_dsc06251_arw()
        for prof in client_runners.win_profiles:
            w_batch = client_runners.run_windows_build_remote(
                prof, verify_args=["--v08-only", "batch-selection", "--raw", str(arw)]
            )
            assert w_batch.ok, f"Windows {prof} batch-selection failed"
            w_wpf = client_runners.run_windows_build_remote(
                prof, verify_args=["--models", "--v08-only", "editor-shell,unhandled-ui", "--raw", str(arw)]
            )
            assert w_wpf.ok, f"Windows {prof} WpfModel failed"

    phase.strict_gate(
        "T3-24",
        _check,
        "F19 x F20: Windows decomposed MainWindow/Batch controller + 3-stage BatchRunner must pass",
    )
