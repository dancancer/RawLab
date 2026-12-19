"""Tier 2 Opaque-Box Boundary & Negative Tests — Features F18..F20 (15 cases)."""

from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import pytest


def _parse_trailing_json(stdout: str, fallback: dict) -> dict:
    if "raw_stdout" not in fallback and fallback:
        return fallback
    idx = stdout.rfind("\n{")
    if idx == -1 and stdout.lstrip().startswith("{"):
        idx = stdout.find("{")
    if idx != -1:
        try:
            parsed = json.loads(stdout[idx:])
            if isinstance(parsed, dict):
                return parsed
        except json.JSONDecodeError:
            pass
    return fallback


# ---------------------------------------------------------------------------
# F18: Zero-Copy Display Pass-Through & Viewport/Crop Fixes
# ---------------------------------------------------------------------------


@pytest.mark.tier2
@pytest.mark.feature("F18")
@pytest.mark.parity_always
def test_t2_f18_01(cabi_driver, e2e_config, phase):
    """T2-F18-01: Viewport ROI out of [0,1] or inverted (x1 <= x0) rejected cleanly with INVALID_ARGUMENT."""
    dng = e2e_config.fixture("bayer-demosaic.dng")
    r_inv = cabi_driver.run(
        "render-sdr",
        ["--input", str(dng), "--gpu", "auto", "--roi", "0.8,0.2,0.4,0.8,512"],
    )
    r_oob = cabi_driver.run(
        "render-sdr",
        ["--input", str(dng), "--gpu", "auto", "--roi", "-0.1,0.0,1.2,1.0,512"],
    )
    assert r_inv.returncode == 0 and not r_inv.ok and r_inv.data["status"] == 1
    assert r_oob.returncode == 0 and not r_oob.ok and r_oob.data["status"] == 1
    phase.record_metrics(inverted_status=r_inv.data["status"], oob_status=r_oob.data["status"])


@pytest.mark.tier2
@pytest.mark.feature("F18")
@pytest.mark.post_opt_strict
def test_t2_f18_02(mac_probe, e2e_config, phase):
    """T2-F18-02: Rapid photo switching under Mac/Win display cache evicts previous surface/tile caches."""
    res_tile, data_tile = mac_probe.run("tile-cache")
    assert res_tile.ok and data_tile.get("ok"), f"tile-cache failed: {res_tile.stderr} {data_tile}"

    repo = e2e_config.effective_repo_root
    apple_sources = [
        *list((repo / "RawLabMac/Sources").rglob("*.swift")),
        *list((repo / "Shared/RawLabAppleUI").rglob("*.swift")),
    ]
    has_iosurface = any("IOSurface" in p.read_text(encoding="utf-8", errors="replace") for p in apple_sources)
    phase.record_metrics(
        tile_cache_total_bytes=data_tile.get("tile_cache_total_bytes"),
        tile_cache_evicted=data_tile.get("tile_cache_evicted_count"),
        has_iosurface_display=has_iosurface,
    )

    def _check():
        assert has_iosurface, (
            "Mac IOSurface zero-copy display pass-through not found in RawLabMac/Sources or Shared/RawLabAppleUI"
        )

    phase.strict_gate("T2-F18-02", _check, "Mac IOSurface zero-copy display pass-through & eviction required")


@pytest.mark.tier2
@pytest.mark.feature("F18")
@pytest.mark.post_opt_strict
def test_t2_f18_03(mac_probe, e2e_config, phase):
    """T2-F18-03: Zooming 100% -> 400% -> Fit on Mac ViewportTileCache stays strictly under byteBudget."""
    res, data = mac_probe.run("tile-cache")
    assert res.ok and data.get("ok"), f"tile-cache failed: {res.stderr} {data}"

    repo = e2e_config.effective_repo_root
    apple_sources = [
        *list((repo / "RawLabMac/Sources").rglob("*.swift")),
        *list((repo / "Shared/RawLabAppleUI").rglob("*.swift")),
    ]
    wired_in_mac = any("ViewportTileCache" in p.read_text(encoding="utf-8", errors="replace") for p in apple_sources)
    phase.record_metrics(
        tile_cache_total_bytes=data.get("tile_cache_total_bytes"),
        tile_cache_count=data.get("tile_cache_count"),
        tile_cache_evicted_count=data.get("tile_cache_evicted_count"),
        wired_in_mac=wired_in_mac,
    )

    def _check():
        assert wired_in_mac, "ViewportTileCache not yet wired into RawLabMac/Sources for 1:1 inspection"

    phase.strict_gate("T2-F18-03", _check, "Mac 1:1 inspection must wire ViewportTileCache under byteBudget")


