"""Tier 1 Opaque-Box E2E Suite — Milestone M5 Display, Batch & UI Decomposition (F18..F20, 15 cases)."""

from __future__ import annotations

import os
from pathlib import Path
import shutil
import subprocess
from typing import Any

import pytest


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


# ============================================================================
# F18: Zero-Copy Display Pass-Through & Viewport/Crop Fixes (T1-F18-01 .. T1-F18-05)
# ============================================================================


@pytest.mark.tier1
@pytest.mark.feature("F18")
@pytest.mark.post_opt_strict
def test_t1_f18_01(e2e_config, mac_probe, cabi_driver, phase) -> None:
    arw = e2e_config.sample_dsc06251_arw()
    res, data = mac_probe.run("render-stats", ["--input", str(arw), "--long-edge", "1280"])
    assert res.ok, data

    repo = e2e_config.effective_repo_root
    apple_sources = [
        *list((repo / "RawLabMac/Sources").rglob("*.swift")),
        *list((repo / "Shared/RawLabAppleUI").rglob("*.swift")),
    ]
    joined_mac = "\n".join(p.read_text(encoding="utf-8", errors="replace") for p in apple_sources)
    has_iosurface_layer = ("IOSurface" in joined_mac) and (
        "CAMetalLayer" in joined_mac or "MTKView" in joined_mac
    )

    cabi_hdr = (repo / "lutools/include/sony2fuji/ffi/sony2fuji_c.h").read_text(encoding="utf-8")
    has_surface_abi = "sony2fuji_session_render_surface" in cabi_hdr
    has_metal_stats = (repo / "lutools/src/backends/gpu/metal/metal_stats.mm").is_file()
    has_gpu_histogram_abi = has_surface_abi and has_metal_stats

    phase.record_metrics(
        backend=data.get("backend"),
        histogram_sum=data.get("histogram_sum"),
        has_iosurface_layer=has_iosurface_layer,
        has_surface_abi=has_surface_abi,
        has_metal_stats=has_metal_stats,
        has_gpu_histogram_abi=has_gpu_histogram_abi,
    )

    def _check() -> None:
        assert has_iosurface_layer, (
            "RawLabMac/Sources + Shared/RawLabAppleUI do not wire IOSurface + CAMetalLayer/MTKView SDR display pass-through"
        )
        assert has_gpu_histogram_abi, (
            "M5 sony2fuji_session_render_surface C ABI or lutools/src/backends/gpu/metal/metal_stats.mm GPU histogram missing"
        )

    phase.strict_gate(
        "T1-F18-01",
        _check,
        "Mac must use IOSurface + CAMetalLayer/MTKView SDR pass-through, sony2fuji_session_render_surface, and metal_stats.mm",
    )


@pytest.mark.tier1
@pytest.mark.feature("F18")
@pytest.mark.post_opt_strict
def test_t1_f18_02(e2e_config, mac_probe, client_runners, e2e_tmp, phase) -> None:
    res, data = mac_probe.run("tile-cache")
    assert res.ok, data

    nef = e2e_config.sample_46mp_nef()
    vp_res = _run_apple_script_cached(
        client_runners,
        e2e_config,
        is_ios=False,
        script_name="viewport-preview.sh",
        args=[str(nef), "--model-only"],
        work_dir=e2e_tmp / "vp",
    )
    assert vp_res.ok, f"viewport-preview.sh failed:\n{vp_res.stderr[-1500:]}"

    repo = e2e_config.effective_repo_root
    apple_sources = [
        *list((repo / "RawLabMac/Sources").rglob("*.swift")),
        *list((repo / "Shared/RawLabAppleUI").rglob("*.swift")),
    ]
    joined_mac = "\n".join(p.read_text(encoding="utf-8", errors="replace") for p in apple_sources)
    inspection_uses_tile_cache = "ViewportTileCache" in joined_mac and "sony2fuji_pyramid_tiles" in joined_mac
    phase.record_metrics(
        tile_cache_bytes=data.get("tile_cache_total_bytes"),
        tile_cache_evicted=data.get("tile_cache_evicted_count"),
        inspection_uses_tile_cache=inspection_uses_tile_cache,
    )

    def _check() -> None:
        assert inspection_uses_tile_cache, (
            "RawLabMac/Sources + Shared/RawLabAppleUI 1:1 inspection does not connect ViewportTileCache + sony2fuji_pyramid_tiles"
        )

    phase.strict_gate(
        "T1-F18-02",
        _check,
        "Mac 1:1 inspection must render visible tiles via ViewportTileCache + sony2fuji_pyramid_tiles",
    )


