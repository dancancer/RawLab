"""Tier 1 Opaque-Box E2E Suite — Milestone M3 GPU & AI Acceleration (F10..F14, 25 cases)."""

from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import subprocess
from typing import Any

import pytest

# Cache expensive single-shot AI DualDn prepare_ai probe within a single pytest process
# so T1-F14-01, T1-F14-02, and T1-F14-04 do not pay ~180s CoreML compile/prepare 3x.
_AI_PROBE_CACHE: dict[str, Any] = {}


def _write_json(path: Path, obj: Any) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(obj, indent=2), encoding="utf-8")
    return path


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


# ============================================================================
# F10: GPU Guidance Fields, chromaDenoise & Unified ComputeContext (T1-F10-01 .. T1-F10-05)
# ============================================================================


def _f10_recipe(input_path: Path, out_path: Path) -> dict[str, Any]:
    return {
        "schema_version": 5,
        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
        "input": {"path": str(input_path), "type": "raw"},
        "edits": {
            "exposure": {"mode": "preview", "ev": 0.0},
            "tone": {"highlights": -0.4, "shadows": 0.5},
            "effects": {"dehaze": 0.5, "clarity": 0.4},
        },
        "output": {"path": str(out_path), "format": "png"},
    }


@pytest.mark.tier1
@pytest.mark.feature("F10")
@pytest.mark.parity_always
def test_t1_f10_01(e2e_config, cabi_driver, oracle, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    recipe = _write_json(e2e_tmp / "f10.json", _f10_recipe(arw, e2e_tmp / "out.png"))
    raw_auto = e2e_tmp / "auto.rgb8"
    raw_off = e2e_tmp / "off.rgb8"

    r_auto = cabi_driver.run(
        "render-sdr",
        [
            "--input", str(arw),
            "--gpu", "auto",
            "--preview-edge", "512",
            "--chroma-mode", "1",
            "--output-format", "rgb8",
            "--dump-raw", str(raw_auto),
            "--edit-json-file", str(recipe),
        ],
    )
    r_off = cabi_driver.run(
        "render-sdr",
        [
            "--input", str(arw),
            "--gpu", "off",
            "--preview-edge", "512",
            "--chroma-mode", "1",
            "--output-format", "rgb8",
            "--dump-raw", str(raw_off),
            "--edit-json-file", str(recipe),
        ],
    )
    assert r_auto.ok and r_off.ok
    w, h = r_auto.data["width"], r_auto.data["height"]
    assert (w, h) == (r_off.data["width"], r_off.data["height"])
    cmp = oracle.compare_rgb8(raw_auto.read_bytes(), raw_off.read_bytes(), w, h, channels=3)
    phase.record_metrics(
        auto_backend=r_auto.data["backend"],
        fallback_reason=r_auto.data["fallback_reason"],
        rmse_u8=round(cmp.rmse_u8, 4),
        max_diff=cmp.max_diff,
    )
    assert cmp.rmse_u8 <= 1.5


@pytest.mark.tier1
@pytest.mark.feature("F10")
@pytest.mark.post_opt_strict
def test_t1_f10_02(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    rec_obj = _f10_recipe(arw, e2e_tmp / "out.png")
    rec_obj["edits"]["denoise"] = {"chroma_mode": 2}
    recipe = _write_json(e2e_tmp / "f10_force.json", rec_obj)
    res = cabi_driver.run(
        "render-sdr",
        [
            "--input", str(arw),
            "--gpu", "force",
            "--preview-edge", "512",
            "--chroma-mode", "2",
            "--edit-json-file", str(recipe),
        ],
    )
    fast_q = cabi_driver.run(
        "render-sdr",
        [
            "--input", str(arw),
            "--width", "4672",
            "--height", "7008",
            "--gpu", "force",
            "--chroma-mode", "2",
            "--check-fast-gpu",
            "--edit-json-file", str(recipe),
        ],
    )
    fast_supported = bool(fast_q.data.get("fast_full_res_gpu_supported"))
    phase.record_metrics(
        status=res.data.get("status"),
        backend=res.data.get("backend"),
        fallback_reason=res.data.get("fallback_reason"),
        gpu_error=res.data.get("gpu_error", ""),
        fast_full_res_gpu_supported=fast_supported,
    )

    def _check() -> None:
        assert res.ok, res.data
        assert res.data["status"] == 0
        assert res.data["backend"] in ("metal", "d3d11")
        assert res.data["fallback_reason"] == 0
        assert fast_supported is True, (
            "Guidance fields + chroma_denoise=2 still trigger mid-pipeline CPU readback (fast_full_res_gpu=False)"
        )

    phase.strict_gate(
        "T1-F10-02",
        _check,
        "GPU Force with BasicToneV3 + dehaze + clarity + chroma_denoise=2 must succeed on GPU with zero CPU readback",
    )


@pytest.mark.tier1
@pytest.mark.feature("F10")
@pytest.mark.post_opt_strict
def test_t1_f10_03(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    dng = e2e_config.fixture("bayer-demosaic.dng")
    recipe_obj = {
        "schema_version": 5,
        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
        "input": {"path": str(dng), "type": "raw"},
        "edits": {
            "exposure": {"mode": "scene", "ev": 0.0},
            "effects": {"vignette_amount": -30, "grain_amount": 15},
            "denoise": {"chroma_mode": 2},
        },
        "output": {"path": str(e2e_tmp / "out.png"), "format": "png"},
    }
    r1 = _write_json(e2e_tmp / "r1.json", recipe_obj)
    r2 = _write_json(e2e_tmp / "r2.json", recipe_obj)

    def _run(rpath: Path):
        return cabi_driver.run(
            "render-sdr",
            [
                "--input", str(dng),
                "--gpu", "force",
                "--chroma-mode", "2",
                "--edit-json-file", str(rpath),
            ],
        )

    with ThreadPoolExecutor(max_workers=2) as pool:
        f1 = pool.submit(_run, r1)
        f2 = pool.submit(_run, r2)
        res1, res2 = f1.result(), f2.result()

    fast_q = cabi_driver.run(
        "render-sdr",
        [
            "--input", str(dng),
            "--width", "64",
            "--height", "64",
            "--gpu", "force",
            "--chroma-mode", "2",
            "--check-fast-gpu",
            "--edit-json-file", str(r1),
        ],
    )
    fast_supported = bool(fast_q.data.get("fast_full_res_gpu_supported"))
    phase.record_metrics(
        status1=res1.data.get("status"),
        status2=res2.data.get("status"),
        backend1=res1.data.get("backend"),
        backend2=res2.data.get("backend"),
        fast_full_res_gpu_supported=fast_supported,
    )

    def _check() -> None:
        assert res1.ok and res2.ok
        assert res1.data["backend"] in ("metal", "d3d11")
        assert res2.data["backend"] in ("metal", "d3d11")
        assert fast_supported is True, (
            "chroma_denoise=2 still falls back to mutex-serialized CPU applyChromaDenoiseWorking"
        )

    phase.strict_gate(
        "T1-F10-03",
        _check,
        "2 concurrent GPU Force sessions with chromaDenoise + photoEffects must execute on GPU without CPU chroma serialization",
    )


@pytest.mark.tier1
@pytest.mark.feature("F10")
@pytest.mark.post_opt_strict
def test_t1_f10_04(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    rec_obj = _f10_recipe(arw, e2e_tmp / "out.png")
    rec_obj["edits"]["denoise"] = {"chroma_mode": 2}
    recipe = _write_json(e2e_tmp / "f10_fast.json", rec_obj)
    res = cabi_driver.run(
        "render-sdr",
        [
            "--input", str(arw),
            "--width", "4672",
            "--height", "7008",
            "--gpu", "force",
            "--chroma-mode", "2",
            "--check-fast-gpu",
            "--edit-json-file", str(recipe),
        ],
    )
    assert res.ok, res.data
    supported = bool(res.data.get("fast_full_res_gpu_supported"))
    phase.record_metrics(fast_full_res_gpu_supported=supported)

    def _check() -> None:
        assert supported is True

    phase.strict_gate(
        "T1-F10-04",
        _check,
        "sony2fuji_session_supports_fast_full_res_gpu must report 1 when guidance fields + chromaDenoise active",
    )


@pytest.mark.tier1
@pytest.mark.feature("F10")
@pytest.mark.post_opt_strict
@pytest.mark.remote_win
def test_t1_f10_05(e2e_config, cabi_driver, client_runners, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    recipe = _write_json(e2e_tmp / "f10_host.json", _f10_recipe(arw, e2e_tmp / "out.png"))
    host_res = cabi_driver.run(
        "render-sdr",
        ["--input", str(arw), "--gpu", "auto", "--preview-edge", "512", "--chroma-mode", "1", "--edit-json-file", str(recipe)],
    )
    phase.record_metrics(host_status=host_res.data.get("status"), host_backend=host_res.data.get("backend"))

    has_win = client_runners.has_win_profile("125") or client_runners.has_win_profile("207")
    phase.require_env(
        "T1-F10-05",
        "windows",
        has_win,
        f"win_profiles={client_runners.win_profiles!r}",
        "Remote Windows profiles (207/125) not requested; pass --win-profiles 207,125 to execute",
    )

    def _check() -> None:
        d3d11_filter = "^(gpu_photo|d3d11_shader|d3d11_shader_cache|d3d11_wave3b_gpu)$"
        for prof in ("207", "125"):
            if client_runners.has_win_profile(prof):
                wres = client_runners.run_windows_build_remote(prof, verify_args=["--ctest-filter", d3d11_filter])
                assert wres.ok, f"Windows profile {prof} failed:\n{wres.stdout[-1500:]}\n{wres.stderr[-1500:]}"

    phase.strict_gate(
        "T1-F10-05",
        _check,
        "Windows D3D11 (207/125) GPU guidance & chromaDenoise must match CPU reference",
    )


# ============================================================================
# F11: Metal Zero-Copy rawCache_ & Precompiled Shader Caches (T1-F11-01 .. T1-F11-05)
# ============================================================================


@pytest.mark.tier1
@pytest.mark.feature("F11")
@pytest.mark.parity_always
def test_t1_f11_01(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    step_recipe = {
        "schema_version": 5,
        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
        "input": {"path": str(arw), "type": "raw"},
        "edits": {"exposure": {"mode": "preview", "ev": 0.25}},
        "output": {"path": str(e2e_tmp / "out.png"), "format": "png"},
    }
    payload = {
        "input_path": str(arw),
        "gpu": "auto",
        "preview_long_edge": 512,
        "steps": [
            {"edit_json": step_recipe},
            {"edit_json": step_recipe},
        ],
    }
    res = cabi_driver.run_json_payload("drag-loop", payload, e2e_tmp)
    assert res.ok, res.data
    s0, s1 = res.data["steps"]
    phase.record_metrics(
        cold_ms=s0["elapsed_ms"],
        warm_ms=s1["elapsed_ms"],
        hash_match=(s0["fnv1a64"] == s1["fnv1a64"]),
        raw_decode_delta=res.data["raw_decode_delta"],
    )
    assert s0["status"] == 0 and s1["status"] == 0
    assert s0["fnv1a64"] == s1["fnv1a64"]
    assert res.data["raw_decode_delta"] <= 1


@pytest.mark.tier1
@pytest.mark.feature("F11")
@pytest.mark.post_opt_strict
def test_t1_f11_02(e2e_config, cabi_driver, phase) -> None:
    dng = e2e_config.fixture("linear-uncompressed.dng")
    res = cabi_driver.run(
        "render-sdr",
        ["--input", str(dng), "--gpu", "force", "--preview-edge", "128"],
    )
    assert res.ok, res.data
    gpu_dir = e2e_config.effective_repo_root / "lutools/src/backends/gpu/metal"
    metal_gpu_text = "\n".join(
        p.read_text(encoding="utf-8", errors="replace")
        for pat in ("metal*.mm", "metal*.h", "metal*.cpp")
        for p in sorted(gpu_dir.glob(pat))
    )
    has_metallib = any(e2e_config.build_dir.glob("**/*.metallib*")) or any(
        tok in metal_gpu_text
        for tok in ("metal_library_loader.h", "newLibraryWithData", "newLibraryWithURL", "metallibarchive", "metallib")
    )
    elapsed = float(res.data["elapsed_ms"])
    phase.record_metrics(
        elapsed_ms=elapsed,
        wall_ms=res.wall_ms,
        backend=res.data["backend"],
        has_metallib=has_metallib,
    )

    def _check() -> None:
        assert has_metallib, "Precompiled .metallib not yet wired into metal_photo_context.mm / build"
        assert elapsed <= 150.0, f"Cold Metal render took {elapsed:.1f}ms > 150ms"

    phase.strict_gate(
        "T1-F11-02",
        _check,
        "Cold Metal session create + first render must use precompiled .metallib with latency <= 150 ms",
    )


@pytest.mark.tier1
@pytest.mark.feature("F11")
@pytest.mark.post_opt_strict
def test_t1_f11_03(e2e_config, cabi_driver, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    res_cpu = cabi_driver.run("render-sdr", ["--input", str(arw), "--gpu", "off", "--intent", "final", "--long-edge", "0"])
    res_gpu = cabi_driver.run("render-sdr", ["--input", str(arw), "--gpu", "force", "--intent", "final", "--long-edge", "0"])
    assert res_cpu.ok and res_gpu.ok
    rss_delta = float(res_gpu.data["max_rss_mib"]) - float(res_cpu.data["max_rss_mib"])
    metal_mm = (e2e_config.effective_repo_root / "lutools/src/backends/gpu/metal/metal_photo_resident.mm").read_text(encoding="utf-8")
    uses_nocopy = "newBufferWithBytesNoCopy" in metal_mm
    phase.record_metrics(
        cpu_rss_mib=round(res_cpu.data["max_rss_mib"], 2),
        metal_rss_mib=round(res_gpu.data["max_rss_mib"], 2),
        rss_delta_mib=round(rss_delta, 2),
        uses_bytes_nocopy=uses_nocopy,
    )

    def _check() -> None:
        assert uses_nocopy, "metal_photo_resident.mm does not use newBufferWithBytesNoCopy: for zero-copy rawCache_"
        assert rss_delta <= 300.0, f"Metal fullResident RSS delta {rss_delta:.1f} MiB > 300 MiB"

    phase.strict_gate(
        "T1-F11-03",
        _check,
        "Metal fullResident upload must use page-aligned newBufferWithBytesNoCopy: with minimal RSS overhead",
    )


@pytest.mark.tier1
@pytest.mark.feature("F11")
@pytest.mark.post_opt_strict
@pytest.mark.hw_device("android")
def test_t1_f11_04(e2e_config, client_runners, phase) -> None:
    ndk_res = client_runners.run_android_script("ndk-compile.sh")
    assert ndk_res.ok, ndk_res.stderr
    gpu_dir = e2e_config.effective_repo_root / "lutools/src/backends/gpu/gles"
    gles_txt = "\n".join(
        (gpu_dir / fname).read_text(encoding="utf-8", errors="replace")
        for fname in ("gles_photo_context.cpp", "gles_program_cache.h")
        if (gpu_dir / fname).is_file()
    )
    has_prog_bin = "glProgramBinary" in gles_txt

    avail, probe_out = client_runners.probe_adb_physical_device(adb_port=5039)
    if not avail:
        avail, probe_out = client_runners.probe_adb_physical_device(adb_port=5037)
    phase.record_metrics(ndk_compile_ms=ndk_res.wall_ms, has_glProgramBinary=has_prog_bin, adb_attached=avail)
    phase.require_hw(
        "T1-F11-04",
        "android",
        avail,
        probe_out,
        "No physical Android device attached for GLES glProgramBinary persistent cache verification",
    )

    def _check() -> None:
        assert has_prog_bin

    phase.strict_gate(
        "T1-F11-04",
        _check,
        "Android GLES glProgramBinary persistent cache must be created and reused across cold restarts",
    )


@pytest.mark.tier1
@pytest.mark.feature("F11")
@pytest.mark.parity_always
@pytest.mark.remote_win
def test_t1_f11_05(e2e_config, client_runners, phase) -> None:
    ct = subprocess.run(
        ["ctest", "--test-dir", str(e2e_config.build_dir), "--output-on-failure", "-R", "^d3d11_shader_cache$"],
        cwd=str(e2e_config.effective_repo_root),
        capture_output=True,
        text=True,
        check=False,
    )
    phase.record_metrics(host_d3d11_cache_ctest_rc=ct.returncode)
    assert ct.returncode == 0, f"Host d3d11_shader_cache ctest failed:\n{ct.stdout}\n{ct.stderr}"

    has_win = client_runners.has_win_profile("125") or client_runners.has_win_profile("207")
    phase.require_env(
        "T1-F11-05",
        "windows",
        has_win,
        f"win_profiles={client_runners.win_profiles!r}",
        "Windows remote profiles (207/125) not requested; host d3d11_shader_cache unit test passed",
    )
    for prof in ("207", "125"):
        if client_runners.has_win_profile(prof):
            wres = client_runners.run_windows_build_remote(prof, verify_args=["--ctest-filter", "d3d11_shader_cache"])
            assert wres.ok, f"Windows profile {prof} d3d11_shader_cache failed:\n{wres.stdout[-1500:]}"


# ============================================================================
# F12: End-of-Pipeline GPU Geometry / Crop / Sharpen / Dither (T1-F12-01 .. T1-F12-05)
# ============================================================================


def _f12_geo_recipe(input_path: Path, out_path: Path, *, sharpen: str = "standard") -> dict[str, Any]:
    return {
        "schema_version": 5,
        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
        "input": {"path": str(input_path), "type": "raw"},
        "edits": {
            "exposure": {"mode": "preview", "ev": 0.0},
            "geometry": {
                "crop": {"x": 0.1, "y": 0.1, "width": 0.8, "height": 0.8},
                "straighten_degrees": 3.2,
                "perspective": {"horizontal": 0.15, "vertical": 0.0},
            },
        },
        "output": {"path": str(out_path), "format": "png", "output_sharpening": sharpen},
    }


@pytest.mark.tier1
@pytest.mark.feature("F12")
@pytest.mark.parity_always
def test_t1_f12_01(e2e_config, cabi_driver, oracle, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    recipe = _write_json(e2e_tmp / "f12.json", _f12_geo_recipe(arw, e2e_tmp / "out.png"))
    raw_auto = e2e_tmp / "auto.rgb8"
    raw_off = e2e_tmp / "off.rgb8"

    r_auto = cabi_driver.run(
        "render-sdr",
        [
            "--input", str(arw),
            "--gpu", "auto",
            "--preview-edge", "512",
            "--output-format", "rgb8",
            "--dump-raw", str(raw_auto),
            "--edit-json-file", str(recipe),
        ],
    )
    r_off = cabi_driver.run(
        "render-sdr",
        [
            "--input", str(arw),
            "--gpu", "off",
            "--preview-edge", "512",
            "--output-format", "rgb8",
            "--dump-raw", str(raw_off),
            "--edit-json-file", str(recipe),
        ],
    )
    assert r_auto.ok and r_off.ok
    w, h = r_auto.data["width"], r_auto.data["height"]
    assert (w, h) == (r_off.data["width"], r_off.data["height"])
    cmp = oracle.compare_rgb8(raw_auto.read_bytes(), raw_off.read_bytes(), w, h, channels=3)
    phase.record_metrics(backend=r_auto.data["backend"], width=w, height=h, rmse_u8=round(cmp.rmse_u8, 4))
    assert cmp.rmse_u8 <= 1.5


@pytest.mark.tier1
@pytest.mark.feature("F12")
@pytest.mark.post_opt_strict
def test_t1_f12_02(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    recipe = _write_json(e2e_tmp / "f12_force.json", _f12_geo_recipe(arw, e2e_tmp / "out.png"))
    res = cabi_driver.run(
        "render-sdr",
        ["--input", str(arw), "--gpu", "force", "--preview-edge", "512", "--edit-json-file", str(recipe)],
    )
    phase.record_metrics(
        status=res.data.get("status"),
        backend=res.data.get("backend"),
        fallback_reason=res.data.get("fallback_reason"),
    )

    def _check() -> None:
        assert res.ok, res.data
        assert res.data["status"] == 0
        assert res.data["backend"] in ("metal", "d3d11")

    phase.strict_gate(
        "T1-F12-02",
        _check,
        "GPU Force with active geometry (crop + straighten + perspective) must succeed on GPU",
    )


@pytest.mark.tier1
@pytest.mark.feature("F12")
@pytest.mark.post_opt_strict
def test_t1_f12_03(e2e_config, cabi_driver, oracle, e2e_tmp, phase) -> None:
    dng = e2e_config.fixture("bayer-demosaic.dng")
    recipe = _write_json(
        e2e_tmp / "f12_sharp.json",
        {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(dng), "type": "raw"},
            "edits": {"exposure": {"mode": "scene", "ev": 0.0}},
            "output": {"path": str(e2e_tmp / "out.png"), "format": "png", "output_sharpening": "high"},
        },
    )
    raw_force = e2e_tmp / "force.rgb8"
    raw_off = e2e_tmp / "off.rgb8"
    r_force = cabi_driver.run(
        "render-sdr",
        ["--input", str(dng), "--gpu", "force", "--output-format", "rgb8", "--dump-raw", str(raw_force), "--edit-json-file", str(recipe)],
    )
    r_off = cabi_driver.run(
        "render-sdr",
        ["--input", str(dng), "--gpu", "off", "--output-format", "rgb8", "--dump-raw", str(raw_off), "--edit-json-file", str(recipe)],
    )
    assert r_off.ok
    gpu_srcs = "\n".join(
        p.read_text(encoding="utf-8", errors="replace")
        for p in sorted((e2e_config.effective_repo_root / "lutools/src/backends/gpu/metal").glob("metal_photo*"))
    ).lower()
    gpu_has_dither_sharpen = ("dither" in gpu_srcs or "quantizetpdf" in gpu_srcs) and (
        "outputsharpening" in gpu_srcs or "output_sharpen" in gpu_srcs
    )
    phase.record_metrics(
        force_status=r_force.data.get("status"),
        force_backend=r_force.data.get("backend"),
        fallback_reason=r_force.data.get("fallback_reason"),
        gpu_has_dither_sharpen=gpu_has_dither_sharpen,
    )

    def _check() -> None:
        assert r_force.ok, r_force.data
        assert r_force.data["backend"] in ("metal", "d3d11")
        w, h = r_off.data["width"], r_off.data["height"]
        cmp = oracle.compare_rgb8(raw_force.read_bytes(), raw_off.read_bytes(), w, h, channels=3)
        assert cmp.rmse_u8 <= 1.5
        assert gpu_has_dither_sharpen, (
            "output_sharpening + RGBA8 dithering still execute on CPU pipeline_io.cpp instead of GPU shaders"
        )

    phase.strict_gate(
        "T1-F12-03",
        _check,
        "GPU Force with output_sharpening=high + RGBA8 dithering must succeed matching CPU stats",
    )


@pytest.mark.tier1
@pytest.mark.feature("F12")
@pytest.mark.parity_always
def test_t1_f12_04(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    dng = e2e_config.fixture("linear-uncompressed.dng")
    recipe = _write_json(
        e2e_tmp / "f12_size.json",
        {
            "schema_version": 5,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "input": {"path": str(dng), "type": "raw"},
            "edits": {
                "exposure": {"mode": "scene", "ev": 0.0},
                "geometry": {
                    "quarter_turns": 1,
                    "crop": {"x": 0.0, "y": 0.0, "width": 0.5, "height": 0.5},
                },
            },
            "output": {"path": str(e2e_tmp / "out.png"), "format": "png"},
        },
    )
    res = cabi_driver.run(
        "render-sdr",
        ["--input", str(dng), "--gpu", "auto", "--intent", "final", "--edit-json-file", str(recipe)],
    )
    assert res.ok, res.data
    phase.record_metrics(
        width=res.data["width"],
        height=res.data["height"],
        geometry_width=res.data["geometry_width"],
        geometry_height=res.data["geometry_height"],
    )
    assert res.data["geometry_status"] == 0
    assert res.data["geometry_width"] == res.data["width"]
    assert res.data["geometry_height"] == res.data["height"]
    assert res.data["width"] > 0 and res.data["height"] > 0


@pytest.mark.tier1
@pytest.mark.feature("F12")
@pytest.mark.post_opt_strict
def test_t1_f12_05(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    recipe = _write_json(e2e_tmp / "f12_fast.json", _f12_geo_recipe(arw, e2e_tmp / "out.png", sharpen="high"))
    res = cabi_driver.run(
        "render-sdr",
        ["--input", str(arw), "--gpu", "force", "--check-fast-gpu", "--edit-json-file", str(recipe)],
    )
    assert res.ok, res.data
    supported = bool(res.data.get("fast_full_res_gpu_supported"))
    phase.record_metrics(fast_full_res_gpu_supported=supported)

    def _check() -> None:
        assert supported is True

    phase.strict_gate(
        "T1-F12-05",
        _check,
        "sony2fuji_session_supports_fast_full_res_gpu must return 1 for crop + straighten + output sharpening",
    )


# ============================================================================
# F13: Full HDR GPU Pipeline & C5 Compute Shaders (T1-F13-01 .. T1-F13-05)
# ============================================================================


@pytest.mark.tier1
@pytest.mark.feature("F13")
@pytest.mark.parity_always
def test_t1_f13_01(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    hdr_jpg = e2e_config.fixture("hdr/apple-legacy-macos26.jpg")
    look_cube = e2e_config.fixture("hdr-look-linear.cube")
    recipe = _write_json(
        e2e_tmp / "hdr_v16.json",
        {
            "schema_version": 16,
            "processing": {"family": "rawlab_hdr", "version": 9, "quality": "standard"},
            "input": {"path": str(hdr_jpg), "type": "hdr_raster"},
            "edits": {
                "exposure": {"ev": 0.35},
                "white_balance": {"mode": "relative", "relative_temperature": 6500.0, "relative_tint": 0.0},
                "tone": {"contrast": 1.1, "saturation": 1.05, "highlights": -0.2, "shadows": 0.2},
                "color_grading": {
                    "shadows": {"hue": 210, "saturation": 15, "luminance": -5},
                    "highlights": {"hue": 40, "saturation": 18, "luminance": 5},
                    "global": {"hue": 0, "saturation": 0, "luminance": 0},
                    "blending": 55,
                    "balance": 10,
                },
                "detail": {"sharpening": 0.8, "clarity": 0.25, "dehaze": 0.15, "denoise": 0.2},
                "look": {"path": str(look_cube), "strength": 0.75},
            },
            "output": {"path": str(e2e_tmp / "out.jpg"), "format": "hdr_jpeg", "base_color": "display_p3"},
        },
    )
    r1 = cabi_driver.run("hdr-render", ["--input", str(hdr_jpg), "--gpu", "off", "--edit-json-file", str(recipe)])
    r2 = cabi_driver.run("hdr-render", ["--input", str(hdr_jpg), "--gpu", "off", "--edit-json-file", str(recipe)])
    assert r1.ok and r2.ok
    phase.record_metrics(
        width=r1.data["width"],
        height=r1.data["height"],
        hdr_hash_match=(r1.data["hdr_fnv1a64"] == r2.data["hdr_fnv1a64"]),
        sdr_hash_match=(r1.data["sdr_fnv1a64"] == r2.data["sdr_fnv1a64"]),
    )
    assert r1.data["width"] > 0 and r1.data["height"] > 0
    assert r1.data["hdr_fnv1a64"] == r2.data["hdr_fnv1a64"]
    assert r1.data["sdr_fnv1a64"] == r2.data["sdr_fnv1a64"]


@pytest.mark.tier1
@pytest.mark.feature("F13")
@pytest.mark.post_opt_strict
def test_t1_f13_02(cli_driver, phase) -> None:
    caps = cli_driver.capabilities()
    assert caps.ok and caps.envelope is not None
    hdr = caps.envelope["result"]["hdr"]
    phase.record_metrics(hdr_backend=hdr.get("backend"), hdr_gpu_force=hdr.get("gpu_force"))

    def _check() -> None:
        assert hdr.get("backend") != "cpu", f"hdr.backend is {hdr.get('backend')!r}"
        assert hdr.get("gpu_force") != "unsupported", f"hdr.gpu_force is {hdr.get('gpu_force')!r}"

    phase.strict_gate(
        "T1-F13-02",
        _check,
        "CLI --capabilities --json must report GPU-capable hdr.backend and hdr.gpu_force != unsupported",
    )


@pytest.mark.tier1
@pytest.mark.feature("F13")
@pytest.mark.post_opt_strict
def test_t1_f13_03(e2e_config, cabi_driver, phase) -> None:
    proraw = e2e_config.sample_iphone12_proraw()
    r_cpu = cabi_driver.run("hdr-render", ["--input", str(proraw), "--kind", "proraw", "--long-edge", "1024", "--gpu", "off"])
    r_gpu = cabi_driver.run("hdr-render", ["--input", str(proraw), "--kind", "proraw", "--long-edge", "1024", "--gpu", "force"])
    assert r_cpu.ok, r_cpu.data
    phase.record_metrics(
        cpu_ms=r_cpu.data["elapsed_ms"],
        gpu_ok=r_gpu.ok,
        gpu_status=r_gpu.data.get("status"),
        gpu_backend=r_gpu.data.get("backend"),
    )

    def _check() -> None:
        assert r_gpu.ok, r_gpu.data
        assert r_gpu.data.get("backend") in ("metal", "d3d11")

    phase.strict_gate(
        "T1-F13-03",
        _check,
        "HDR Force GPU render on ProRAW must execute on Metal/D3D11",
    )


@pytest.mark.tier1
@pytest.mark.feature("F13")
@pytest.mark.post_opt_strict
def test_t1_f13_04(e2e_config, cabi_driver, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    r_cpu = cabi_driver.run(
        "wavelet-c5",
        ["--input", str(arw), "--version", "2", "--long-edge", "512", "--gpu", "off"],
    )
    r_gpu = cabi_driver.run(
        "wavelet-c5",
        ["--input", str(arw), "--version", "2", "--long-edge", "512", "--gpu", "force"],
    )
    assert r_cpu.ok
    phase.record_metrics(
        force_status=r_gpu.data.get("status"),
        force_backend=r_gpu.data.get("backend"),
        fallback_reason=r_gpu.data.get("fallback_reason"),
    )

    def _check() -> None:
        assert r_gpu.ok, r_gpu.data
        assert r_gpu.data.get("status") == 0
        assert r_gpu.data.get("backend") in ("metal", "d3d11")

    phase.strict_gate(
        "T1-F13-04",
        _check,
        "C5 6-level wavelet under GpuMode::Force must run on GPU compute shaders",
    )


@pytest.mark.tier1
@pytest.mark.feature("F13")
@pytest.mark.parity_always
def test_t1_f13_05(e2e_config, cli_driver, oracle, e2e_tmp, phase) -> None:
    proraw = e2e_config.sample_iphone12_proraw()
    out_jpg = e2e_tmp / "out_hdr.jpg"
    recipe = _write_json(
        e2e_tmp / "hdr_v19.json",
        {
            "schema_version": 19,
            "processing": {"family": "rawlab_hdr", "version": 10, "quality": "standard"},
            "input": {"path": str(proraw), "type": "proraw"},
            "edits": {
                "exposure": {"ev": 0.2},
                "white_balance": {"mode": "relative", "relative_temperature": 6500, "relative_tint": 0},
            },
            "output": {
                "path": str(out_jpg),
                "format": "hdr_jpeg",
                "base_color": "display_p3",
                "jpeg_quality": 93,
                "size": {"mode": "limit_long_edge", "long_edge": 1024},
            },
        },
    )
    exp_res = cli_driver.export(recipe)
    assert exp_res.ok, exp_res.stderr
    assert out_jpg.is_file()
    gainmap = oracle.has_gainmap_metadata(out_jpg)
    info_res = cli_driver.info(out_jpg)
    assert info_res.ok, info_res.stderr
    phase.record_metrics(gainmap=gainmap, export_ms=exp_res.wall_ms)
    assert gainmap is True


# ============================================================================
# F14: AI DualDn Heterogeneous Double-Buffered Pipeline (T1-F14-01 .. T1-F14-05)
# ============================================================================


@pytest.mark.tier1
@pytest.mark.feature("F14")
@pytest.mark.parity_always
def test_t1_f14_01(e2e_config, cabi_driver, phase) -> None:
    res = _get_or_run_ai_probe(e2e_config, cabi_driver)
    assert res.ok, res.data
    phase.record_metrics(
        ai_available=res.data["ai_available"],
        ai_hardware_available=res.data["ai_hardware_available"],
        ai_backend=res.data["ai_backend"],
        prepare_ms=round(res.data["prepare_ms"], 1),
        process_ms=round(res.data["process_ms"], 1),
    )
    assert res.data["ai_available"] is True
    assert res.data["ai_hardware_available"] is True
    assert res.data["width"] > 0 and res.data["height"] > 0


@pytest.mark.tier1
@pytest.mark.feature("F14")
@pytest.mark.post_opt_strict
def test_t1_f14_02(e2e_config, cabi_driver, phase) -> None:
    res = _get_or_run_ai_probe(e2e_config, cabi_driver)
    assert res.ok, res.data
    ai_backend = str(res.data.get("ai_backend", ""))
    repo = e2e_config.effective_repo_root
    dualdn_rt = (repo / "lutools/src/backends/ai/dualdn_runtime.cpp").read_text(encoding="utf-8", errors="replace")
    onnx_graph = (repo / "lutools/src/backends/ai/onnx_graph.cpp").read_text(encoding="utf-8", errors="replace")
    has_hw_gpu_ai = (
        ("RAW=CoreML" in ai_backend and "RGB:CoreML" in ai_backend)
        or ("RAW=DirectML" in ai_backend and "RGB:DirectML" in ai_backend)
    )
    has_hetero_ring = ("RgbSlotStage" in dualdn_rt) or ("IoBinding" in onnx_graph)
    has_native_zero_copy_test = (repo / "lutools/tests/dualdn_native_tests.cpp").is_file()
    phase.record_metrics(
        ai_backend=ai_backend,
        has_hw_gpu_ai=has_hw_gpu_ai,
        has_hetero_ring=has_hetero_ring,
        has_native_zero_copy_test=has_native_zero_copy_test,
    )

    def _check() -> None:
        assert has_hw_gpu_ai, (
            f"DualDn RAW/RGB networks must run on CoreML/DirectML hardware GPU (ISP:CPU overlaps with GPU RGB): "
            f"ai_backend={ai_backend!r}"
        )
        assert has_hetero_ring, "Heterogeneous overlapped DualDn ring (RgbSlotStage / IoBinding) missing"
        assert has_native_zero_copy_test, "dualdn_native_tests.cpp zero-copy parity test missing"

    phase.strict_gate(
        "T1-F14-02",
        _check,
        "DualDn RAW & RGB networks must execute on CoreML/DirectML GPU with overlapped heterogeneous ISP:CPU || RGB:GPU ring",
    )


@pytest.mark.tier1
@pytest.mark.feature("F14")
@pytest.mark.post_opt_strict
def test_t1_f14_03(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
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
        ["--input", str(arw), "--kind", "camera_raw", "--long-edge", "1280", "--edit-json-file", str(recipe)],
    )
    assert res.ok, res.data
    decode_cnt = int(res.data.get("raw_decode_count", 0))
    repo = e2e_config.effective_repo_root
    ai_srcs = "\n".join(
        (repo / rel).read_text(encoding="utf-8", errors="replace")
        for rel in ("lutools/src/backends/ai/dualdn_runtime.cpp", "lutools/src/backends/ai/onnx_graph.cpp", "lutools/src/backends/ai/network_graph.cpp")
        if (repo / rel).is_file()
    )
    has_single_demosaic_ai = (
        "RgbSlotStage" in ai_srcs
        or "IoBinding" in ai_srcs
        or "double_buffer" in ai_srcs.lower()
    )
    phase.record_metrics(
        raw_decode_count=decode_cnt,
        has_single_demosaic_ai=has_single_demosaic_ai,
        hdr_elapsed_ms=res.data.get("elapsed_ms"),
    )

    def _check() -> None:
        assert decode_cnt == 1, f"Expected single RAW decode, got {decode_cnt}"
        assert has_single_demosaic_ai, (
            "Heterogeneous overlapped GPU AI DualDn (RgbSlotStage / IoBinding) + single-demosaic pipeline not found"
        )

    phase.strict_gate(
        "T1-F14-03",
        _check,
        "Camera RAW HDR AI must perform single demosaic with GPU-accelerated overlapped DualDn",
    )


@pytest.mark.tier1
@pytest.mark.feature("F14")
@pytest.mark.parity_always
def test_t1_f14_04(e2e_config, cabi_driver, phase) -> None:
    res = _get_or_run_ai_probe(e2e_config, cabi_driver)
    assert res.ok, res.data
    prep_ms = float(res.data["prepare_ms"])
    blend_ms = float(res.data["blend_process_ms"])
    blend_set_ms = float(res.data.get("blend_set_ms", 0.0))
    proc_ms = float(res.data["process_ms"])
    blend_max_diff = int(res.data.get("blend_max_diff", 0))
    blend_decode_delta = int(res.data.get("blend_raw_decode_delta", -1))
    hash_1_0 = int(res.data.get("fnv1a64_blend_1_0", 0))
    hash_0_5 = int(res.data.get("fnv1a64_blend_0_5", 0))
    phase.record_metrics(
        prepare_ms=round(prep_ms, 2),
        process_ms=round(proc_ms, 2),
        blend_set_ms=round(blend_set_ms, 3),
        blend_process_ms=round(blend_ms, 2),
        blend_raw_decode_delta=blend_decode_delta,
        blend_max_diff=blend_max_diff,
    )
    # Blending from cached DualDn output skips AI inference & prepare_ai and produces distinct blended pixels.
    assert blend_max_diff > 0 and hash_1_0 != hash_0_5, (
        f"ai_denoise_blend(0.5) did not change pixels vs blend=1.0 (max_diff={blend_max_diff})"
    )
    assert blend_set_ms < 50.0, f"set_ai_denoise_blend took {blend_set_ms:.2f}ms >= 50ms"
    assert blend_ms < 5000.0
    assert blend_ms <= max(proc_ms * 1.5, 500.0)


@pytest.mark.tier1
@pytest.mark.feature("F14")
@pytest.mark.parity_always
def test_t1_f14_05(e2e_config, client_runners, phase) -> None:
    model_dir = e2e_config.sample_ai_model_dir()
    ort_dir = e2e_config.shared_cache_dir / "onnxruntime/1.23.2/onnxruntime-osx-arm64-1.23.2"
    env = {
        "RAWLAB_DUALDN_MODEL_DIR": str(model_dir),
        "RAWLAB_ONNXRUNTIME_ROOT": str(ort_dir),
    }
    import os
    merged_env = {**os.environ, **env}
    ct = subprocess.run(
        [
            "ctest",
            "--test-dir", str(e2e_config.build_dir),
            "--parallel", "1",
            "-R", "^(ai_session_memory|dualdn_native|dualdn_api)$",
            "--output-on-failure",
        ],
        cwd=str(e2e_config.effective_repo_root),
        env=merged_env,
        capture_output=True,
        text=True,
        check=False,
    )
    phase.record_metrics(ctest_rc=ct.returncode, win_profiles=",".join(client_runners.win_profiles) or "none")
    assert ct.returncode == 0, f"Core ML AI gate failed:\n{ct.stdout}\n{ct.stderr}"

    if client_runners.has_win_profile("125"):
        wres = client_runners.run_windows_build_remote(
            "125",
            verify_args=["--ctest-filter", "^(dualdn_gpu_policy|dualdn_geometry|dualdn_package)$"],
        )
        assert wres.ok, f"Windows 125 DirectML gate failed:\n{wres.stdout[-1500:]}"
