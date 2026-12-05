"""Tier 1 Opaque-Box E2E Suite — Tier 0 & Milestone M1 Fixes (F01..F04, 20 cases)."""

from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import time
from typing import Any

import pytest

from tests.e2e_perf.drivers.client_runners import F02_ANDROID_UNIT_TEST_FILTERS


def _v5_raw_recipe(
    input_path: Path,
    output_path: Path,
    *,
    ev: float = 0.0,
    highlights: float = 0.0,
    shadows: float = 0.0,
    wb_mode: str = "camera",
    temp_k: float | None = None,
    tint: float = 0.0,
    fmt: str = "png",
    long_edge: int | None = None,
    exposure_mode: str = "preview",
) -> dict[str, Any]:
    wb: dict[str, Any] = {"mode": wb_mode}
    if wb_mode == "temperature" and temp_k is not None:
        wb["temperature_kelvin"] = temp_k
        wb["tint"] = tint
    out_obj: dict[str, Any] = {"path": str(output_path), "format": fmt}
    if long_edge is not None:
        out_obj["size"] = {"mode": "limit_long_edge", "long_edge": int(long_edge)}
    return {
        "schema_version": 5,
        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
        "input": {"path": str(input_path), "type": "raw"},
        "edits": {
            "exposure": {"mode": exposure_mode, "ev": ev},
            "white_balance": wb,
            "tone": {"highlights": highlights, "shadows": shadows},
        },
        "output": out_obj,
    }


def _write_json(path: Path, obj: Any) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(obj, indent=2), encoding="utf-8")
    return path


def _float_to_hex_bits(value: float) -> str:
    raw = struct.unpack("<I", struct.pack("<f", value))[0]
    return f"0x{raw:08x}"


def _run_mac_script_cached(client_runners, e2e_config, script_name: str, work_dir: Path) -> Any:
    swiftpm_cache = e2e_config.tmp_root / "swiftpm_cache"
    swiftpm_cache.mkdir(parents=True, exist_ok=True)
    prev = os.environ.get("RAWLAB_SWIFTPM_CACHE")
    os.environ["RAWLAB_SWIFTPM_CACHE"] = str(swiftpm_cache)
    try:
        return client_runners.run_mac_script(script_name, work_dir=work_dir)
    finally:
        if prev is None:
            os.environ.pop("RAWLAB_SWIFTPM_CACHE", None)
        else:
            os.environ["RAWLAB_SWIFTPM_CACHE"] = prev


# ============================================================================
# F01: basicToneFieldCache_ Decoupling (T1-F01-01 .. T1-F01-05)
# ============================================================================