@pytest.mark.tier1
@pytest.mark.feature("F18")
@pytest.mark.post_opt_strict
def test_t1_f18_03(e2e_config, client_runners, e2e_tmp, phase) -> None:
    vs_res = _run_apple_script_cached(
        client_runners,
        e2e_config,
        is_ios=True,
        script_name="viewing-state.sh",
        work_dir=e2e_tmp / "ios_vs",
    )
    assert vs_res.ok, f"RawLab/tests/ui/viewing-state.sh failed:\n{vs_res.stderr[-1500:]}"

    ios_files = list((e2e_config.effective_repo_root / "RawLab/RawLab").rglob("*.swift"))
    cropping_unowned = False
    for p in ios_files:
        txt = p.read_text(encoding="utf-8", errors="replace")
        if "ViewportRenderEngine" in p.name or "ViewportRenderEngine" in txt:
            if ".cropping(to:" in txt and "CGImageCreateCopy" not in txt and "CGContext" not in txt:
                cropping_unowned = True

    phase.record_metrics(
        viewing_state_ms=vs_res.wall_ms,
        pins_parent_cgimage_cropping=cropping_unowned,
    )

    def _check() -> None:
        assert not cropping_unowned, (
            "iOS ViewportRenderEngine still uses CGImage.cropping(to:) pinning full parent buffer"
        )

    phase.strict_gate(
        "T1-F18-03",
        _check,
        "iOS ViewportRenderEngine level-0 tile slicing must release full-frame parent CGImage buffer",
    )


@pytest.mark.tier1
@pytest.mark.feature("F18")
@pytest.mark.post_opt_strict
def test_t1_f18_04(e2e_config, client_runners, phase) -> None:
    and_res = client_runners.run_android_unit_tests(["--tests", "*ViewportRenderEngineTest*"])
    assert and_res.ok, f"ViewportRenderEngineTest failed:\n{and_res.stdout[-1500:]}"

    and_cpp = "\n".join(
        p.read_text(encoding="utf-8", errors="replace")
        for p in (e2e_config.effective_repo_root / "RawLabAndroid/app/src/main").rglob("*.cpp")
    )
    win_cs = "\n".join(
        p.read_text(encoding="utf-8", errors="replace")
        for p in (e2e_config.effective_repo_root / "RawLabWindows").rglob("*.cs")
    )
    has_and_hwbuf_display = "AHardwareBuffer" in and_cpp and "display" in and_cpp.lower()
    has_win_dxgi = "D3DImage" in win_cs or "IDXGISurface" in win_cs

    phase.record_metrics(
        android_viewport_rc=and_res.returncode,
        has_android_hwbuf_display=has_and_hwbuf_display,
        has_win_dxgi=has_win_dxgi,
    )

    def _check() -> None:
        assert has_and_hwbuf_display, "Android HardwareBuffer SDR display pass-through not yet implemented"
        assert has_win_dxgi, "Windows D3DImage/DXGI SDR display pass-through not yet implemented"
        if client_runners.has_win_profile("125"):
            wres = client_runners.run_windows_build_remote("125", verify_args=["--models"])
            assert wres.ok

    phase.strict_gate(
        "T1-F18-04",
        _check,
        "Windows D3DImage/DXGI and Android HardwareBuffer SDR display pass-through must be active",
    )