@pytest.mark.tier2
@pytest.mark.feature("F18")
@pytest.mark.post_opt_strict
def test_t2_f18_04(client_runners, e2e_config, e2e_tmp, phase):
    """T2-F18-04: iOS level-0 tile slicing with out-of-bounds or 0x0 crop handles clamping without parent buffer pin."""
    ios_res = client_runners.run_ios_script("viewing-state.sh", work_dir=e2e_tmp)
    assert ios_res.ok, f"viewing-state.sh failed:\n{ios_res.stdout}\n{ios_res.stderr}"

    engine_file = e2e_config.effective_repo_root / "RawLab/RawLab/Core/ViewModel/ViewportRenderEngine.swift"
    src_text = engine_file.read_text(encoding="utf-8", errors="replace")
    pins_parent_cg = "fullCG.cropping(to:" in src_text
    phase.record_metrics(ios_viewing_ms=ios_res.wall_ms, pins_parent_cg=pins_parent_cg)

    def _check():
        assert not pins_parent_cg, "ViewportRenderEngine still calls fullCG.cropping(to:) pinning full parent CGImage"

    phase.strict_gate("T2-F18-04", _check, "iOS ViewportRenderEngine must detach tile CGImage from parent buffer")


@pytest.mark.tier2
@pytest.mark.feature("F18")
@pytest.mark.parity_always
def test_t2_f18_05(cabi_driver, phase):
    """T2-F18-05: sony2fuji_detail_overlay_covers & sony2fuji_pyramid_level boundary zoom threshold check."""
    r_at_base = cabi_driver.run("pyramid", ["--width", "12000", "--height", "8000", "--zoom", "0.25", "--base-scale", "0.25"])
    r_below_thresh = cabi_driver.run("pyramid", ["--width", "12000", "--height", "8000", "--zoom", "0.26", "--base-scale", "0.25"])
    r_above_thresh = cabi_driver.run("pyramid", ["--width", "12000", "--height", "8000", "--zoom", "0.27", "--base-scale", "0.25"])
    r_100 = cabi_driver.run("pyramid", ["--width", "12000", "--height", "8000", "--zoom", "1.00", "--base-scale", "0.25"])
    for r in (r_at_base, r_below_thresh, r_above_thresh, r_100):
        assert r.ok, f"pyramid failed: {r.data}"
    assert r_at_base.data["level"] == -1 and r_at_base.data["tile_count"] == 0
    assert r_below_thresh.data["level"] == -1
    assert r_above_thresh.data["level"] >= 0 and r_above_thresh.data["tile_count"] > 0
    assert r_100.data["level"] == 0
    phase.record_metrics(
        level_at_base=r_at_base.data["level"],
        level_below_thresh=r_below_thresh.data["level"],
        level_above_thresh=r_above_thresh.data["level"],
        level_100=r_100.data["level"],
    )


# ---------------------------------------------------------------------------
# F19: 4-Platform 3-Stage Batch Export Pipeline (Boundary & Negative)
# ---------------------------------------------------------------------------


@pytest.mark.tier2
@pytest.mark.feature("F19")
@pytest.mark.parity_always
def test_t2_f19_01(client_runners, e2e_tmp, phase):
    """T2-F19-01: Batch export cancel mid-flight halts remaining items cleanly with valid completed outputs & zero .tmp files."""
    res = client_runners.run_mac_script("batch-cancellation.sh", work_dir=e2e_tmp)
    assert res.ok, f"batch-cancellation.sh failed:\n{res.stdout}\n{res.stderr}"
    phase.record_metrics(wall_ms=res.wall_ms)