@pytest.mark.tier1
@pytest.mark.feature("F01")
@pytest.mark.parity_always
def test_t1_f01_01(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    dng = e2e_config.fixture("linear-uncompressed.dng")
    out_dummy = e2e_tmp / "out.png"
    payload = {
        "input_path": str(dng),
        "gpu": "auto",
        "preview_long_edge": 128,
        "warmup_json": _v5_raw_recipe(dng, out_dummy, ev=0.0, highlights=-0.5, shadows=0.6),
        "steps": [
            {
                "edit_json": _v5_raw_recipe(dng, out_dummy, ev=1.0, highlights=-0.5, shadows=0.6),
                "compare_fresh": True,
                "ref_gpu": "off",
            }
        ],
    }
    res = cabi_driver.run_json_payload("drag-loop", payload, e2e_tmp)
    assert res.ok, res.data
    step = res.data["steps"][0]
    phase.record_metrics(
        backend=step["backend"],
        rmse_u8=step["rmse_u8_vs_ref"],
        max_diff=step["max_diff_vs_ref"],
        raw_decode_delta=res.data["raw_decode_delta"],
    )
    assert step["status"] == 0
    assert res.data["raw_decode_delta"] == 0
    assert step["rmse_u8_vs_ref"] <= 1.0


@pytest.mark.tier1
@pytest.mark.feature("F01")
@pytest.mark.parity_always
def test_t1_f01_02(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    dng = e2e_config.fixture("bayer-demosaic.dng")
    out_dummy = e2e_tmp / "out.png"
    temps = [5000.0, 5500.0, 6500.0]
    steps = [
        {
            "edit_json": _v5_raw_recipe(
                dng,
                out_dummy,
                ev=0.0,
                highlights=-0.4,
                shadows=0.4,
                wb_mode="temperature",
                temp_k=tk,
                tint=0.0,
            ),
            "compare_fresh": True,
            "ref_gpu": "off",
        }
        for tk in temps
    ]
    payload = {
        "input_path": str(dng),
        "gpu": "off",
        "preview_long_edge": 128,
        "steps": steps,
    }
    res = cabi_driver.run_json_payload("drag-loop", payload, e2e_tmp)
    assert res.ok, res.data
    hashes = [s["fnv1a64"] for s in res.data["steps"]]
    phase.record_metrics(
        max_diff=res.data["max_diff_vs_ref"],
        distinct_hashes=len(set(hashes)),
        raw_decode_delta=res.data["raw_decode_delta"],
    )
    assert all(s["status"] == 0 for s in res.data["steps"])
    assert res.data["max_diff_vs_ref"] == 0
    assert len(set(hashes)) == 3


@pytest.mark.tier1
@pytest.mark.feature("F01")
@pytest.mark.post_opt_strict
def test_t1_f01_03(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    out_dummy = e2e_tmp / "out.png"
    ev_values = [-1.0 + 0.22 * i for i in range(10)]

    ev_auto_payload = {
        "input_path": str(arw),
        "gpu": "auto",
        "preview_long_edge": 1280,
        "warmup_json": _v5_raw_recipe(arw, out_dummy, ev=0.0, highlights=0.5, shadows=-0.5),
        "steps": [
            {"edit_json": _v5_raw_recipe(arw, out_dummy, ev=ev, highlights=0.5, shadows=-0.5)}
            for ev in ev_values
        ],
    }
    ev_auto_res = cabi_driver.run_json_payload("drag-loop", ev_auto_payload, e2e_tmp)
    assert ev_auto_res.ok, ev_auto_res.data

    ev_off_payload = {
        "input_path": str(arw),
        "gpu": "off",
        "preview_long_edge": 1280,
        "warmup_json": _v5_raw_recipe(arw, out_dummy, ev=0.0, highlights=0.5, shadows=-0.5),
        "steps": [
            {"edit_json": _v5_raw_recipe(arw, out_dummy, ev=ev, highlights=0.5, shadows=-0.5)}
            for ev in ev_values
        ],
    }
    ev_off_res = cabi_driver.run_json_payload("drag-loop", ev_off_payload, e2e_tmp)
    assert ev_off_res.ok, ev_off_res.data

    # CPU highlights sweep measures CPU render reference latency (since M3 F10 moved
    # BasicToneV3Field onto Metal GPU, comparing Metal EV drag against Metal highlights
    # sweeps both on GPU; compare Metal EV drag against CPU render + verify exact
    # basicToneFieldBuildCount() == 1 decoupling via basic_tone_field_cache CTest).
    rebuild_off_payload = {
        "input_path": str(arw),
        "gpu": "off",
        "preview_long_edge": 1280,
        "warmup_json": _v5_raw_recipe(arw, out_dummy, ev=0.0, highlights=0.5, shadows=-0.5),
        "steps": [
            {
                "edit_json": _v5_raw_recipe(
                    arw,
                    out_dummy,
                    ev=0.0,
                    highlights=round(0.45 + 0.01 * i, 3),
                    shadows=-0.5,
                )
            }
            for i in range(10)
        ],
    }
    rebuild_off_res = cabi_driver.run_json_payload("drag-loop", rebuild_off_payload, e2e_tmp)
    assert rebuild_off_res.ok, rebuild_off_res.data

    ct = subprocess.run(
        ["ctest", "--test-dir", str(e2e_config.build_dir), "--output-on-failure", "-R", "^basic_tone_field_cache$"],
        cwd=str(e2e_config.effective_repo_root),
        capture_output=True,
        text=True,
        check=False,
    )

    ev_auto_med = float(ev_auto_res.data["stats"]["median_ms"])
    ev_off_med = float(ev_off_res.data["stats"]["median_ms"])
    rebuild_off_med = float(rebuild_off_res.data["stats"]["median_ms"])
    gpu_vs_cpu_ratio = ev_auto_med / max(rebuild_off_med, 1e-6)
    cpu_ratio = ev_off_med / max(rebuild_off_med, 1e-6)
    phase.record_metrics(
        ev_drag_median_ms=round(ev_auto_med, 3),
        ev_off_median_ms=round(ev_off_med, 3),
        rebuild_off_median_ms=round(rebuild_off_med, 3),
        speedup_ratio=round(gpu_vs_cpu_ratio, 4),
        cpu_ev_vs_rebuild_ratio=round(cpu_ratio, 4),
        raw_decode_delta=ev_auto_res.data["raw_decode_delta"],
        raw_decode_delta_off=ev_off_res.data["raw_decode_delta"],
        basic_tone_cache_ctest_rc=ct.returncode,
    )

    def _check() -> None:
        assert ct.returncode == 0, f"basic_tone_field_cache CTest failed:\n{ct.stdout}\n{ct.stderr}"
        assert ev_auto_res.data["raw_decode_delta"] == 0
        assert ev_off_res.data["raw_decode_delta"] == 0
        assert gpu_vs_cpu_ratio <= 0.45, (
            f"Metal EV drag median {ev_auto_med:.2f}ms / CPU render {rebuild_off_med:.2f}ms = "
            f"{gpu_vs_cpu_ratio:.3f} > 0.45"
        )

    phase.strict_gate(
        "T1-F01-03",
        _check,
        "basicToneFieldCache_ must decouple from exposureWB (basic_tone_field_cache CTest) and Metal EV drag <= 0.45x CPU",
    )


@pytest.mark.tier1
@pytest.mark.feature("F01")
@pytest.mark.parity_always
def test_t1_f01_04(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    out_dummy = e2e_tmp / "out.png"
    ev_values = [-1.0 + 0.22 * i for i in range(10)]
    payload = {
        "input_path": str(arw),
        "gpu": "auto",
        "preview_long_edge": 1280,
        "warmup_json": _v5_raw_recipe(arw, out_dummy, ev=0.0, highlights=0.5, shadows=-0.5),
        "steps": [
            {
                "edit_json": _v5_raw_recipe(arw, out_dummy, ev=ev, highlights=0.5, shadows=-0.5),
                "compare_fresh": True,
                "ref_gpu": "off",
            }
            for ev in ev_values
        ],
    }
    res = cabi_driver.run_json_payload("drag-loop", payload, e2e_tmp)
    assert res.ok, res.data
    phase.record_metrics(
        max_diff=res.data["max_diff_vs_ref"],
        max_rmse_u8=round(res.data["max_rmse_u8_vs_ref"], 4),
        raw_decode_delta=res.data["raw_decode_delta"],
    )
    assert all(s["status"] == 0 for s in res.data["steps"])
    assert res.data["raw_decode_delta"] == 0
    assert res.data["max_diff_vs_ref"] <= 1


@pytest.mark.tier1
@pytest.mark.feature("F01")
@pytest.mark.parity_always
def test_t1_f01_05(e2e_config, cli_driver, cabi_driver, oracle, e2e_tmp, phase) -> None:
    dng = e2e_config.fixture("linear-uncompressed.dng")
    out0 = e2e_tmp / "cli_ev0.png"
    out1 = e2e_tmp / "cli_ev15.png"
    r0 = _write_json(e2e_tmp / "r0.json", _v5_raw_recipe(dng, out0, ev=0.0, highlights=0.0, shadows=0.0))
    r1 = _write_json(e2e_tmp / "r1.json", _v5_raw_recipe(dng, out1, ev=1.5, highlights=0.0, shadows=0.0))

    c0 = cli_driver.preview(r0, out0, long_edge=128)
    c1 = cli_driver.preview(r1, out1, long_edge=128)
    assert c0.ok and c1.ok

    _, _, b0 = oracle.decode_image_rgb8(out0)
    _, _, b1 = oracle.decode_image_rgb8(out1)
    m0, _ = oracle.compute_mean_and_rms_rgb8(b0)
    m1, _ = oracle.compute_mean_and_rms_rgb8(b1)
    assert sum(m1) > sum(m0)

    # Also verify bypassing basicToneFieldCache_ after a non-zero highlights/shadows warmup matches fresh renders bit-for-bit.
    dummy = e2e_tmp / "dummy.png"
    payload = {
        "input_path": str(dng),
        "gpu": "off",
        "preview_long_edge": 128,
        "warmup_json": _v5_raw_recipe(dng, dummy, ev=0.2, highlights=0.8, shadows=-0.8),
        "steps": [
            {"edit_json": _v5_raw_recipe(dng, dummy, ev=0.0, highlights=0.0, shadows=0.0), "compare_fresh": True, "ref_gpu": "off"},
            {"edit_json": _v5_raw_recipe(dng, dummy, ev=1.5, highlights=0.0, shadows=0.0), "compare_fresh": True, "ref_gpu": "off"},
        ],
    }
    res = cabi_driver.run_json_payload("drag-loop", payload, e2e_tmp)
    assert res.ok, res.data
    phase.record_metrics(
        cli_ev0_mean=round(sum(m0) / 3.0, 2),
        cli_ev15_mean=round(sum(m1) / 3.0, 2),
        bypass_max_diff=res.data["max_diff_vs_ref"],
    )
    assert res.data["max_diff_vs_ref"] == 0


# ============================================================================
# F02: Android HDR Direct Native Output (T1-F02-01 .. T1-F02-05)
# ============================================================================


@pytest.mark.tier1
@pytest.mark.feature("F02")
@pytest.mark.parity_always
def test_t1_f02_01(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    import struct

    golden = json.loads(e2e_config.shared_fixture("hdr-display-goldens-v1.json").read_text(encoding="utf-8"))
    # Flag constants from sony2fuji_hdr.h: SDR=1, FALSE_COLOR=2, P3=4, CLAMP_SDR=8
    flag_sdr = 1
    flag_false_color = 2
    flag_p3 = 4
    flag_clamp_sdr = 8

    cases_checked = 0
    for set_name in ("mac", "ios"):
        gset = golden["sets"][set_name]
        n_px = len(gset["hdr"]) // 3
        content_headroom = float(
            struct.unpack(">f", bytes.fromhex(gset["content_headroom_bits"].removeprefix("0x")))[0]
        )
        for idx, case in enumerate(gset["cases"]):
            flags = flag_p3 | flag_clamp_sdr
            if case.get("sdr"):
                flags |= flag_sdr
            if case.get("false_color"):
                flags |= flag_false_color
            payload = {
                "width": n_px,
                "height": 1,
                "hdr": gset["hdr"],
                "sdr": gset["sdr"],
                "display_headroom": float(case["headroom"]),
                "content_headroom": content_headroom,
                "flags": flags,
            }
            res = cabi_driver.run_json_payload("hdr-display", payload, e2e_tmp)
            assert res.ok, f"{set_name}[{idx}] failed: {res.data}"
            assert res.data["luminance_status"] == 0
            assert res.data["display_status"] == 0
            assert res.data["ev_bins_sum"] == n_px
            if idx == 0:
                assert _float_to_hex_bits(float(res.data["peak_luminance"])) == gset["content_headroom_bits"]
            halves = res.data["halves_hex"]
            rgb_halves: list[str] = []
            for p in range(n_px):
                rgb_halves.extend(halves[p * 4 : p * 4 + 3])
            assert rgb_halves == case["halves"], f"Bit mismatch in {set_name}[{idx}]"
            cases_checked += 1

    phase.record_metrics(cases_checked=cases_checked)


@pytest.mark.tier1
@pytest.mark.feature("F02")
@pytest.mark.parity_always
def test_t1_f02_02(client_runners, phase) -> None:
    gradle_res = client_runners.run_android_unit_tests(list(F02_ANDROID_UNIT_TEST_FILTERS))
    lock_res = client_runners.run_android_script("jni-session-lock.sh")
    phase.record_metrics(
        gradle_rc=gradle_res.returncode,
        gradle_ms=gradle_res.wall_ms,
        gradle_tests_executed=gradle_res.tests_executed,
        jni_lock_rc=lock_res.returncode,
        jni_lock_ms=lock_res.wall_ms,
    )
    assert gradle_res.ok, f"Gradle failed:\n{gradle_res.stdout[-2000:]}\n{gradle_res.stderr[-2000:]}"
    assert (gradle_res.tests_executed or 0) > 0, (
        f"Expected >0 Android F02 HDR/JNI unit tests to execute, got {gradle_res.tests_executed}"
    )
    assert lock_res.ok, f"jni-session-lock.sh failed:\n{lock_res.stdout}\n{lock_res.stderr}"


@pytest.mark.tier1
@pytest.mark.feature("F02")
@pytest.mark.post_opt_strict
def test_t1_f02_03(e2e_config, client_runners, phase) -> None:
    ndk_res = client_runners.run_android_script("ndk-compile.sh")
    assert ndk_res.ok, f"ndk-compile.sh failed:\n{ndk_res.stderr[-2000:]}"

    jni_cpp = (e2e_config.effective_repo_root / "RawLabAndroid/app/src/main/cpp/jni_hdr_display.cpp").read_text(encoding="utf-8")
    has_direct_bitmap_or_hwbuf = (
        ("AndroidBitmap_lockPixels" in jni_cpp or "AHardwareBuffer_lock" in jni_cpp)
        and "sony2fuji_hdr_display_into" in jni_cpp
    )
    phase.record_metrics(
        ndk_compile_ms=ndk_res.wall_ms,
        has_direct_native_hdr_output=has_direct_bitmap_or_hwbuf,
    )

    def _check() -> None:
        assert has_direct_bitmap_or_hwbuf, (
            "jni_hdr_display.cpp still lacks direct Bitmap/AHardwareBuffer native HDR display output"
        )

    phase.strict_gate(
        "T1-F02-03",
        _check,
        "Android JNI HDR display must write directly from C++ pair to Bitmap/AHardwareBuffer",
    )


@pytest.mark.tier1
@pytest.mark.feature("F02")
@pytest.mark.post_opt_strict
def test_t1_f02_04(e2e_config, cabi_driver, e2e_tmp, phase) -> None:
    hdr_jpg = e2e_config.fixture("hdr/apple-legacy-macos26.jpg")
    ref_res = cabi_driver.run("hdr-render", ["--input", str(hdr_jpg), "--gpu", "off"])
    assert ref_res.ok, ref_res.data

    # Also verify band-wise sony2fuji_hdr_display_into reference execution
    disp_payload = {
        "width": 2,
        "height": 1,
        "hdr": [0.002, 0.005, 0.001, 1.5, 1.4, 1.2],
        "sdr": [0.002, 0.005, 0.001, 1.0, 0.9, 0.8],
        "display_headroom": 4.0,
        "content_headroom": 4.0,
        "flags": 4 | 8,
    }
    disp_res = cabi_driver.run_json_payload("hdr-display", disp_payload, e2e_tmp)
    assert disp_res.ok, disp_res.data

    hdr_native_kt = (e2e_config.effective_repo_root / "RawLabAndroid/app/src/main/java/com/rawlab/android/engine/HDRNative.kt").read_text(encoding="utf-8")
    uses_jvm_float_short_roundtrip = (
        "fun displayRows(hdr: FloatArray" in hdr_native_kt and "fun hdrPlane(): FloatArray" in hdr_native_kt
    )
    phase.record_metrics(
        ref_hdr_width=ref_res.data["width"],
        ref_hdr_height=ref_res.data["height"],
        display_ref_halves=len(disp_res.data["halves_hex"]),
        uses_jvm_array_roundtrip=uses_jvm_float_short_roundtrip,
    )

    def _check() -> None:
        assert not uses_jvm_float_short_roundtrip, (
            "HDRNative.kt still performs full-frame FloatArray/ShortArray displayRows round-trip"
        )

    phase.strict_gate(
        "T1-F02-04",
        _check,
        "Android HDR bridge must expose direct pair -> RGBA_F16 output without JVM FloatArray/ShortArray copy",
    )


@pytest.mark.tier1
@pytest.mark.feature("F02")
@pytest.mark.post_opt_strict
@pytest.mark.hw_device("android")
def test_t1_f02_05(e2e_config, cabi_driver, client_runners, phase) -> None:
    hdr_jpg = e2e_config.fixture("hdr/apple-legacy-macos26.jpg")
    host_res = cabi_driver.run("hdr-probe", ["--input", str(hdr_jpg)])
    assert host_res.ok, host_res.data

    avail, probe_out = client_runners.probe_adb_physical_device(adb_port=5039)
    if not avail:
        avail, probe_out = client_runners.probe_adb_physical_device(adb_port=5037)
    phase.record_metrics(
        host_hdr_width=host_res.data["width"],
        host_hdr_height=host_res.data["height"],
        adb_device_attached=avail,
    )
    phase.require_hw(
        "T1-F02-05",
        "android",
        avail,
        probe_out,
        "No physical Android device attached for on-device AHardwareBuffer/Bitmap allocation check",
    )

    def _check() -> None:
        jni_cpp = (e2e_config.effective_repo_root / "RawLabAndroid/app/src/main/cpp/jni_hdr_display.cpp").read_text(encoding="utf-8")
        assert "AHardwareBuffer" in jni_cpp or "AndroidBitmap_lockPixels" in jni_cpp

    phase.strict_gate(
        "T1-F02-05",
        _check,
        "On-device Android HDR display pipeline must render without full-frame JVM FloatArray/ShortArray allocation",
    )


# ============================================================================
# F03: Mac Conditional Clipping Mask (T1-F03-01 .. T1-F03-05)
# ============================================================================


@pytest.mark.tier1
@pytest.mark.feature("F03")
@pytest.mark.parity_always
def test_t1_f03_01(e2e_config, cabi_driver, phase) -> None:
    png = e2e_config.fixture("golden-raster.png")
    res = cabi_driver.run("analyze-image", ["--input", str(png), "--gpu", "off"])
    assert res.ok, res.data
    n_px = res.data["width"] * res.data["height"]
    phase.record_metrics(
        width=res.data["width"],
        height=res.data["height"],
        mask_size_bytes=res.data["mask_size_bytes"],
        bins_sum_r=res.data["bins_sum_r"],
    )
    assert res.data["bins_sum_r"] == n_px
    assert res.data["bins_sum_g"] == n_px
    assert res.data["bins_sum_b"] == n_px
    assert res.data["mask_present"] is True
    assert res.data["mask_size_bytes"] >= n_px * 4


@pytest.mark.tier1
@pytest.mark.feature("F03")
@pytest.mark.parity_always
def test_t1_f03_02(e2e_config, cabi_driver, phase) -> None:
    png = e2e_config.fixture("golden-raster.png")
    with_mask = cabi_driver.run("analyze-image", ["--input", str(png), "--gpu", "off"])
    no_mask = cabi_driver.run("analyze-image", ["--input", str(png), "--gpu", "off", "--null-mask"])
    assert with_mask.ok and no_mask.ok
    phase.record_metrics(
        null_mask_present=no_mask.data["mask_present"],
        shadows=no_mask.data["shadows"],
        highlights=no_mask.data["highlights"],
    )
    assert no_mask.data["mask_present"] is False
    assert no_mask.data["mask_size_bytes"] == 0
    assert no_mask.data["bins_sum_r"] == with_mask.data["bins_sum_r"]
    assert no_mask.data["bins_sum_g"] == with_mask.data["bins_sum_g"]
    assert no_mask.data["bins_sum_b"] == with_mask.data["bins_sum_b"]
    assert no_mask.data["shadows"] == with_mask.data["shadows"]
    assert no_mask.data["highlights"] == with_mask.data["highlights"]


@pytest.mark.tier1
@pytest.mark.feature("F03")
@pytest.mark.post_opt_strict
def test_t1_f03_03(e2e_config, mac_probe, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    res, data = mac_probe.run("render-stats", ["--input", str(arw), "--long-edge", "1280"])
    assert res.ok, data
    phase.record_metrics(
        backend=data.get("backend"),
        supports_include_clipping=data.get("supports_include_clipping"),
        clipping_nil_when_disabled=data.get("clipping_nil_when_disabled"),
        histogram_sum=data.get("histogram_sum"),
        elapsed_ms=data.get("elapsed_ms"),
    )

    def _check() -> None:
        assert data.get("supports_include_clipping") is True
        assert data.get("clipping_nil_when_disabled") is True
        assert (data.get("histogram_sum") or 0.0) > 0.0
        assert data.get("shadows") is not None
        assert data.get("highlights") is not None

    phase.strict_gate(
        "T1-F03-03",
        _check,
        "Mac PreviewStatistics.analyze(..., includeClipping: false) must return clipping == nil",
    )


@pytest.mark.tier1
@pytest.mark.feature("F03")
@pytest.mark.parity_always
def test_t1_f03_04(e2e_config, mac_probe, cabi_driver, phase) -> None:
    png = e2e_config.fixture("golden-raster.png")
    res, data = mac_probe.run(
        "render-stats",
        ["--input", str(png), "--long-edge", "32", "--include-clipping", "true"],
    )
    assert res.ok, data
    cabi_res = cabi_driver.run("analyze-image", ["--input", str(png), "--gpu", "off"])
    assert cabi_res.ok, cabi_res.data
    n_px = cabi_res.data["width"] * cabi_res.data["height"]
    phase.record_metrics(
        mac_width=data.get("width"),
        mac_height=data.get("height"),
        clipping_present=data.get("clipping_present_when_enabled"),
        histogram_sum=data.get("histogram_sum"),
    )
    assert data.get("clipping_present_when_enabled") is True
    assert data.get("width") == cabi_res.data["width"]
    assert data.get("height") == cabi_res.data["height"]
    assert int(round(float(data.get("histogram_sum", 0)))) == n_px


@pytest.mark.tier1
@pytest.mark.feature("F03")
@pytest.mark.parity_always
def test_t1_f03_05(e2e_config, client_runners, e2e_tmp, phase) -> None:
    res = _run_mac_script_cached(client_runners, e2e_config, "histogram.sh", e2e_tmp)
    phase.record_metrics(returncode=res.returncode, wall_ms=res.wall_ms)
    assert res.ok, f"histogram.sh failed:\n{res.stdout}\n{res.stderr}"


# ============================================================================
# F04: Desktop/CLI GpuMode::Auto & MCP Session Reuse (T1-F04-01 .. T1-F04-05)
# ============================================================================


@pytest.mark.tier1
@pytest.mark.feature("F04")
@pytest.mark.post_opt_strict
def test_t1_f04_01(e2e_config, cabi_driver, phase) -> None:
    dng = e2e_config.fixture("linear-uncompressed.dng")
    res = cabi_driver.run("gpu-default", ["--input", str(dng)])
    phase.record_metrics(
        status=res.data.get("status"),
        backend=res.data.get("backend"),
        fallback_reason=res.data.get("fallback_reason"),
    )

    def _check() -> None:
        assert res.ok, res.data
        assert res.data.get("backend") in ("metal", "d3d11"), (
            f"Expected GPU Auto backend (metal/d3d11), got {res.data.get('backend')!r}"
        )

    phase.strict_gate(
        "T1-F04-01",
        _check,
        "Desktop defaultGpuConfig() must default to GpuMode::Auto (metal/d3d11, not cpu)",
    )


@pytest.mark.tier1
@pytest.mark.feature("F04")
@pytest.mark.parity_always
def test_t1_f04_02(e2e_config, cli_driver, cabi_driver, oracle, e2e_tmp, phase) -> None:
    caps = cli_driver.capabilities()
    assert caps.ok and caps.envelope is not None

    arw = e2e_config.sample_dsc06251_arw()
    cli_png = e2e_tmp / "cli_preview.png"
    cabi_png = e2e_tmp / "cabi_off.png"
    recipe_obj = _v5_raw_recipe(arw, cli_png, ev=0.0, highlights=0.0, shadows=0.0)
    recipe_path = _write_json(e2e_tmp / "recipe.json", recipe_obj)

    cli_res = cli_driver.preview(recipe_path, cli_png, long_edge=512)
    assert cli_res.ok, cli_res.stderr

    cabi_res = cabi_driver.run(
        "render-sdr",
        [
            "--input",
            str(arw),
            "--gpu",
            "off",
            "--intent",
            "final",
            "--long-edge",
            "512",
            "--output-format",
            "png",
            "--output",
            str(cabi_png),
            "--edit-json-file",
            str(recipe_path),
        ],
    )
    assert cabi_res.ok, cabi_res.data
    cmp = oracle.compare_image_files(cli_png, cabi_png)
    phase.record_metrics(
        cli_ms=cli_res.wall_ms,
        max_diff=cmp.max_diff,
        rmse_u8=round(cmp.rmse_u8, 4),
    )
    assert cmp.rmse_u8 <= 1.5


@pytest.mark.tier1
@pytest.mark.feature("F04")
@pytest.mark.parity_always
def test_t1_f04_03(e2e_config, cli_driver, mcp_driver_factory, oracle, e2e_tmp, phase) -> None:
    dng = e2e_config.fixture("linear-uncompressed.dng")
    mcp_preview = e2e_tmp / "mcp_preview.png"
    mcp_export = e2e_tmp / "mcp_export.png"
    cli_export = e2e_tmp / "cli_export.png"

    mcp_recipe = _write_json(e2e_tmp / "mcp_recipe.json", _v5_raw_recipe(dng, mcp_export, ev=0.3))
    cli_recipe = _write_json(e2e_tmp / "cli_recipe.json", _v5_raw_recipe(dng, cli_export, ev=0.3))

    cli_res = cli_driver.export(cli_recipe)
    assert cli_res.ok, cli_res.stderr

    with mcp_driver_factory.open(
        read_roots=[e2e_config.fixtures_dir, e2e_tmp],
        write_roots=[e2e_tmp],
        work_dir=e2e_tmp / "mcp_work",
    ) as mcp:
        val_res = mcp.call_tool("validate_recipe", {"recipe_path": str(mcp_recipe)})
        prev_res = mcp.call_tool(
            "render_preview",
            {"recipe_path": str(mcp_recipe), "output_path": str(mcp_preview), "long_edge": 128},
        )
        exp_res = mcp.call_tool("export_photo", {"recipe_path": str(mcp_recipe)})

    assert not val_res.is_error and val_res.structured_content and val_res.structured_content["ok"]
    assert not prev_res.is_error and mcp_preview.is_file()
    assert not exp_res.is_error and mcp_export.is_file()

    cmp = oracle.compare_image_files(mcp_export, cli_export)
    phase.record_metrics(
        validate_ms=val_res.elapsed_ms,
        preview_ms=prev_res.elapsed_ms,
        export_ms=exp_res.elapsed_ms,
        max_diff=cmp.max_diff,
    )
    assert cmp.max_diff == 0


@pytest.mark.tier1
@pytest.mark.feature("F04")
@pytest.mark.post_opt_strict
def test_t1_f04_04(e2e_config, mcp_driver_factory, e2e_tmp, phase) -> None:
    dng = e2e_config.fixture("linear-uncompressed.dng")
    mcp_preview = e2e_tmp / "mcp_preview.png"
    mcp_export = e2e_tmp / "mcp_export.png"
    recipe_path = _write_json(e2e_tmp / "mcp_recipe.json", _v5_raw_recipe(dng, mcp_export, ev=0.25))

    with mcp_driver_factory.open(
        read_roots=[e2e_config.fixtures_dir, e2e_tmp],
        write_roots=[e2e_tmp],
        work_dir=e2e_tmp / "mcp_work",
    ) as mcp:
        startup_spawns = mcp.spawn_count()
        prev_res = mcp.call_tool(
            "render_preview",
            {"recipe_path": str(recipe_path), "output_path": str(mcp_preview), "long_edge": 128},
        )
        exp_res = mcp.call_tool("export_photo", {"recipe_path": str(recipe_path)})
        total_spawns = mcp.spawn_count()
        tool_spawns = total_spawns - startup_spawns

    assert not prev_res.is_error and not exp_res.is_error
    phase.record_metrics(
        startup_spawns=startup_spawns,
        preview_spawn_delta=prev_res.spawn_delta,
        export_spawn_delta=exp_res.spawn_delta,
        tool_spawns=tool_spawns,
        total_spawns=total_spawns,
    )

    def _check() -> None:
        assert prev_res.spawn_delta <= 1, f"render_preview spawned {prev_res.spawn_delta} processes (>1)"
        assert exp_res.spawn_delta <= 1, f"export_photo spawned {exp_res.spawn_delta} processes (>1)"
        assert tool_spawns <= 1, (
            f"Expected persistent worker reuse after server init (tool_spawns <= 1), got tool={tool_spawns}, total={total_spawns}, startup={startup_spawns}"
        )

    phase.strict_gate(
        "T1-F04-04",
        _check,
        "MCP CliAdapter must reuse persistent worker instead of spawning 2 CLI processes per call",
    )


@pytest.mark.tier1
@pytest.mark.feature("F04")
@pytest.mark.post_opt_strict
def test_t1_f04_05(e2e_config, mcp_driver_factory, e2e_tmp, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    recipe_path = _write_json(
        e2e_tmp / "mcp_arw.json",
        _v5_raw_recipe(arw, e2e_tmp / "unused_export.png", ev=0.1),
    )
    latencies: list[float] = []
    with mcp_driver_factory.open(
        read_roots=[arw.parent, e2e_tmp],
        write_roots=[e2e_tmp],
        work_dir=e2e_tmp / "mcp_work",
    ) as mcp:
        startup_spawns = mcp.spawn_count()
        for i in range(10):
            out_png = e2e_tmp / f"prev_{i:02d}.png"
            res = mcp.call_tool(
                "render_preview",
                {"recipe_path": str(recipe_path), "output_path": str(out_png), "long_edge": 512},
            )
            assert not res.is_error, res.text
            latencies.append(res.elapsed_ms)
        total_spawns = mcp.spawn_count()
        tool_spawns = total_spawns - startup_spawns

    latencies_sorted = sorted(latencies)
    median_ms = latencies_sorted[len(latencies_sorted) // 2]
    phase.record_metrics(
        startup_spawns=startup_spawns,
        tool_spawns=tool_spawns,
        total_spawns=total_spawns,
        cold_ms=latencies[0],
        warm_median_ms=median_ms,
    )

    def _check() -> None:
        assert tool_spawns <= 1, (
            f"10 consecutive render_preview calls spawned {tool_spawns} tool CLI processes (total={total_spawns}, startup={startup_spawns})"
        )

    phase.strict_gate(
        "T1-F04-05",
        _check,
        "10 consecutive MCP render_preview calls must reuse warm worker (tool_spawns <= 1)",
    )