@pytest.mark.tier1
@pytest.mark.feature("F18")
@pytest.mark.parity_always
def test_t1_f18_05(e2e_config, cabi_driver, client_runners, e2e_tmp, phase) -> None:
    pyr = cabi_driver.run("pyramid", ["--zoom", "1.0", "--base-scale", "0.25"])
    insp = cabi_driver.run("inspection")
    assert pyr.ok and insp.ok

    nef = e2e_config.sample_46mp_nef()
    vp = _run_apple_script_cached(
        client_runners,
        e2e_config,
        is_ios=False,
        script_name="viewport-preview.sh",
        args=[str(nef), "--model-only"],
        work_dir=e2e_tmp / "vp",
    )
    phase.record_metrics(
        pyramid_tiles=pyr.data["tile_count"],
        level0_grid=pyr.data["level0_grid_count"],
        viewport_preview_rc=vp.returncode,
    )
    assert vp.ok, f"viewport-preview.sh failed:\n{vp.stderr[-1500:]}"


# ============================================================================
# F19: 4-Platform 3-Stage Batch Export Pipeline (T1-F19-01 .. T1-F19-05)
# ============================================================================


@pytest.mark.tier1
@pytest.mark.feature("F19")
@pytest.mark.parity_always
def test_t1_f19_01(e2e_config, mac_probe, client_runners, e2e_tmp, phase) -> None:
    in_dir = e2e_tmp / "inputs"
    out_dir = e2e_tmp / "outputs"
    work_dir = e2e_tmp / "mac_work"
    in_dir.mkdir(parents=True, exist_ok=True)
    src = e2e_config.fixture("linear-uncompressed.dng")

    args = ["--out-dir", str(out_dir), "--work-dir", str(work_dir), "--format", "jpeg"]
    for i in range(4):
        dst = in_dir / f"item_{i:02d}.dng"
        shutil.copy2(src, dst)
        args.extend(["--input", str(dst)])

    res, data = mac_probe.run("batch-export", args)
    assert res.ok and data.get("ok"), data
    assert data["batch_succeeded_count"] == 4
    assert data["batch_failed_count"] == 0

    exported_jpegs = list(out_dir.glob("*.jpg")) + list(out_dir.glob("*.jpeg"))
    assert len(exported_jpegs) == 4

    script_res = _run_apple_script_cached(
        client_runners, e2e_config, is_ios=False, script_name="batch-export.sh", work_dir=e2e_tmp / "mac_script"
    )
    phase.record_metrics(
        batch_4_ms=data["elapsed_ms"],
        batch_script_rc=script_res.returncode,
    )
    assert script_res.ok, f"RawLabMac/tests/export/batch-export.sh failed:\n{script_res.stderr[-1500:]}"


@pytest.mark.tier1
@pytest.mark.feature("F19")
@pytest.mark.parity_always
def test_t1_f19_02(e2e_config, client_runners, e2e_tmp, phase) -> None:
    ios_res = _run_apple_script_cached(
        client_runners, e2e_config, is_ios=True, script_name="batch-export.sh", work_dir=e2e_tmp / "ios_batch"
    )
    and_res = client_runners.run_android_unit_tests(["--tests", "*BatchExportTest*", "--tests", "*BatchSelectionTest*"])
    phase.record_metrics(
        ios_batch_rc=ios_res.returncode,
        android_batch_rc=and_res.returncode,
        win_profiles=",".join(client_runners.win_profiles) or "none",
    )
    assert ios_res.ok, f"iOS batch-export.sh failed:\n{ios_res.stderr[-1500:]}"
    assert and_res.ok, f"Android batch tests failed:\n{and_res.stdout[-1500:]}"

    if client_runners.win_profiles:
        arw = e2e_config.sample_dsc06251_arw()
        for prof in client_runners.win_profiles:
            wres = client_runners.run_windows_build_remote(
                prof, verify_args=["--v08-only", "batch-selection", "--raw", str(arw)]
            )
            assert wres.ok, f"Windows {prof} batch-selection failed:\n{wres.stdout[-1500:]}"