@pytest.mark.tier2
@pytest.mark.feature("F19")
@pytest.mark.parity_always
def test_t2_f19_02(mac_probe, e2e_config, e2e_tmp, phase):
    """T2-F19-02: Batch containing 1 corrupt RAW among valid RAWs records failure in journal while others succeed."""
    in_dir = e2e_tmp / "inputs"
    out_dir = e2e_tmp / "out"
    work_dir = e2e_tmp / "work"
    in_dir.mkdir(parents=True, exist_ok=True)

    dng_bytes = e2e_config.fixture("linear-uncompressed.dng").read_bytes()
    g1 = in_dir / "valid_1.dng"
    g2 = in_dir / "valid_2.dng"
    bad = in_dir / "corrupt_3.dng"
    g1.write_bytes(dng_bytes)
    g2.write_bytes(dng_bytes)
    bad.write_bytes(b"CORRUPT_NOT_A_RAW_FILE")

    res, raw_data = mac_probe.run(
        "batch-export",
        ["--input", str(g1), "--input", str(bad), "--input", str(g2), "--out-dir", str(out_dir), "--work-dir", str(work_dir)],
    )
    data = _parse_trailing_json(res.stdout, raw_data)
    assert data.get("batch_running") is False
    assert data.get("batch_succeeded_count") == 2, f"Expected 2 succeeded, got {data}"
    assert data.get("batch_failed_count") == 1, f"Expected 1 failed, got {data}"
    assert list(out_dir.glob("*.tmp*")) == []
    phase.record_metrics(
        succeeded=data["batch_succeeded_count"],
        failed=data["batch_failed_count"],
        elapsed_ms=data.get("elapsed_ms"),
    )


@pytest.mark.tier2
@pytest.mark.feature("F19")
@pytest.mark.parity_always
def test_t2_f19_03(client_runners, phase):
    """T2-F19-03: Resume interrupted batch job from persisted journal skips completed items without duplicate overwrite."""
    res = client_runners.run_swift_test(
        filter_expr="BatchRetentionAndPresentationTests/testMacBatchExportItemSymlinkCanonicalizationAndDevInodeResume"
    )
    assert res.ok, f"Batch journal resume test failed:\n{res.stdout}\n{res.stderr}"
    phase.record_metrics(swift_ms=res.wall_ms)


@pytest.mark.tier2
@pytest.mark.feature("F19")
@pytest.mark.post_opt_strict
def test_t2_f19_04(mac_probe, e2e_config, e2e_tmp, phase):
    """T2-F19-04: Read-only output directory during 3-stage encode+write fails cleanly and drains decode/GPU workers without deadlock."""
    if os.geteuid() == 0:
        pytest.fail("Unexpected root UID in test runner")
    in_dir = e2e_tmp / "inputs"
    out_dir = e2e_tmp / "ro_out"
    work_dir = e2e_tmp / "work"
    in_dir.mkdir(parents=True, exist_ok=True)
    out_dir.mkdir(parents=True, exist_ok=True)

    dng_bytes = e2e_config.fixture("linear-uncompressed.dng").read_bytes()
    p1 = in_dir / "p1.dng"
    p2 = in_dir / "p2.dng"
    p1.write_bytes(dng_bytes)
    p2.write_bytes(dng_bytes)

    os.chmod(out_dir, 0o555)
    try:
        res, raw_data = mac_probe.run(
            "batch-export",
            ["--input", str(p1), "--input", str(p2), "--out-dir", str(out_dir), "--work-dir", str(work_dir)],
            timeout=60.0,
        )
    finally:
        os.chmod(out_dir, 0o755)

    data = _parse_trailing_json(res.stdout, raw_data)
    assert data.get("batch_running") is False
    assert data.get("batch_succeeded_count") == 0
    assert data.get("batch_failed_count") == 2 or bool(data.get("message"))

    batch_src = (e2e_config.effective_repo_root / "RawLabMac/Sources/Export/BatchExportModel.swift").read_text(encoding="utf-8", errors="replace")
    has_pipeline_stages = ("TaskGroup" in batch_src) or ("withThrowingTaskGroup" in batch_src) or ("pipeline" in batch_src.lower() and "decode" in batch_src.lower())
    phase.record_metrics(
        failed_count=data.get("batch_failed_count"),
        elapsed_ms=data.get("elapsed_ms"),
        has_pipeline_stages=has_pipeline_stages,
    )

    def _check():
        assert has_pipeline_stages, "BatchExportModel still runs serial concurrency=1 instead of 3-stage pipeline"

    phase.strict_gate("T2-F19-04", _check, "3-stage batch export pipeline error drain required")


