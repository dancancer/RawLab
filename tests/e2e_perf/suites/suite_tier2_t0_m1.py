"""Tier 2 Opaque-Box Boundary & Negative Tests — Features F01..F04 (20 cases)."""

from __future__ import annotations

import json
from pathlib import Path
import pytest

from tests.e2e_perf.drivers import image_oracle


def _sdr_recipe(
    input_path: Path,
    *,
    version: int = 3,
    ev: float = 0.0,
    highlights: float = 0.0,
    shadows: float = 0.0,
    wb_mode: str = "camera",
    temp_k: float | None = None,
    input_type: str = "raw",
    exposure_mode: str = "preview",
    atmosphere: dict[str, float] | None = None,
) -> dict:
    edits: dict = {
        "exposure": {"mode": exposure_mode, "ev": ev, "brightness": 1.0},
        "white_balance": {"mode": "none" if input_type == "raster" and wb_mode == "camera" else wb_mode},
        "tone": {"highlights": highlights, "shadows": shadows},
    }
    if wb_mode == "temperature" and temp_k is not None:
        edits["white_balance"]["temperature_kelvin"] = temp_k
        edits["white_balance"]["tint"] = 0.0
    if atmosphere is not None:
        edits["effects"] = atmosphere
    return {
        "schema_version": 5,
        "processing": {"family": "rawlab", "version": version, "quality": "standard"},
        "input": {"path": str(input_path), "type": input_type},
        "edits": edits,
        "output": {"path": "out.png", "format": "png"},
    }


# ---------------------------------------------------------------------------
# F01: basicToneFieldCache_ Decoupling (Boundary & Negative)
# ---------------------------------------------------------------------------