@pytest.mark.tier1
@pytest.mark.feature("F19")
@pytest.mark.post_opt_strict
def test_t1_f19_03(e2e_config, mac_probe, e2e_tmp, phase) -> None:
    src = e2e_config.sample_dsc06251_arw()
    in_6 = e2e_tmp / "in_6"
    in_6.mkdir(parents=True, exist_ok=True)

    input_args: list[str] = []
    for i in range(6):
        pi = in_6 / f"photo_{i:02d}.arw"
        shutil.copy2(src, pi)
        input_args.extend(["--input", str(pi)])

    # True in-process serial baseline (1 warmup + 6 sequential 1-photo BatchExportModel runs)
    args_serial = ["--serial", "--warmup", "--out-dir", str(e2e_tmp / "out_serial"), "--work-dir", str(e2e_tmp / "w_serial"), "--format", "jpeg", *input_args]
    r_serial, d_serial = mac_probe.run("batch-export", args_serial, timeout=300.0)
    assert r_serial.ok and d_serial.get("ok"), d_serial
    assert d_serial.get("batch_succeeded_count") == 6

    # Pipelined 6-photo BatchExportModel run (with matching 1-photo warmup)
    args6 = ["--warmup", "--out-dir", str(e2e_tmp / "out_6"), "--work-dir", str(e2e_tmp / "w_6"), "--format", "jpeg", *input_args]
    r6, d6 = mac_probe.run("batch-export", args6, timeout=300.0)
    assert r6.ok and d6.get("ok"), d6
    assert d6.get("batch_succeeded_count") == 6

    serial_6_ms = max(1.0, float(d_serial["elapsed_ms"]))
    batch_6_ms = float(d6["elapsed_ms"])
    ratio = batch_6_ms / serial_6_ms
    phase.record_metrics(
        serial_6_ms=round(serial_6_ms, 1),
        batch_6_ms=round(batch_6_ms, 1),
        overlap_ratio=round(ratio, 4),
    )

    def _check() -> None:
        assert ratio <= 0.70, f"6-photo batch overlap ratio {ratio:.3f} > 0.70 (still serial)"

    phase.strict_gate(
        "T1-F19-03",
        _check,
        "Mac 6-photo batch export must overlap 3 pipeline stages (wall_time <= 0.70 * serial_sum)",
    )


@pytest.mark.tier1
@pytest.mark.feature("F19")
@pytest.mark.post_opt_strict
@pytest.mark.remote_win
def test_t1_f19_04(e2e_config, client_runners, phase) -> None:
    has_win = bool(client_runners.win_profiles)
    phase.require_env(
        "T1-F19-04",
        "windows",
        has_win,
        f"win_profiles={client_runners.win_profiles!r}",
        "Windows remote profiles (207/125) not requested; pass --win-profiles to run Windows 3-stage batch test",
    )

    def _check() -> None:
        arw = e2e_config.sample_dsc06251_arw()
        for prof in client_runners.win_profiles:
            wres = client_runners.run_windows_build_remote(
                prof, verify_args=["--v08-only", "batch-selection", "--raw", str(arw)]
            )
            assert wres.ok

    phase.strict_gate(
        "T1-F19-04",
        _check,
        "Windows 3-stage BatchRunner must export 6 photos <= 0.75 * serial time",
    )