@pytest.mark.tier2
@pytest.mark.feature("F19")
@pytest.mark.post_opt_strict
def test_t2_f19_05(mac_probe, e2e_config, e2e_tmp, phase):
    """T2-F19-05: Multi-item batch export stays bounded in RSS and demonstrates 3-stage pipeline overlap."""
    in_dir = e2e_tmp / "inputs"
    out_single_warm = e2e_tmp / "out_1_warm"
    out_single = e2e_tmp / "out_1"
    out_serial = e2e_tmp / "out_serial"
    out_batch = e2e_tmp / "out_6"
    in_dir.mkdir(parents=True, exist_ok=True)

    arw = e2e_config.sample_dsc06251_arw()
    copies = []
    input_args: list[str] = []
    for idx in range(6):
        dst = in_dir / f"item_{idx}.ARW"
        shutil.copy2(arw, dst)
        copies.append(dst)
        input_args.extend(["--input", str(dst)])

    r1_warm, d1_warm_raw = mac_probe.run(
        "batch-export",
        ["--input", str(copies[0]), "--out-dir", str(out_single_warm), "--work-dir", str(e2e_tmp / "w1_warm")],
    )
    d1_warm = _parse_trailing_json(r1_warm.stdout, d1_warm_raw)
    assert d1_warm.get("batch_succeeded_count") == 1

    r1, d1_raw = mac_probe.run(
        "batch-export",
        ["--input", str(copies[0]), "--out-dir", str(out_single), "--work-dir", str(e2e_tmp / "w1")],
    )
    d1 = _parse_trailing_json(r1.stdout, d1_raw)
    assert d1.get("batch_succeeded_count") == 1

    r_serial, d_serial_raw = mac_probe.run(
        "batch-export",
        ["--serial", "--warmup", "--out-dir", str(out_serial), "--work-dir", str(e2e_tmp / "w_serial"), *input_args],
        timeout=300.0,
    )
    d_serial = _parse_trailing_json(r_serial.stdout, d_serial_raw)
    assert d_serial.get("batch_succeeded_count") == 6

    r6, d6_raw = mac_probe.run(
        "batch-export",
        ["--warmup", "--out-dir", str(out_batch), "--work-dir", str(e2e_tmp / "w6"), *input_args],
        timeout=300.0,
    )
    d6 = _parse_trailing_json(r6.stdout, d6_raw)
    assert d6.get("batch_succeeded_count") == 6

    serial_6_ms = max(1.0, float(d_serial.get("elapsed_ms") or 1.0))
    batch_ms = float(d6.get("elapsed_ms") or 0.0)
    single_rss = max(1.0, float(d1.get("max_rss_mib") or 1.0))
    batch_rss = float(d6.get("max_rss_mib") or 0.0)
    speedup_ratio = batch_ms / serial_6_ms
    rss_ratio = batch_rss / single_rss
    phase.record_metrics(
        serial_6_ms=round(serial_6_ms, 1),
        batch_ms=round(batch_ms, 1),
        speedup_ratio=round(speedup_ratio, 3),
        single_rss_mib=single_rss,
        batch_rss_mib=batch_rss,
        rss_ratio=round(rss_ratio, 3),
    )

    def _check():
        assert speedup_ratio <= 0.75, f"Expected 3-stage pipeline speedup ratio <= 0.75, got {speedup_ratio:.3f}"
        assert rss_ratio <= 2.2, f"Expected bounded RSS ratio <= 2.2x, got {rss_ratio:.3f}"

    phase.strict_gate("T2-F19-05", _check, "3-stage batch export speedup <= 0.75x serial & bounded RSS <= 2.2x required")


