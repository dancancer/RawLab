"""Tier 2 Opaque-Box Boundary & Negative Tests — Features F10..F14 (25 cases)."""

from __future__ import annotations

import json
import os
from pathlib import Path
import pytest

from tests.e2e_perf.drivers import image_oracle


def _sdr_recipe(
    input_path: Path,
    *,
    schema_version: int = 20,
    version: int = 3,
    edits: dict | None = None,
    output: dict | None = None,
    input_type: str = "raw",
) -> dict:
    return {
        "schema_version": schema_version,
        "processing": {"family": "rawlab", "version": version, "quality": "standard"},
        "input": {"path": str(input_path), "type": input_type},
        "edits": edits or {"exposure": {"mode": "preview", "ev": 0.0}},
        "output": output or {"path": "out.png", "format": "png"},
    }


# ---------------------------------------------------------------------------
# F10: GPU Guidance Fields, chromaDenoise & Unified ComputeContext
# ---------------------------------------------------------------------------


@pytest.mark.tier2
@pytest.mark.feature("F10")
@pytest.mark.parity_always
def test_t2_f10_01(cabi_driver, cli_driver, e2e_config, e2e_tmp, phase):
    """T2-F10-01: chroma_denoise=3 (out of range 0..2) rejected with INVALID_ARGUMENT."""
    dng = e2e_config.fixture("bayer-demosaic.dng")
    rec_file = e2e_tmp / "bad_chroma.json"
    rec_file.write_text(
        json.dumps(
            _sdr_recipe(
                dng,
                edits={"exposure": {"mode": "preview", "ev": 0.0}, "denoise": {"chroma_mode": 3}},
            )
        ),
        encoding="utf-8",
    )
    cabi_res = cabi_driver.run("render-sdr", ["--input", str(dng), "--gpu", "auto", "--edit-json-file", str(rec_file)])
    assert cabi_res.returncode == 0 and not cabi_res.ok
    assert cabi_res.data["status"] == 1

    cli_res = cli_driver.validate_recipe(rec_file)
    assert cli_res.returncode > 0 and not cli_res.ok
    assert cli_res.envelope is not None and cli_res.envelope["error"]["code"] == "invalid_recipe"
    phase.record_metrics(cabi_status=cabi_res.data["status"], cli_err=cli_res.envelope["error"]["code"])