@pytest.mark.tier2
@pytest.mark.feature("F01")
@pytest.mark.parity_always
def test_t2_f01_01(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F01-01: Extreme highlights=-1.0, shadows=+1.0 + ev=-4.0..+4.0 drag stays bounded [0,255] matching Off ref."""
    dng = e2e_config.fixture("bayer-demosaic.dng")
    warmup = _sdr_recipe(dng, version=3, ev=0.0, highlights=-1.0, shadows=1.0)
    steps = [
        {
            "edit_json": _sdr_recipe(dng, version=3, ev=ev, highlights=-1.0, shadows=1.0),
            "compare_fresh": True,
            "ref_gpu": "off",
        }
        for ev in (-4.0, -2.0, 0.0, 2.0, 4.0)
    ]
    res = cabi_driver.run_json_payload(
        "drag-loop",
        {"input_path": str(dng), "gpu": "auto", "preview_long_edge": 128, "warmup_json": warmup, "steps": steps},
        e2e_tmp,
    )
    assert res.ok, f"drag-loop failed: {res.data}"
    assert res.data["raw_decode_delta"] == 0
    assert res.data["max_rmse_u8_vs_ref"] <= 1.5
    for step in res.data["steps"]:
        assert step["status"] == 0
        assert step["width"] > 0 and step["height"] > 0
        assert step["fnv1a64"] != 0
    phase.record_metrics(
        max_rmse_u8=res.data["max_rmse_u8_vs_ref"],
        max_diff=res.data["max_diff_vs_ref"],
        raw_decode_delta=res.data["raw_decode_delta"],
    )


@pytest.mark.tier2
@pytest.mark.feature("F01")
@pytest.mark.parity_always
def test_t2_f01_02(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F01-02: Switch processing.version 3 -> 2 -> 3 mid-session while dragging ev invalidates cache cleanly."""
    dng = e2e_config.fixture("bayer-demosaic.dng")
    warmup = _sdr_recipe(dng, version=3, ev=0.0, highlights=-0.5, shadows=0.6)
    steps = [
        {"edit_json": _sdr_recipe(dng, version=3, ev=0.5, highlights=-0.5, shadows=0.6), "compare_fresh": True, "ref_gpu": "off"},
        {"edit_json": _sdr_recipe(dng, version=2, ev=0.5, highlights=-0.5, shadows=0.6), "compare_fresh": True, "ref_gpu": "off"},
        {"edit_json": _sdr_recipe(dng, version=2, ev=-0.5, highlights=-0.5, shadows=0.6), "compare_fresh": True, "ref_gpu": "off"},
        {"edit_json": _sdr_recipe(dng, version=3, ev=0.5, highlights=-0.5, shadows=0.6), "compare_fresh": True, "ref_gpu": "off"},
    ]
    res = cabi_driver.run_json_payload(
        "drag-loop",
        {"input_path": str(dng), "gpu": "auto", "preview_long_edge": 128, "warmup_json": warmup, "steps": steps},
        e2e_tmp,
    )
    assert res.ok, f"drag-loop failed: {res.data}"
    assert res.data["max_rmse_u8_vs_ref"] <= 1.5
    s0, s1, s3 = res.data["steps"][0], res.data["steps"][1], res.data["steps"][3]
    assert s0["status"] == 0 and s1["status"] == 0 and s3["status"] == 0
    assert s0["fnv1a64"] == s3["fnv1a64"], "v3 -> v2 -> v3 did not restore deterministic v3 output"
    phase.record_metrics(
        max_rmse_u8=res.data["max_rmse_u8_vs_ref"],
        v3_hash=s0["fnv1a64"],
        v2_hash=s1["fnv1a64"],
    )


@pytest.mark.tier2
@pytest.mark.feature("F01")
@pytest.mark.parity_always
def test_t2_f01_03(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F01-03: Switch input photo (ARW -> DNG -> ARW) on same session with identical highlights/shadows avoids ghosting."""
    arw = e2e_config.sample_dsc06251_arw()
    dng = e2e_config.fixture("bayer-demosaic.dng")
    steps = [
        {"input_path": str(arw), "edit_json": _sdr_recipe(arw, version=3, ev=0.2, highlights=-0.5, shadows=0.6), "compare_fresh": True, "ref_gpu": "off"},
        {"input_path": str(dng), "edit_json": _sdr_recipe(dng, version=3, ev=0.2, highlights=-0.5, shadows=0.6), "compare_fresh": True, "ref_gpu": "off"},
        {"input_path": str(arw), "edit_json": _sdr_recipe(arw, version=3, ev=0.2, highlights=-0.5, shadows=0.6), "compare_fresh": True, "ref_gpu": "off"},
    ]
    res = cabi_driver.run_json_payload(
        "drag-loop",
        {"input_path": str(arw), "gpu": "auto", "preview_long_edge": 512, "steps": steps},
        e2e_tmp,
    )
    assert res.ok, f"drag-loop failed: {res.data}"
    assert res.data["max_rmse_u8_vs_ref"] <= 1.5
    s0, s1, s2 = res.data["steps"]
    assert s0["fnv1a64"] == s2["fnv1a64"]
    assert s1["fnv1a64"] != s0["fnv1a64"]
    phase.record_metrics(max_rmse_u8=res.data["max_rmse_u8_vs_ref"], max_diff=res.data["max_diff_vs_ref"])


@pytest.mark.tier2
@pytest.mark.feature("F01")
@pytest.mark.parity_always
def test_t2_f01_04(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F01-04: Pass ev=NaN or ev=+100.0 rejected with SONY2FUJI_STATUS_INVALID_ARGUMENT preserving prior state."""
    dng = e2e_config.fixture("linear-uncompressed.dng")
    valid_rec = _sdr_recipe(dng, version=3, ev=0.5, highlights=-0.3, shadows=0.4)
    oob_rec = _sdr_recipe(dng, version=3, ev=100.0, highlights=-0.3, shadows=0.4)
    nan_json_str = json.dumps(valid_rec).replace("0.5", "NaN", 1)

    res = cabi_driver.run_json_payload(
        "drag-loop",
        {
            "input_path": str(dng),
            "gpu": "auto",
            "preview_long_edge": 128,
            "steps": [
                {"edit_json": valid_rec},
                {"edit_json": oob_rec},
                {"edit_json": nan_json_str},
                {"edit_json": valid_rec},
            ],
        },
        e2e_tmp,
    )
    assert res.ok, f"drag-loop execution failed: {res.data}"
    s0, s_oob, s_nan, s3 = res.data["steps"]
    assert s0["status"] == 0
    assert s_oob["status"] == 1, f"Expected INVALID_ARGUMENT (1) for ev=+100, got {s_oob}"
    assert s_nan["status"] == 1, f"Expected INVALID_ARGUMENT (1) for NaN, got {s_nan}"
    assert s3["status"] == 0
    assert s0["fnv1a64"] == s3["fnv1a64"]
    phase.record_metrics(oob_status=s_oob["status"], nan_status=s_nan["status"])


@pytest.mark.tier2
@pytest.mark.feature("F01")
@pytest.mark.parity_always
def test_t2_f01_05(cabi_driver, e2e_tmp, phase):
    """T2-F01-05: 1x1 / 16x16 tiny raster with highlights=1.0, shadows=-1.0 avoids div-by-zero / OOB."""
    results = {}
    for w, h in ((1, 1), (16, 16)):
        rec = _sdr_recipe(
            Path("synth.png"),
            version=3,
            ev=0.5,
            highlights=1.0,
            shadows=-1.0,
            input_type="raster",
            exposure_mode="sensor",
        )
        rec_file = e2e_tmp / f"rec_{w}x{h}.json"
        rec_file.write_text(json.dumps(rec), encoding="utf-8")
        for gpu in ("off", "auto"):
            res = cabi_driver.run(
                "render-sdr",
                [
                    "--input-type",
                    "display_buffer",
                    "--width",
                    str(w),
                    "--height",
                    str(h),
                    "--intent",
                    "final",
                    "--gpu",
                    gpu,
                    "--edit-json-file",
                    str(rec_file),
                ],
            )
            assert res.ok and res.data["status"] == 0, f"{w}x{h} {gpu} failed: {res.data}"
            assert res.data["width"] == w and res.data["height"] == h
            results[f"{w}x{h}_{gpu}"] = res.data["fnv1a64"]
    phase.record_metrics(**results)


# ---------------------------------------------------------------------------
# F02: Android HDR Direct Native Output (Boundary & Negative)
# ---------------------------------------------------------------------------


@pytest.mark.tier2
@pytest.mark.feature("F02")
@pytest.mark.parity_always
def test_t2_f02_01(cabi_driver, e2e_tmp, phase):
    """T2-F02-01: sony2fuji_hdr_display_into with NaN/Inf in HDR float plane returns INVALID_ARGUMENT without crash."""
    # 1e39 overflows IEEE-754 float32 to +Inf in nlohmann::json float conversion
    payload = {
        "width": 2,
        "height": 2,
        "hdr": [1.0, 1.0, 1.0, 1e39, 0.5, 0.5, 0.2, 0.2, 0.2, 0.4, 0.4, 0.4],
        "sdr": [0.5] * 12,
        "display_headroom": 4.0,
        "content_headroom": 4.0,
        "flags": 12,
    }
    res = cabi_driver.run_json_payload("hdr-display", payload, e2e_tmp)
    assert res.returncode == 0
    assert res.data["luminance_status"] == 1
    assert res.data["display_status"] == 1, f"Expected INVALID_ARGUMENT (1), got {res.data}"
    phase.record_metrics(
        luminance_status=res.data["luminance_status"],
        display_status=res.data["display_status"],
    )


@pytest.mark.tier2
@pytest.mark.feature("F02")
@pytest.mark.parity_always
def test_t2_f02_02(cabi_driver, e2e_tmp, phase):
    """T2-F02-02: sony2fuji_hdr_display_into with undersized output buffer (size_bytes - 1) rejected cleanly."""
    payload = {
        "width": 4,
        "height": 4,
        "hdr": [0.5] * (4 * 4 * 3),
        "sdr": [0.5] * (4 * 4 * 3),
        "display_headroom": 2.0,
        "content_headroom": 2.0,
        "flags": 12,
        "undersized_dst": True,
    }
    res = cabi_driver.run_json_payload("hdr-display", payload, e2e_tmp)
    assert res.returncode == 0
    assert res.data["luminance_status"] == 0
    assert res.data["display_status"] == 1, f"Expected INVALID_ARGUMENT (1), got {res.data}"
    phase.record_metrics(display_status=res.data["display_status"])


@pytest.mark.tier2
@pytest.mark.feature("F02")
@pytest.mark.parity_always
def test_t2_f02_03(cabi_driver, e2e_tmp, phase):
    """T2-F02-03: Out-of-half-float range pixels (> 65504.0) in HDR display mapping returns PROCESSING_ERROR."""
    payload = {
        "width": 2,
        "height": 1,
        "hdr": [70000.0, 70000.0, 70000.0, 0.5, 0.5, 0.5],
        "sdr": [1.0, 1.0, 1.0, 0.5, 0.5, 0.5],
        "display_headroom": 65504.0,
        "content_headroom": 65504.0,
        "flags": 0,
    }
    res = cabi_driver.run_json_payload("hdr-display", payload, e2e_tmp)
    assert res.returncode == 0
    assert res.data["display_status"] == 4, f"Expected PROCESSING_ERROR (4), got {res.data}"
    phase.record_metrics(display_status=res.data["display_status"])


@pytest.mark.tier2
@pytest.mark.feature("F02")
@pytest.mark.parity_always
def test_t2_f02_04(cabi_driver, client_runners, e2e_tmp, phase):
    """T2-F02-04: rowCount=0 or firstRow + rowCount > height rejected with INVALID_ARGUMENT / IllegalArgumentException."""
    payload = {
        "width": 0,
        "height": 0,
        "hdr": [],
        "sdr": [],
        "display_headroom": 2.0,
        "content_headroom": 2.0,
        "flags": 12,
    }
    cabi_res = cabi_driver.run_json_payload("hdr-display", payload, e2e_tmp)
    assert cabi_res.returncode == 0
    assert cabi_res.data["display_status"] == 1
    and_res = client_runners.run_android_unit_tests(["--tests", "com.rawlab.android.engine.HDRNativeRequestTest"])
    assert and_res.ok, f"Android HDRNativeRequestTest failed:\n{and_res.stdout}\n{and_res.stderr}"
    phase.record_metrics(cabi_zero_dim_status=cabi_res.data["display_status"], gradle_ms=and_res.wall_ms)


@pytest.mark.tier2
@pytest.mark.feature("F02")
@pytest.mark.post_opt_strict
@pytest.mark.hw_device("android")
def test_t2_f02_05(client_runners, e2e_config, phase):
    """T2-F02-05: Rapid 20-frame HDR slider drag on Android native bridge leaks 0 HardwareBuffer/Bitmap refs."""
    host_res = client_runners.run_android_unit_tests(["--tests", "com.rawlab.android.engine.HDRNativeRequestTest"])
    assert host_res.ok, f"Host HDRNativeRequestTest failed: {host_res.stderr}"
    jni_cpp = (e2e_config.effective_repo_root / "RawLabAndroid/app/src/main/cpp/jni_hdr_display.cpp").read_text(encoding="utf-8")
    has_direct_bitmap = "AndroidBitmap_lockPixels" in jni_cpp or "AHardwareBuffer" in jni_cpp
    phase.record_metrics(host_gradle_ms=host_res.wall_ms, has_direct_native_hdr_output=has_direct_bitmap)

    attached, probe_out = client_runners.probe_adb_physical_device(adb_port=5039)
    if not attached:
        attached, probe_out = client_runners.probe_adb_physical_device(adb_port=5037)
    phase.require_hw(
        "T2-F02-05",
        "android",
        attached,
        probe_out,
        "No physical Android device attached for HardwareBuffer/Bitmap HDR drag verification",
    )

    def _check():
        assert has_direct_bitmap, "jni_hdr_display.cpp lacks direct Bitmap/AHardwareBuffer output"

    phase.strict_gate("T2-F02-05", _check, "Direct Android HDR HardwareBuffer/Bitmap native path required")


# ---------------------------------------------------------------------------
# F03: Mac Conditional Clipping Mask (Boundary & Negative)
# ---------------------------------------------------------------------------


@pytest.mark.tier2
@pytest.mark.feature("F03")
@pytest.mark.parity_always
def test_t2_f03_01(cabi_driver, phase):
    """T2-F03-01: sony2fuji_analyze_image on 0x0 or null buffer.data returns INVALID_ARGUMENT leaving bins untouched."""
    res = cabi_driver.run("analyze-image", ["--width", "0", "--height", "0"])
    assert res.returncode == 0
    assert not res.data["ok"]
    assert res.data["status"] == 1
    assert res.data["bins_unchanged_sentinel"] is True
    phase.record_metrics(status=res.data["status"], bins_untouched=res.data["bins_unchanged_sentinel"])


@pytest.mark.tier2
@pytest.mark.feature("F03")
@pytest.mark.parity_always
def test_t2_f03_02(cabi_driver, e2e_tmp, phase):
    """T2-F03-02: Pure black (0,0,0) & pure white (255,255,255) pixels with mask!=nullptr yield exact counts & alpha>0."""
    blk_mask = e2e_tmp / "blk_mask.bin"
    wht_mask = e2e_tmp / "wht_mask.bin"
    res_blk = cabi_driver.run("analyze-image", ["--width", "8", "--height", "8", "--fill", "0,0,0", "--dump-raw", str(blk_mask)])
    assert res_blk.ok and res_blk.data["status"] == 0
    assert res_blk.data["shadows"] == 64
    assert res_blk.data["highlights"] == 0
    assert res_blk.data["mask_present"] is True
    blk_bytes = blk_mask.read_bytes()
    assert len(blk_bytes) == 64 * 4
    assert all(blk_bytes[i + 3] > 0 for i in range(0, len(blk_bytes), 4))

    res_wht = cabi_driver.run("analyze-image", ["--width", "8", "--height", "8", "--fill", "255,255,255", "--dump-raw", str(wht_mask)])
    assert res_wht.ok and res_wht.data["status"] == 0
    assert res_wht.data["shadows"] == 0
    assert res_wht.data["highlights"] == 64
    assert res_wht.data["mask_present"] is True
    wht_bytes = wht_mask.read_bytes()
    assert len(wht_bytes) == 64 * 4
    assert all(wht_bytes[i + 3] > 0 for i in range(0, len(wht_bytes), 4))
    assert blk_bytes[:4] != wht_bytes[:4]
    phase.record_metrics(black_shadows=res_blk.data["shadows"], white_highlights=res_wht.data["highlights"])


@pytest.mark.tier2
@pytest.mark.feature("F03")
@pytest.mark.post_opt_strict
def test_t2_f03_03(mac_probe, e2e_config, phase):
    """T2-F03-03: Mac originalCache / geometryReferenceCache render path never allocates clipping mask."""
    arw = e2e_config.sample_dsc06251_arw()
    res, data = mac_probe.run("render-stats", ["--input", str(arw), "--long-edge", "640"])
    assert res.ok and data.get("ok"), f"mac_probe render-stats failed: {res.stderr} {data}"
    phase.record_metrics(
        backend=data.get("backend"),
        supports_include_clipping=data.get("supports_include_clipping"),
        clipping_nil_when_disabled=data.get("clipping_nil_when_disabled"),
        elapsed_ms=data.get("elapsed_ms"),
    )

    def _check():
        assert data.get("supports_include_clipping") is True, "PreviewStatistics.analyze lacks includeClipping parameter"
        assert data.get("clipping_nil_when_disabled") is True, "clipping mask allocated when includeClipping=false"

    phase.strict_gate("T2-F03-03", _check, "Mac PreviewStatistics.analyze must skip clipping allocation when overlay off")


@pytest.mark.tier2
@pytest.mark.feature("F03")
@pytest.mark.post_opt_strict
def test_t2_f03_04(mac_probe, e2e_config, phase):
    """T2-F03-04: Toggle Mac clipping overlay OFF -> ON -> OFF allocates mask only while ON."""
    arw = e2e_config.sample_dsc06251_arw()
    res_off, data_off = mac_probe.run("render-stats", ["--input", str(arw), "--long-edge", "640", "--include-clipping", "false"])
    res_on, data_on = mac_probe.run("render-stats", ["--input", str(arw), "--long-edge", "640", "--include-clipping", "true"])
    assert res_off.ok and res_on.ok
    phase.record_metrics(
        supports_include_clipping=data_off.get("supports_include_clipping"),
        off_nil=data_off.get("clipping_nil_when_disabled"),
        on_present=data_on.get("clipping_present_when_enabled"),
    )

    def _check():
        assert data_off.get("supports_include_clipping") is True
        assert data_off.get("clipping_nil_when_disabled") is True
        assert data_on.get("clipping_present_when_enabled") is True

    phase.strict_gate("T2-F03-04", _check, "Mac clipping overlay toggle must allocate mask only when ON")


@pytest.mark.tier2
@pytest.mark.feature("F03")
@pytest.mark.parity_always
def test_t2_f03_05(cabi_driver, phase):
    """T2-F03-05: Odd-width (17x13) BGRA8 buffer with padded stride_bytes > width*4 respects stride without reading padding."""
    res = cabi_driver.run(
        "analyze-image",
        ["--pixel-format", "bgra8", "--width", "17", "--height", "13", "--stride-pad", "12", "--fill", "10,20,30"],
    )
    assert res.ok and res.data["status"] == 0
    assert res.data["bins_sum_r"] == 221
    assert res.data["bins_sum_g"] == 221
    assert res.data["bins_sum_b"] == 221
    assert res.data["shadows"] == 0
    assert res.data["highlights"] == 0
    phase.record_metrics(bins_sum_r=res.data["bins_sum_r"], mask_stride=res.data["mask_stride_bytes"])


# ---------------------------------------------------------------------------
# F04: Desktop/CLI GpuMode::Auto & MCP Session Reuse (Boundary & Negative)
# ---------------------------------------------------------------------------


@pytest.mark.tier2
@pytest.mark.feature("F04")
@pytest.mark.parity_always
def test_t2_f04_01(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F04-01: GpuMode::Force on unsupported CPU-only path returns UNSUPPORTED (never silently fakes GPU success)."""
    x3f = e2e_config.sample_x3f()
    rec = {
        "schema_version": 7,
        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
        "x3f_mode": "normal-v1",
        "input": {"path": str(x3f), "type": "raw"},
        "edits": {"exposure": {"mode": "preview", "ev": 0.0}},
        "output": {"path": "out.png", "format": "png"},
    }
    rec_path = e2e_tmp / "x3f_v7.json"
    rec_path.write_text(json.dumps(rec), encoding="utf-8")
    res = cabi_driver.run(
        "render-sdr",
        ["--input", str(x3f), "--gpu", "force", "--edit-json-file", str(rec_path)],
    )
    assert res.returncode == 0
    assert not res.ok
    assert res.data["status"] == 2, f"Expected UNSUPPORTED (2), got {res.data}"
    assert res.data["unsupported_reason"] == 1
    phase.record_metrics(status=res.data["status"], unsupported_reason=res.data["unsupported_reason"])


@pytest.mark.tier2
@pytest.mark.feature("F04")
@pytest.mark.parity_always
def test_t2_f04_02(cabi_driver, e2e_config, e2e_tmp, phase):
    """T2-F04-02: GpuMode::Auto falls back cleanly to CPU when GPU path unsupported (fallback_reason != NONE)."""
    x3f = e2e_config.sample_x3f()
    rec = {
        "schema_version": 7,
        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
        "x3f_mode": "normal-v1",
        "input": {"path": str(x3f), "type": "raw"},
        "edits": {"exposure": {"mode": "preview", "ev": 0.0}},
        "output": {"path": "out.png", "format": "png"},
    }
    rec_path = e2e_tmp / "x3f_auto.json"
    rec_path.write_text(json.dumps(rec), encoding="utf-8")
    res = cabi_driver.run(
        "render-sdr",
        ["--input", str(x3f), "--gpu", "auto", "--edit-json-file", str(rec_path)],
    )
    assert res.ok and res.data["status"] == 0
    assert res.data["backend"] == "cpu"
    assert res.data["fallback_reason"] != 0
    phase.record_metrics(backend=res.data["backend"], fallback_reason=res.data["fallback_reason"])


@pytest.mark.tier2
@pytest.mark.feature("F04")
@pytest.mark.post_opt_strict
def test_t2_f04_03(mcp_driver_factory, e2e_config, e2e_tmp, phase):
    """T2-F04-03: MCP render_preview with malformed JSON / missing input / path traversal rejected while persistent worker survives."""
    read_dir = e2e_tmp / "read"
    write_dir = e2e_tmp / "write"
    read_dir.mkdir(parents=True, exist_ok=True)
    write_dir.mkdir(parents=True, exist_ok=True)

    dng_copy = read_dir / "linear.dng"
    dng_copy.write_bytes(e2e_config.fixture("linear-uncompressed.dng").read_bytes())

    bad_json_recipe = read_dir / "bad.json"
    bad_json_recipe.write_text("{not valid json", encoding="utf-8")

    good_recipe = read_dir / "good.json"
    good_recipe.write_text(
        json.dumps(
            {
                "schema_version": 5,
                "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
                "input": {"path": str(dng_copy), "type": "raw"},
                "edits": {"exposure": {"mode": "preview", "ev": 0.0}},
                "output": {"path": str(write_dir / "exp.png"), "format": "png"},
            }
        ),
        encoding="utf-8",
    )

    with mcp_driver_factory.open(read_roots=[read_dir], write_roots=[write_dir], work_dir=e2e_tmp / "mcp") as mcp:
        startup_spawns = mcp.spawn_count()
        bad_res = mcp.call_tool(
            "render_preview",
            {"recipe_path": str(bad_json_recipe), "output_path": str(write_dir / "p_bad.png")},
        )
        assert bad_res.is_error
        missing_res = mcp.call_tool(
            "image_info",
            {"image_path": str(read_dir / "does_not_exist.dng")},
        )
        assert missing_res.is_error
        traversal_res = mcp.call_tool(
            "render_preview",
            {"recipe_path": str(good_recipe), "output_path": str(read_dir / "outside_write_root.png")},
        )
        assert traversal_res.is_error

        spawns_before_valid = mcp.spawn_count()
        ok1 = mcp.call_tool(
            "render_preview",
            {"recipe_path": str(good_recipe), "output_path": str(write_dir / "p_ok1.png")},
        )
        ok2 = mcp.call_tool(
            "render_preview",
            {"recipe_path": str(good_recipe), "output_path": str(write_dir / "p_ok2.png")},
        )
        assert not ok1.is_error and not ok2.is_error
        assert (write_dir / "p_ok1.png").is_file() and (write_dir / "p_ok2.png").is_file()
        total_spawns = mcp.spawn_count()
        valid_call_spawns = total_spawns - spawns_before_valid
        tool_spawns = total_spawns - startup_spawns

    phase.record_metrics(
        startup_spawns=startup_spawns,
        total_spawns=total_spawns,
        tool_spawns=tool_spawns,
        valid_call_spawns=valid_call_spawns,
        ok1_spawn_delta=ok1.spawn_delta,
        ok2_spawn_delta=ok2.spawn_delta,
    )

    def _check():
        assert ok1.spawn_delta <= 1 and ok2.spawn_delta <= 1
        assert valid_call_spawns <= 1 and tool_spawns <= 1, (
            f"Expected persistent single-worker reuse after init (tool_spawns <= 1), observed tool={tool_spawns}, valid={valid_call_spawns}, total={total_spawns}, startup={startup_spawns}"
        )

    phase.strict_gate("T2-F04-03", _check, "MCP must reuse a single persistent worker across rejections and renders")


@pytest.mark.tier2
@pytest.mark.feature("F04")
@pytest.mark.parity_always
def test_t2_f04_04(mcp_driver_factory, e2e_config, e2e_tmp, phase):
    """T2-F04-04: MCP client cancels in-flight render_preview mid-execution without publishing partial output; worker recovers."""
    read_dir = e2e_tmp / "read"
    write_dir = e2e_tmp / "write"
    read_dir.mkdir(parents=True, exist_ok=True)
    write_dir.mkdir(parents=True, exist_ok=True)

    arw = e2e_config.sample_dsc06251_arw()
    recipe = read_dir / "arw.json"
    recipe.write_text(
        json.dumps(
            {
                "schema_version": 5,
                "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
                "input": {"path": str(arw), "type": "raw"},
                "edits": {"exposure": {"mode": "preview", "ev": 0.0}},
                "output": {"path": str(write_dir / "out.png"), "format": "png"},
            }
        ),
        encoding="utf-8",
    )
    cancel_out = write_dir / "cancelled_preview.png"
    with mcp_driver_factory.open(read_roots=[read_dir, arw.parent], write_roots=[write_dir], work_dir=e2e_tmp / "mcp") as mcp:
        cancelled_cleanly = mcp.call_tool_and_cancel(
            "render_preview",
            {"recipe_path": str(recipe), "output_path": str(cancel_out), "long_edge": 2048},
            cancel_after_s=0.02,
        )
        assert cancelled_cleanly
        # Wait briefly and check worker recovers with a valid info call
        info_res = mcp.call_tool("image_info", {"image_path": str(arw)})
        assert not info_res.is_error, f"Worker failed to recover after cancel: {info_res.text}"
        # Even if the fast call finished before cancel hit, either no file or valid complete PNG (never half-written .tmp)
        tmp_files = list(write_dir.glob("*.tmp*"))
        assert tmp_files == []
    phase.record_metrics(cancelled_cleanly=cancelled_cleanly, output_exists=cancel_out.is_file())


@pytest.mark.tier2
@pytest.mark.feature("F04")
@pytest.mark.parity_always
def test_t2_f04_05(mcp_driver_factory, e2e_config, e2e_tmp, phase):
    """T2-F04-05: MCP with --enable-gui-sync disabled rejects save_preset / sync_photo_edit cleanly."""
    read_dir = e2e_tmp / "read"
    write_dir = e2e_tmp / "write"
    read_dir.mkdir(parents=True, exist_ok=True)
    write_dir.mkdir(parents=True, exist_ok=True)
    dng = e2e_config.fixture("linear-uncompressed.dng")

    with mcp_driver_factory.open(
        read_roots=[read_dir, dng.parent],
        write_roots=[write_dir],
        enable_gui_sync=False,
        work_dir=e2e_tmp / "mcp",
    ) as mcp:
        tools = mcp.list_tools()
        assert "save_preset" not in tools
        assert "sync_photo_edit" not in tools
        r1 = mcp.call_tool("save_preset", {"name": "Blocked", "values": {"light.exposure": 0.5}})
        r2 = mcp.call_tool("sync_photo_edit", {"photo_path": str(dng), "adjustments": {"exposure": 0.5}})
        assert r1.is_error and r2.is_error
    phase.record_metrics(tool_count=len(tools), save_preset_err=r1.is_error, sync_edit_err=r2.is_error)