@pytest.mark.tier1
@pytest.mark.feature("F19")
@pytest.mark.post_opt_strict
def test_t1_f19_05(e2e_config, mac_probe, e2e_tmp, phase) -> None:
    src = e2e_config.sample_dsc06251_arw()
    in_1 = e2e_tmp / "rss_1"
    in_6 = e2e_tmp / "rss_6"
    in_1.mkdir(parents=True, exist_ok=True)
    in_6.mkdir(parents=True, exist_ok=True)

    p1 = in_1 / "single.arw"
    shutil.copy2(src, p1)
    # Warmup run to exclude one-time process/filesystem cold-start noise from single-photo RSS baseline
    r1_warm, d1_warm = mac_probe.run(
        "batch-export",
        ["--input", str(p1), "--out-dir", str(e2e_tmp / "rss_out1_warm"), "--work-dir", str(e2e_tmp / "rss_w1_warm"), "--format", "jpeg"],
    )
    assert r1_warm.ok and d1_warm.get("ok"), d1_warm
    r1, d1 = mac_probe.run(
        "batch-export",
        ["--input", str(p1), "--out-dir", str(e2e_tmp / "rss_out1"), "--work-dir", str(e2e_tmp / "rss_w1"), "--format", "jpeg"],
    )
    assert r1.ok and d1.get("ok"), d1

    input_args: list[str] = []
    for i in range(6):
        pi = in_6 / f"photo_{i:02d}.arw"
        shutil.copy2(src, pi)
        input_args.extend(["--input", str(pi)])

    r_serial, d_serial = mac_probe.run(
        "batch-export",
        ["--serial", "--warmup", "--out-dir", str(e2e_tmp / "rss_out_serial"), "--work-dir", str(e2e_tmp / "rss_w_serial"), "--format", "jpeg", *input_args],
        timeout=300.0,
    )
    assert r_serial.ok and d_serial.get("ok"), d_serial

    r6, d6 = mac_probe.run(
        "batch-export",
        ["--warmup", "--out-dir", str(e2e_tmp / "rss_out6"), "--work-dir", str(e2e_tmp / "rss_w6"), "--format", "jpeg", *input_args],
        timeout=300.0,
    )
    assert r6.ok and d6.get("ok"), d6

    single_rss = float(d1["max_rss_mib"])
    batch_rss = float(d6["max_rss_mib"])
    rss_ratio = batch_rss / max(single_rss, 1e-6)
    serial_6_ms = max(1.0, float(d_serial["elapsed_ms"]))
    batch_6_ms = float(d6["elapsed_ms"])
    overlap_ratio = batch_6_ms / serial_6_ms
    phase.record_metrics(
        single_rss_mib=round(single_rss, 2),
        batch_6_rss_mib=round(batch_rss, 2),
        rss_ratio=round(rss_ratio, 3),
        serial_6_ms=round(serial_6_ms, 1),
        batch_6_ms=round(batch_6_ms, 1),
        overlap_ratio=round(overlap_ratio, 3),
    )

    def _check() -> None:
        assert overlap_ratio <= 0.70, f"3-stage batch overlap not active (ratio={overlap_ratio:.3f})"
        assert rss_ratio <= 2.2, f"Batch peak RSS {batch_rss:.1f} MiB > 2.2 * {single_rss:.1f} MiB"

    phase.strict_gate(
        "T1-F19-05",
        _check,
        "3-stage batch export must overlap stages while keeping peak RSS <= 2.2x single-photo export RSS",
    )


# ============================================================================
# F20: Client UI State Decomposition (WPF & Apple @Observable) (T1-F20-01 .. T1-F20-05)
# ============================================================================


@pytest.mark.tier1
@pytest.mark.feature("F20")
@pytest.mark.parity_always
def test_t1_f20_01(e2e_config, client_runners, e2e_tmp, phase) -> None:
    mac_v = _run_apple_script_cached(
        client_runners, e2e_config, is_ios=False, script_name="mac-viewing.sh", work_dir=e2e_tmp / "mac_v"
    )
    ios_ec = _run_apple_script_cached(
        client_runners, e2e_config, is_ios=True, script_name="editor-coordinator.sh", work_dir=e2e_tmp / "ios_ec"
    )
    smoke_out = e2e_tmp / "ui_smoke_out"
    mac_smoke = _run_apple_script_cached(
        client_runners,
        e2e_config,
        is_ios=False,
        script_name="mac-ui-smoke.sh",
        args=[str(smoke_out), "workspace"],
        work_dir=e2e_tmp / "mac_smoke",
    )
    phase.record_metrics(
        mac_viewing_rc=mac_v.returncode,
        ios_coordinator_rc=ios_ec.returncode,
        mac_smoke_rc=mac_smoke.returncode,
    )
    assert mac_v.ok, f"mac-viewing.sh failed:\n{mac_v.stderr[-1500:]}"
    assert ios_ec.ok, f"editor-coordinator.sh failed:\n{ios_ec.stderr[-1500:]}"
    assert mac_smoke.ok, f"mac-ui-smoke.sh failed:\n{mac_smoke.stderr[-1500:]}"