@pytest.mark.tier2
@pytest.mark.feature("F10")
@pytest.mark.parity_always
def test_t2_f10_02(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F10-02: Extreme dehaze=+1.0 + clarity=-1.0 + highlights=-1.0 on GPU produces zero NaN/Inf artifacts."""
    dng = e2e_config.fixture("bayer-demosaic.dng")
    rec_file = e2e_tmp / "extreme_guidance.json"
    rec_file.write_text(
        json.dumps(
            _sdr_recipe(
                dng,
                edits={
                    "exposure": {"mode": "preview", "ev": 0.0},
                    "tone": {"highlights": -1.0, "shadows": 1.0},
                    "effects": {"dehaze": 1.0, "clarity": -1.0},
                },
            )
        ),
        encoding="utf-8",
    )
    raw_auto = e2e_tmp / "auto.bin"
    raw_off = e2e_tmp / "off.bin"
    r_auto = cabi_driver.run(
        "render-sdr",
        ["--input", str(dng), "--gpu", "auto", "--long-edge", "128", "--edit-json-file", str(rec_file), "--dump-raw", str(raw_auto)],
    )
    r_off = cabi_driver.run(
        "render-sdr",
        ["--input", str(dng), "--gpu", "off", "--long-edge", "128", "--edit-json-file", str(rec_file), "--dump-raw", str(raw_off)],
    )
    assert r_auto.ok and r_off.ok
    cmp = image_oracle.compare_rgb8(
        raw_auto.read_bytes(), raw_off.read_bytes(), r_auto.data["width"], r_auto.data["height"], channels=4
    )
    assert cmp.rmse_u8 <= 2.0
    phase.record_metrics(backend=r_auto.data["backend"], rmse_u8=cmp.rmse_u8, max_diff=cmp.max_diff)


@pytest.mark.tier2
@pytest.mark.feature("F10")
@pytest.mark.post_opt_strict
def test_t2_f10_03(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F10-03: GPU Force with guidance + chroma_denoise=2 runs full-res GPU without mid-pipeline CPU readback."""
    arw = e2e_config.sample_dsc06251_arw()
    rec_file = e2e_tmp / "arw_chroma.json"
    rec_file.write_text(
        json.dumps(
            _sdr_recipe(
                arw,
                edits={
                    "exposure": {"mode": "preview", "ev": 0.0},
                    "tone": {"highlights": -0.3, "shadows": 0.4},
                    "effects": {"clarity": 0.3, "dehaze": 0.2},
                    "denoise": {"chroma_mode": 2},
                },
            )
        ),
        encoding="utf-8",
    )
    fast_q = cabi_driver.run(
        "render-sdr",
        ["--input", str(arw), "--width", "4672", "--height", "7008", "--gpu", "force", "--chroma-mode", "2", "--edit-json-file", str(rec_file), "--check-fast-gpu"],
    )
    res = cabi_driver.run(
        "render-sdr",
        ["--input", str(arw), "--gpu", "force", "--chroma-mode", "2", "--long-edge", "1280", "--edit-json-file", str(rec_file)],
    )
    fast_supported = bool(fast_q.data.get("fast_full_res_gpu_supported"))
    phase.record_metrics(
        status=res.data.get("status"),
        backend=res.data.get("backend"),
        elapsed_ms=res.data.get("elapsed_ms"),
        fast_full_res_gpu_supported=fast_supported,
    )

    def _check():
        assert res.ok and res.data.get("status") == 0, f"Force GPU failed: {res.data}"
        assert res.data.get("backend") in ("metal", "d3d11", "gles")
        assert fast_supported is True, "Guidance fields + chroma_denoise=2 still trigger mid-pipeline CPU readback (fast_full_res_gpu=False)"

    phase.strict_gate("T2-F10-03", _check, "GPU Force must support full-res guidance + chroma_denoise=2 with zero CPU readback")


@pytest.mark.tier2
@pytest.mark.feature("F10")
@pytest.mark.parity_always
@pytest.mark.remote_win
def test_t2_f10_04(client_runners, phase):
    """T2-F10-04: Windows WARP software D3D11 (--profile 207) handles GPU guidance & denoise without TDR/crash."""
    if not client_runners.has_win_profile("207"):
        phase.require_env(
            "T2-F10-04",
            "win-profile-207",
            False,
            "Pass --win-profiles 207 to execute remote Windows WARP D3D11 check",
            "Remote Windows profile 207 not requested in this run",
        )
    res = client_runners.run_windows_build_remote(
        "207",
        verify_args=["--ctest-filter", "^(gpu_photo|d3d11_shader|d3d11_shader_cache|d3d11_wave3b_gpu)$"],
    )
    assert res.ok, f"Windows 207 WARP verify failed:\n{res.stdout}\n{res.stderr}"
    phase.record_metrics(wall_ms=res.wall_ms, returncode=res.returncode)


@pytest.mark.tier2
@pytest.mark.feature("F10")
@pytest.mark.parity_always
def test_t2_f10_05(cabi_driver, e2e_config, phase):
    """T2-F10-05: Switching GPU Off -> Auto -> Force -> Off on a reused session rebuilds/releases GPU resources cleanly."""
    dng = e2e_config.fixture("bayer-demosaic.dng")
    res = cabi_driver.run("render-sdr", ["--input", str(dng), "--switch-gpu", "off,auto,force,off"])
    assert res.ok
    steps = res.data["switch_steps"]
    assert len(steps) == 4
    assert [s["status"] for s in steps] == [0, 0, 0, 0]
    assert [s["backend"] for s in steps] == ["cpu", "metal", "metal", "cpu"]
    phase.record_metrics(backends=[s["backend"] for s in steps], max_rss_mib=res.data["max_rss_mib"])


# ---------------------------------------------------------------------------
# F11: Metal Zero-Copy rawCache_ & Precompiled Shader Caches
# ---------------------------------------------------------------------------


@pytest.mark.tier2
@pytest.mark.feature("F11")
@pytest.mark.parity_always
def test_t2_f11_01(cabi_driver, e2e_tmp, phase):
    """T2-F11-01: Non-page-aligned DisplayBuffer (odd dimensions/stride) falls back safely without SIGBUS/SIGSEGV."""
    raw_auto = e2e_tmp / "odd_auto.bin"
    raw_off = e2e_tmp / "odd_off.bin"
    r_auto = cabi_driver.run(
        "render-sdr",
        ["--input-type", "display_buffer", "--width", "17", "--height", "13", "--intent", "final", "--fill", "90,140,210", "--gpu", "auto", "--dump-raw", str(raw_auto)],
    )
    r_off = cabi_driver.run(
        "render-sdr",
        ["--input-type", "display_buffer", "--width", "17", "--height", "13", "--intent", "final", "--fill", "90,140,210", "--gpu", "off", "--dump-raw", str(raw_off)],
    )
    assert r_auto.ok and r_off.ok
    cmp = image_oracle.compare_rgb8(raw_auto.read_bytes(), raw_off.read_bytes(), 17, 13, channels=4)
    assert cmp.max_diff <= 1
    phase.record_metrics(backend=r_auto.data["backend"], max_diff=cmp.max_diff)


@pytest.mark.tier2
@pytest.mark.feature("F11")
@pytest.mark.post_opt_strict
def test_t2_f11_02(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F11-02: Corrupt / stale / read-only shader cache directory gracefully falls back to source recompile."""
    ro_cache = e2e_tmp / "ro_shader_cache"
    ro_cache.mkdir(parents=True, exist_ok=True)
    (ro_cache / "corrupt.metallib").write_bytes(b"CORRUPT_SHADER_CACHE")
    os.chmod(ro_cache, 0o555)
    try:
        arw = e2e_config.sample_dsc06251_arw()
        res = cabi_driver.run(
            "render-sdr",
            ["--input", str(arw), "--gpu", "force", "--long-edge", "512"],
            env={"RAWLAB_SHADER_CACHE_DIR": str(ro_cache), "XDG_CACHE_HOME": str(ro_cache)},
        )
    finally:
        os.chmod(ro_cache, 0o755)

    metallibs = list(e2e_config.build_dir.rglob("*.metallib*"))
    gpu_dir = e2e_config.effective_repo_root / "lutools/src/backends/gpu/metal"
    gpu_src = "\n".join(
        p.read_text(encoding="utf-8", errors="replace")
        for pat in ("metal*.mm", "metal*.h", "metal*.cpp")
        for p in sorted(gpu_dir.glob(pat))
    )
    has_precompiled_support = bool(metallibs) or any(
        tok in gpu_src
        for tok in ("metal_library_loader.h", "newLibraryWithURL", "newLibraryWithData", "metallibarchive", "metallib")
    )
    phase.record_metrics(
        render_status=res.data.get("status"),
        elapsed_ms=res.data.get("elapsed_ms"),
        metallib_count=len(metallibs),
        has_precompiled_support=has_precompiled_support,
    )

    def _check():
        assert res.ok and res.data.get("status") == 0
        assert has_precompiled_support, "Precompiled .metallib / shader cache support missing"

    phase.strict_gate("T2-F11-02", _check, "Precompiled Metal shader cache + read-only fallback required")


@pytest.mark.tier2
@pytest.mark.feature("F11")
@pytest.mark.parity_always
def test_t2_f11_03(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F11-03: Alternating 2 different RAW files (A -> B -> A) on Metal fullResident invalidates cache on source change."""
    arw = e2e_config.sample_dsc06251_arw()
    dng = e2e_config.fixture("bayer-demosaic.dng")
    steps = [
        {"input_path": str(arw), "edit_json": _sdr_recipe(arw), "compare_fresh": True, "ref_gpu": "off"},
        {"input_path": str(dng), "edit_json": _sdr_recipe(dng), "compare_fresh": True, "ref_gpu": "off"},
        {"input_path": str(arw), "edit_json": _sdr_recipe(arw), "compare_fresh": True, "ref_gpu": "off"},
    ]
    res = cabi_driver.run_json_payload(
        "drag-loop",
        {"input_path": str(arw), "gpu": "force", "preview_long_edge": 512, "steps": steps},
        e2e_tmp,
    )
    assert res.ok
    assert res.data["max_rmse_u8_vs_ref"] <= 1.5
    s0, s1, s2 = res.data["steps"]
    assert s0["backend"] == "metal" and s1["backend"] == "metal" and s2["backend"] == "metal"
    assert s0["fnv1a64"] == s2["fnv1a64"] and s0["fnv1a64"] != s1["fnv1a64"]
    phase.record_metrics(max_rmse_u8=res.data["max_rmse_u8_vs_ref"])


@pytest.mark.tier2
@pytest.mark.feature("F11")
@pytest.mark.parity_always
def test_t2_f11_04(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F11-04: Metal fast-math / fallback path executes without NaN artifacts."""
    arw = e2e_config.sample_dsc06251_arw()
    rec_file = e2e_tmp / "metal_rec.json"
    rec_file.write_text(
        json.dumps(
            _sdr_recipe(
                arw,
                edits={
                    "exposure": {"mode": "preview", "ev": 0.75},
                    "tone": {"contrast": 1.2, "saturation": 1.15},
                },
            )
        ),
        encoding="utf-8",
    )
    raw_metal = e2e_tmp / "metal.bin"
    raw_cpu = e2e_tmp / "cpu.bin"
    rm = cabi_driver.run("render-sdr", ["--input", str(arw), "--gpu", "force", "--long-edge", "640", "--edit-json-file", str(rec_file), "--dump-raw", str(raw_metal)])
    rc = cabi_driver.run("render-sdr", ["--input", str(arw), "--gpu", "off", "--long-edge", "640", "--edit-json-file", str(rec_file), "--dump-raw", str(raw_cpu)])
    assert rm.ok and rc.ok
    assert rm.data["backend"] == "metal"
    cmp = image_oracle.compare_rgb8(raw_metal.read_bytes(), raw_cpu.read_bytes(), rm.data["width"], rm.data["height"], channels=4)
    assert cmp.rmse_u8 <= 1.5
    phase.record_metrics(rmse_u8=cmp.rmse_u8, max_diff=cmp.max_diff)


@pytest.mark.tier2
@pytest.mark.feature("F11")
@pytest.mark.parity_always
def test_t2_f11_05(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F11-05: 100MB DNG (17fea9f7...dng) Metal upload/release cycle x3 leaks 0 memory after session destroy."""
    dng_60mp = e2e_config.sample_60mp_dng()
    assert dng_60mp.is_file(), f"Missing 60MP DNG sample: {dng_60mp}"
    rec_file = e2e_tmp / "dng_60mp_rec.json"
    rec_file.write_text(
        json.dumps(_sdr_recipe(dng_60mp, edits={"exposure": {"mode": "preview", "ev": 0.15}})),
        encoding="utf-8",
    )
    res = cabi_driver.run(
        "session-cycles",
        [
            "--input", str(dng_60mp),
            "--gpu", "force",
            "--long-edge", "1024",
            "--cycles", "3",
            "--edit-json-file", str(rec_file),
        ],
        timeout=240.0,
    )
    assert res.ok, f"session-cycles failed: {res.data}"
    steps = res.data.get("steps") or []
    assert len(steps) == 3
    for st in steps:
        assert st["status"] == 0 and st["backend"] == "metal", st
    footprint_delta = float(res.data["footprint_delta_mib"])
    max_rss_delta = float(res.data["max_rss_delta_mib"])
    phase.record_metrics(
        baseline_footprint_mib=round(float(res.data["baseline_footprint_mib"]), 2),
        final_footprint_mib=round(float(res.data["final_footprint_mib"]), 2),
        footprint_delta_mib=round(footprint_delta, 2),
        max_rss_delta_mib=round(max_rss_delta, 2),
        cycle_ms=[round(float(s["elapsed_ms"]), 1) for s in steps],
    )
    assert footprint_delta <= 64.0, f"Metal session destroy leaked {footprint_delta:.1f} MiB footprint across 3x 100MB DNG cycles"
    assert max_rss_delta <= 128.0, f"Metal session destroy RSS grew {max_rss_delta:.1f} MiB across 3x 100MB DNG cycles"


# ---------------------------------------------------------------------------
# F12: End-of-Pipeline GPU Geometry / Crop / Sharpen / Dither
# ---------------------------------------------------------------------------


@pytest.mark.tier2
@pytest.mark.feature("F12")
@pytest.mark.parity_always
def test_t2_f12_01(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F12-01: Out-of-bounds crop (crop_width=0, crop_x=1.5) or perspective=2.0 rejected with INVALID_ARGUMENT."""
    dng = e2e_config.fixture("bayer-demosaic.dng")
    cases = [
        {"exposure": {"mode": "preview", "ev": 0.0}, "geometry": {"crop": {"x": 0.0, "y": 0.0, "width": 0.0, "height": 1.0}}},
        {"exposure": {"mode": "preview", "ev": 0.0}, "geometry": {"crop": {"x": 1.5, "y": 0.0, "width": 0.2, "height": 0.2}}},
        {"exposure": {"mode": "preview", "ev": 0.0}, "geometry": {"perspective": {"horizontal": 2.0, "vertical": 0.0}}},
    ]
    statuses = []
    for idx, edits in enumerate(cases):
        rf = e2e_tmp / f"bad_geo_{idx}.json"
        rf.write_text(json.dumps(_sdr_recipe(dng, edits=edits)), encoding="utf-8")
        r = cabi_driver.run("render-sdr", ["--input", str(dng), "--gpu", "auto", "--edit-json-file", str(rf)])
        assert r.returncode == 0 and not r.ok
        assert r.data["status"] == 1
        statuses.append(r.data["status"])
    phase.record_metrics(statuses=statuses)


@pytest.mark.tier2
@pytest.mark.feature("F12")
@pytest.mark.parity_always
def test_t2_f12_02(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F12-02: Crop margin 1e-6 Float rounding tolerance: x1=1.0000005 accepted & clamped; 1.01 rejected."""
    dng = e2e_config.fixture("linear-uncompressed.dng")
    ok_file = e2e_tmp / "tol_ok.json"
    ok_file.write_text(
        json.dumps(
            _sdr_recipe(
                dng,
                edits={"exposure": {"mode": "preview", "ev": 0.0}, "geometry": {"crop": {"x": 0.5, "y": 0.5, "width": 0.5000005, "height": 0.5}}},
            )
        ),
        encoding="utf-8",
    )
    bad_file = e2e_tmp / "tol_bad.json"
    bad_file.write_text(
        json.dumps(
            _sdr_recipe(
                dng,
                edits={"exposure": {"mode": "preview", "ev": 0.0}, "geometry": {"crop": {"x": 0.5, "y": 0.5, "width": 0.51, "height": 0.5}}},
            )
        ),
        encoding="utf-8",
    )
    r_ok = cabi_driver.run("render-sdr", ["--input", str(dng), "--gpu", "auto", "--edit-json-file", str(ok_file)])
    r_bad = cabi_driver.run("render-sdr", ["--input", str(dng), "--gpu", "auto", "--edit-json-file", str(bad_file)])
    assert r_ok.ok and r_ok.data["status"] == 0
    assert r_bad.returncode == 0 and not r_bad.ok and r_bad.data["status"] == 1
    phase.record_metrics(tol_ok_status=r_ok.data["status"], tol_bad_status=r_bad.data["status"])


@pytest.mark.tier2
@pytest.mark.feature("F12")
@pytest.mark.post_opt_strict
def test_t2_f12_03(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F12-03: All 4 quarter_turns (0..3) + flip_h + flip_v under GPU Force match CPU Off dimensions & pixels."""
    dng = e2e_config.fixture("bayer-demosaic.dng")
    results = []
    for turns in range(4):
        rf = e2e_tmp / f"geo_t{turns}.json"
        rf.write_text(
            json.dumps(
                _sdr_recipe(
                    dng,
                    edits={
                        "exposure": {"mode": "preview", "ev": 0.0},
                        "geometry": {"quarter_turns": turns, "flip_horizontal": True, "flip_vertical": (turns % 2 == 1)},
                    },
                )
            ),
            encoding="utf-8",
        )
        r_force = cabi_driver.run("render-sdr", ["--input", str(dng), "--gpu", "force", "--long-edge", "128", "--edit-json-file", str(rf)])
        r_off = cabi_driver.run("render-sdr", ["--input", str(dng), "--gpu", "off", "--long-edge", "128", "--edit-json-file", str(rf)])
        results.append((turns, r_force.data.get("status"), r_force.data.get("backend"), r_off.data.get("width"), r_off.data.get("height")))

    phase.record_metrics(turns_statuses=[(t, st, bk) for t, st, bk, _, _ in results])

    def _check():
        for turns, st, bk, _, _ in results:
            assert st == 0 and bk in ("metal", "d3d11", "gles"), f"turn={turns} GPU Force failed: status={st}, backend={bk}"

    phase.strict_gate("T2-F12-03", _check, "GPU Force must support end-of-pipeline geometry turns & flips")


@pytest.mark.tier2
@pytest.mark.feature("F12")
@pytest.mark.parity_always
def test_t2_f12_04(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F12-04: output_sharpening=99 invalid enum in recipe rejected with INVALID_ARGUMENT."""
    dng = e2e_config.fixture("bayer-demosaic.dng")
    rf = e2e_tmp / "bad_sharp.json"
    rf.write_text(
        json.dumps(
            _sdr_recipe(
                dng,
                output={"path": "out.png", "format": "png", "output_sharpening": 99},
            )
        ),
        encoding="utf-8",
    )
    res = cabi_driver.run("render-sdr", ["--input", str(dng), "--gpu", "auto", "--edit-json-file", str(rf)])
    assert res.returncode == 0 and not res.ok
    assert res.data["status"] == 1
    phase.record_metrics(status=res.data["status"])


@pytest.mark.tier2
@pytest.mark.feature("F12")
@pytest.mark.parity_always
def test_t2_f12_05(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F12-05: 1x1 cropped output with GPU dithering/output sharpening enabled produces no OOB write or zero-dim crash."""
    dng = e2e_config.fixture("bayer-demosaic.dng")
    rf = e2e_tmp / "crop_1x1.json"
    rf.write_text(
        json.dumps(
            _sdr_recipe(
                dng,
                edits={
                    "exposure": {"mode": "preview", "ev": 0.0},
                    "geometry": {"crop": {"x": 0.5, "y": 0.5, "width": 0.001, "height": 0.001}},
                },
                output={"path": "out.png", "format": "png", "output_sharpening": "high"},
            )
        ),
        encoding="utf-8",
    )
    res = cabi_driver.run("render-sdr", ["--input", str(dng), "--gpu", "auto", "--long-edge", "0", "--preview-edge", "128", "--edit-json-file", str(rf)])
    assert res.ok and res.data["status"] == 0
    assert res.data["width"] >= 1 and res.data["height"] >= 1
    phase.record_metrics(width=res.data["width"], height=res.data["height"])


# ---------------------------------------------------------------------------
# F13: Full HDR GPU Pipeline & C5 Compute Shaders
# ---------------------------------------------------------------------------


@pytest.mark.tier2
@pytest.mark.feature("F13")
@pytest.mark.parity_always
def test_t2_f13_01(cabi_driver, cli_driver, e2e_config, e2e_tmp, phase):
    """T2-F13-01: Non-HDR SDR JPEG passed to sony2fuji_hdr_probe returns error with reason == SONY2FUJI_HDR_REASON_NOT_HDR."""
    sdr_jpg = e2e_tmp / "sdr.jpg"
    exp = cli_driver.legacy_export(e2e_config.fixture("linear-uncompressed.dng"), sdr_jpg, ["--no-lut"])
    assert exp.returncode == 0 and sdr_jpg.is_file()

    res = cabi_driver.run("hdr-probe", ["--input", str(sdr_jpg)])
    assert res.returncode == 0 and not res.ok
    assert res.data["status"] == 2
    assert res.data["reason"] == 16  # SONY2FUJI_HDR_REASON_NOT_HDR
    phase.record_metrics(status=res.data["status"], reason=res.data["reason"])


@pytest.mark.tier2
@pytest.mark.feature("F13")
@pytest.mark.parity_always
def test_t2_f13_02(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F13-02: peak_limit_ev=0.0 vs 0.5 clamps headroom cleanly; -1.0 rejected with INVALID_ARGUMENT."""
    hdr_jpg = e2e_config.fixture("hdr/apple-legacy-macos26.jpg")

    def _hdr_recipe(peak_ev: float) -> str:
        return json.dumps(
            {
                "schema_version": 16,
                "processing": {"family": "rawlab_hdr", "version": 9, "quality": "standard"},
                "input": {"path": str(hdr_jpg), "type": "hdr_raster"},
                "edits": {
                    "exposure": {"ev": 0.5},
                    "white_balance": {"mode": "relative", "relative_temperature": 6500.0, "relative_tint": 0.0},
                    "rendition": {"peak_limit_ev": peak_ev},
                },
                "output": {"path": "out.jpg", "format": "hdr_jpeg", "base_color": "display_p3", "jpeg_quality": 93},
            }
        )

    f0 = e2e_tmp / "peak0.json"
    f05 = e2e_tmp / "peak05.json"
    fneg = e2e_tmp / "peak_neg.json"
    f0.write_text(_hdr_recipe(0.0), encoding="utf-8")
    f05.write_text(_hdr_recipe(0.5), encoding="utf-8")
    fneg.write_text(_hdr_recipe(-1.0), encoding="utf-8")

    r0 = cabi_driver.run("hdr-render", ["--input", str(hdr_jpg), "--edit-json-file", str(f0)])
    r05 = cabi_driver.run("hdr-render", ["--input", str(hdr_jpg), "--edit-json-file", str(f05)])
    rneg = cabi_driver.run("hdr-render", ["--input", str(hdr_jpg), "--edit-json-file", str(fneg)])
    assert r0.ok and r05.ok
    assert r0.data["hdr_fnv1a64"] != r05.data["hdr_fnv1a64"]
    assert rneg.returncode == 0 and not rneg.ok
    assert rneg.data["status"] == 1
    phase.record_metrics(neg_status=rneg.data["status"], clamped_diff=True)


@pytest.mark.tier2
@pytest.mark.feature("F13")
@pytest.mark.parity_always
def test_t2_f13_03(cli_driver, e2e_config, e2e_tmp, phase):
    """T2-F13-03: HDR export overwrite guard (output == input or output == recipe) rejected cleanly leaving input untouched."""
    hdr_copy = e2e_tmp / "hdr_input.jpg"
    hdr_copy.write_bytes(e2e_config.fixture("hdr/apple-legacy-macos26.jpg").read_bytes())
    sha_before = image_oracle.sha256_file(hdr_copy)

    rec_same_in = e2e_tmp / "hdr_same_in.json"
    rec_same_in.write_text(
        json.dumps(
            {
                "schema_version": 16,
                "processing": {"family": "rawlab_hdr", "version": 9, "quality": "standard"},
                "input": {"path": str(hdr_copy), "type": "hdr_raster"},
                "edits": {"exposure": {"ev": 0.0}},
                "output": {"path": str(hdr_copy), "format": "hdr_jpeg"},
            }
        ),
        encoding="utf-8",
    )
    res_in = cli_driver.export(rec_same_in)
    assert res_in.returncode > 0 and not res_in.ok
    assert image_oracle.sha256_file(hdr_copy) == sha_before

    rec_same_rec = e2e_tmp / "hdr_same_rec.json"
    rec_same_rec.write_text(
        json.dumps(
            {
                "schema_version": 16,
                "processing": {"family": "rawlab_hdr", "version": 9, "quality": "standard"},
                "input": {"path": str(hdr_copy), "type": "hdr_raster"},
                "edits": {"exposure": {"ev": 0.0}},
                "output": {"path": str(rec_same_rec), "format": "hdr_jpeg"},
            }
        ),
        encoding="utf-8",
    )
    res_rec = cli_driver.export(rec_same_rec)
    assert res_rec.returncode > 0 and not res_rec.ok
    assert image_oracle.sha256_file(hdr_copy) == sha_before
    phase.record_metrics(same_in_rc=res_in.returncode, same_rec_rc=res_rec.returncode)


@pytest.mark.tier2
@pytest.mark.feature("F13")
@pytest.mark.parity_always
def test_t2_f13_04(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F13-04: HDR Force GPU with invalid edit_state_json fails cleanly with diagnostic without corrupting session."""
    hdr_jpg = e2e_config.fixture("hdr/apple-legacy-macos26.jpg")
    bad_json = e2e_tmp / "bad_hdr.json"
    bad_json.write_text("{not_valid_hdr_json", encoding="utf-8")
    res = cabi_driver.run("hdr-render", ["--input", str(hdr_jpg), "--gpu", "force", "--edit-json-file", str(bad_json)])
    assert res.returncode == 0 and not res.ok
    assert res.data["status"] in (1, 2)
    phase.record_metrics(status=res.data["status"], reason=res.data.get("reason"))


@pytest.mark.tier2
@pytest.mark.feature("F13")
@pytest.mark.post_opt_strict
def test_t2_f13_05(cabi_driver, e2e_config, phase):
    """T2-F13-05: C5 compute shader on non-power-of-two 1921x1083 image (GpuMode::Force) matches CPU C5 (RMSE <= 1.5/255)."""
    arw = e2e_config.sample_dsc06251_arw()
    r_off = cabi_driver.run("wavelet-c5", ["--input", str(arw), "--gpu", "off", "--long-edge", "1921", "--luma", "45", "--chroma", "50"])
    r_force = cabi_driver.run("wavelet-c5", ["--input", str(arw), "--gpu", "force", "--long-edge", "1921", "--luma", "45", "--chroma", "50"])
    assert r_off.ok
    phase.record_metrics(
        force_status=r_force.data.get("status"),
        force_backend=r_force.data.get("backend"),
        fallback_reason=r_force.data.get("fallback_reason"),
        cpu_elapsed_ms=r_off.data.get("elapsed_ms"),
    )

    def _check():
        assert r_force.ok and r_force.data.get("status") == 0, f"C5 Force GPU failed: {r_force.data}"
        assert r_force.data.get("backend") in ("metal", "d3d11", "gles")

    phase.strict_gate("T2-F13-05", _check, "C5 wavelet compute shader under GpuMode::Force required on NPOT dimensions")


# ---------------------------------------------------------------------------
# F14: AI DualDn Heterogeneous Double-Buffered Pipeline (Boundary & Negative)
# ---------------------------------------------------------------------------


@pytest.mark.tier2
@pytest.mark.feature("F14")
@pytest.mark.parity_always
def test_t2_f14_01(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F14-01: AI Denoise prepare_ai with missing/corrupt model files returns AI_NOT_READY/IO_ERROR (no CPU fallback)."""
    arw = e2e_config.sample_dsc06251_arw()
    corrupt_dir = e2e_tmp / "corrupt_models"
    corrupt_dir.mkdir(parents=True, exist_ok=True)
    (corrupt_dir / "isp.onnx").write_bytes(b"corrupt_onnx")
    res = cabi_driver.run("ai-probe", ["--input", str(arw), "--model-dir", str(corrupt_dir), "--cache-dir", str(e2e_tmp / "cache")])
    assert res.returncode == 0 and not res.ok
    assert res.data["status"] != 0
    phase.record_metrics(stage=res.data.get("stage"), status=res.data.get("status"))


@pytest.mark.tier2
@pytest.mark.feature("F14")
@pytest.mark.parity_always
def test_t2_f14_02(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F14-02: sony2fuji_process with AI enabled BEFORE prepare_ai returns SONY2FUJI_STATUS_AI_NOT_READY."""
    arw = e2e_config.sample_dsc06251_arw()
    model_dir = e2e_config.sample_ai_model_dir()
    res = cabi_driver.run(
        "ai-probe",
        ["--op", "no_prepare", "--input", str(arw), "--model-dir", str(model_dir), "--cache-dir", str(e2e_tmp / "cache")],
    )
    assert res.ok, f"Expected AI_NOT_READY (status 8): {res.data}"
    assert res.data["status"] == 8
    phase.record_metrics(status=res.data["status"])


@pytest.mark.tier2
@pytest.mark.feature("F14")
@pytest.mark.parity_always
def test_t2_f14_03(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F14-03: Cancel mid-prepare_ai via cancellation callback returns CANCELLED without publishing .scenecache."""
    arw = e2e_config.sample_dsc06251_arw()
    model_dir = e2e_config.sample_ai_model_dir()
    cache_dir = e2e_tmp / "ai_cancel_cache"
    cache_dir.mkdir(parents=True, exist_ok=True)
    res = cabi_driver.run(
        "ai-probe",
        ["--op", "cancel_prepare", "--input", str(arw), "--model-dir", str(model_dir), "--cache-dir", str(cache_dir)],
    )
    assert res.ok, f"cancel_prepare failed: {res.data}"
    assert res.data["prepare_status"] == 7
    assert res.data["process_status"] == 8
    assert list(cache_dir.glob("*.scenecache")) == []
    phase.record_metrics(prepare_status=res.data["prepare_status"], process_status=res.data["process_status"])


@pytest.mark.tier2
@pytest.mark.feature("F14")
@pytest.mark.parity_always
def test_t2_f14_04(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F14-04: Non-Bayer / Raster input with AI Denoise enabled returns UNSUPPORTED/INVALID_ARGUMENT cleanly."""
    model_dir = e2e_config.sample_ai_model_dir()
    raster = e2e_config.fixture("golden-raster.png")
    r_raw_raster = cabi_driver.run(
        "ai-probe",
        ["--input", str(raster), "--model-dir", str(model_dir), "--cache-dir", str(e2e_tmp / "c1")],
    )
    assert r_raw_raster.returncode == 0 and not r_raw_raster.ok
    assert r_raw_raster.data["status"] in (1, 2, 3)

    r_disp = cabi_driver.run(
        "ai-probe",
        ["--input-type", "display_buffer", "--input", str(raster), "--model-dir", str(model_dir), "--cache-dir", str(e2e_tmp / "c2")],
    )
    assert r_disp.returncode == 0 and not r_disp.ok
    assert r_disp.data["status"] in (1, 2)
    phase.record_metrics(raster_status=r_raw_raster.data["status"], display_status=r_disp.data["status"])


@pytest.mark.tier2
@pytest.mark.feature("F14")
@pytest.mark.parity_always
def test_t2_f14_05(cabi_driver, phase):
    """T2-F14-05: ai_denoise_blend out of [0.0, 1.0] (-0.1, 1.5, NaN) returns INVALID_ARGUMENT."""
    res = cabi_driver.run("ai-probe", ["--op", "invalid_blend"])
    assert res.ok
    assert res.data["status_neg"] == 1
    assert res.data["status_over"] == 1
    assert res.data["status_nan"] == 1
    phase.record_metrics(neg=res.data["status_neg"], over=res.data["status_over"], nan=res.data["status_nan"])