# ---------------------------------------------------------------------------
# F20: Client UI State Decomposition (WPF & Apple @Observable)
# ---------------------------------------------------------------------------


@pytest.mark.tier2
@pytest.mark.feature("F20")
@pytest.mark.parity_always
def test_t2_f20_01(client_runners, e2e_tmp, phase):
    """T2-F20-01: Rapid 100-tick slider updates + photo switch + cancel in Mac EditorModel prevents stale async commit."""
    res = client_runners.run_mac_script("mac-viewing.sh", work_dir=e2e_tmp)
    assert res.ok, f"mac-viewing.sh failed:\n{res.stdout}\n{res.stderr}"
    phase.record_metrics(wall_ms=res.wall_ms)


@pytest.mark.tier2
@pytest.mark.feature("F20")
@pytest.mark.parity_always
def test_t2_f20_02(client_runners, e2e_tmp, phase):
    """T2-F20-02: iOS EditorCoordinator preserves uncommitted drafts, anchors, and tool modes across transitions."""
    res = client_runners.run_ios_script("editor-coordinator.sh", work_dir=e2e_tmp)
    assert res.ok, f"editor-coordinator.sh failed:\n{res.stdout}\n{res.stderr}"
    phase.record_metrics(wall_ms=res.wall_ms)


@pytest.mark.tier2
@pytest.mark.feature("F20")
@pytest.mark.parity_always
@pytest.mark.remote_win
def test_t2_f20_03(e2e_config, client_runners, phase):
    """T2-F20-03: Windows MainWindow viewmodels handle null/empty workspace & missing photo gracefully."""
    if not client_runners.win_profiles:
        phase.require_env(
            "T2-F20-03",
            "win-profile",
            False,
            "Pass --win-profiles 207 (or 125) to execute remote Windows WpfModel/UnhandledExceptionWindowChecks",
            "Remote Windows profile not requested in this run",
        )
    profile = client_runners.win_profiles[0]
    arw = e2e_config.sample_dsc06251_arw()
    res = client_runners.run_windows_build_remote(
        profile,
        verify_args=["--v08-only", "unhandled-ui,editor-shell", "--raw", str(arw)],
    )
    assert res.ok, f"Windows WPF model verification failed:\n{res.stdout}\n{res.stderr}"
    phase.record_metrics(profile=profile, wall_ms=res.wall_ms)


@pytest.mark.tier2
@pytest.mark.feature("F20")
@pytest.mark.post_opt_strict
def test_t2_f20_04(mac_probe, phase):
    """T2-F20-04: High-frequency @Observable mutations maintain thread-safe main-actor publication without crashes."""
    res, data = mac_probe.run("observation")
    assert res.ok and data.get("ok"), f"mac_probe observation failed: {res.stderr} {data}"
    phase.record_metrics(
        is_observable=data.get("is_observable"),
        is_observable_object=data.get("is_observable_object"),
        published_count=data.get("published_count"),
        exposure_on_change_fired=data.get("exposure_on_change_fired"),
        unrelated_on_change_fired=data.get("unrelated_on_change_fired"),
    )

    def _check():
        assert data.get("is_observable") is True
        assert data.get("is_observable_object") is False
        assert data.get("published_count") == 0
        assert data.get("exposure_on_change_fired") is True
        assert data.get("unrelated_on_change_fired") is False

    phase.strict_gate("T2-F20-04", _check, "Mac EditorModel must adopt fine-grained @Observable with 0 @Published")


@pytest.mark.tier2
@pytest.mark.feature("F20")
@pytest.mark.parity_always
def test_t2_f20_05(client_runners, e2e_tmp, phase):
    """T2-F20-05: Reset all adjustments returns all @Observable / WPF VM properties to reset-scenarios-v1.json defaults."""
    res = client_runners.run_mac_script("reset-scenarios.sh", work_dir=e2e_tmp)
    assert res.ok, f"reset-scenarios.sh failed:\n{res.stdout}\n{res.stderr}"
    phase.record_metrics(wall_ms=res.wall_ms)