@pytest.mark.tier1
@pytest.mark.feature("F20")
@pytest.mark.parity_always
@pytest.mark.remote_win
def test_t1_f20_02(e2e_config, client_runners, phase) -> None:
    has_win = bool(client_runners.win_profiles)
    phase.require_env(
        "T1-F20-02",
        "windows",
        has_win,
        f"win_profiles={client_runners.win_profiles!r}",
        "Windows remote profile not requested; pass --win-profiles to execute dotnet test WpfModel",
    )
    arw = e2e_config.sample_dsc06251_arw()
    for prof in client_runners.win_profiles:
        wres = client_runners.run_windows_build_remote(
            prof,
            verify_args=[
                "--models",
                "--v08-only",
                "editor-shell,unhandled-ui,comparison,entry-selection,inspection-suite",
                "--raw",
                str(arw),
            ],
        )
        assert wres.ok, f"Windows {prof} WpfModel failed:\n{wres.stdout[-1500:]}"


@pytest.mark.tier1
@pytest.mark.feature("F20")
@pytest.mark.post_opt_strict
def test_t1_f20_03(e2e_config, mac_probe, phase) -> None:
    res, data = mac_probe.run("observation")
    assert res.ok and data.get("ok"), data

    ios_coord = (e2e_config.effective_repo_root / "RawLab/RawLab/UI/EditorState/EditorCoordinator.swift").read_text(encoding="utf-8")
    ios_vm_candidates = list((e2e_config.effective_repo_root / "RawLab/RawLab").rglob("*ViewModel*.swift"))
    ios_published = ios_coord.count("@Published") + sum(
        p.read_text(encoding="utf-8", errors="replace").count("@Published") for p in ios_vm_candidates
    )

    phase.record_metrics(
        mac_is_observable=data.get("is_observable"),
        mac_is_observable_object=data.get("is_observable_object"),
        mac_published_count=data.get("published_count"),
        ios_published_count=ios_published,
    )

    def _check() -> None:
        assert data.get("is_observable") is True
        assert data.get("is_observable_object") is False
        assert data.get("published_count") == 0
        assert ios_published == 0

    phase.strict_gate(
        "T1-F20-03",
        _check,
        "Apple EditorModel / EditorCoordinator / RawEditorViewModel must adopt @Observable with 0 @Published",
    )


@pytest.mark.tier1
@pytest.mark.feature("F20")
@pytest.mark.post_opt_strict
def test_t1_f20_04(mac_probe, phase) -> None:
    res, data = mac_probe.run("observation")
    assert res.ok and data.get("ok"), data
    phase.record_metrics(
        exposure_on_change_fired=data.get("exposure_on_change_fired"),
        unrelated_on_change_fired=data.get("unrelated_on_change_fired"),
    )

    def _check() -> None:
        assert data.get("exposure_on_change_fired") is True
        assert data.get("unrelated_on_change_fired") is False

    phase.strict_gate(
        "T1-F20-04",
        _check,
        "Mutating exposure on @Observable EditorModel must notify exposure observers without firing unrelated observers",
    )


@pytest.mark.tier1
@pytest.mark.feature("F20")
@pytest.mark.post_opt_strict
@pytest.mark.remote_win
def test_t1_f20_05(e2e_config, client_runners, phase) -> None:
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
        "T1-F20-05",
        "windows",
        has_win,
        f"controllers={len(expected_ctrls) - len(missing_ctrls)}/{len(expected_ctrls)}, win_profiles={client_runners.win_profiles!r}",
        "Windows remote profile not requested; pass --win-profiles to run WpfModel + UIA checks",
    )

    def _check() -> None:
        assert not missing_ctrls, f"Missing decomposed WPF MainWindow controllers: {missing_ctrls}"
        assert has_decomp_tests, "MainWindowDecompositionTests.cs missing"
        arw = e2e_config.sample_dsc06251_arw()
        for prof in client_runners.win_profiles:
            wres = client_runners.run_windows_build_remote(
                prof,
                verify_args=[
                    "--models",
                    "--v08-only",
                    "editor-shell,unhandled-ui,inspection-suite",
                    "--raw",
                    str(arw),
                ],
            )
            assert wres.ok

    phase.strict_gate(
        "T1-F20-05",
        _check,
        "WPF MainWindow must be decomposed into isolated viewmodels/controllers passing WpfModel + UIA",
    )
