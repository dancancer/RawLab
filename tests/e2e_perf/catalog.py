"""Declarative registry of all RawLab E2E opaque-box test cases (Tiers 1-4, Features F01-F20)."""

from __future__ import annotations

from dataclasses import dataclass

FEATURES: tuple[str, ...] = tuple(f"F{i:02d}" for i in range(1, 21))

PARITY_ALWAYS = "PARITY_ALWAYS"
POST_OPT_STRICT = "POST_OPT_STRICT"

VALID_PHASE_POLICIES = frozenset({PARITY_ALWAYS, POST_OPT_STRICT})
VALID_CHANNELS = frozenset({"CLI", "MCP", "CABI", "MAC", "IOS", "AND", "WIN", "SPEC"})


@dataclass(frozen=True)
class TestCaseSpec:
    id: str
    tier: int
    feature: str
    title: str
    channels: tuple[str, ...]
    phase_policy: str
    oracle: str
    suite_file: str
    hw_device: str | None = None


_SUITE_MAP_T1 = {
    "F01": "suite_tier1_t0_m1.py",
    "F02": "suite_tier1_t0_m1.py",
    "F03": "suite_tier1_t0_m1.py",
    "F04": "suite_tier1_t0_m1.py",
    "F05": "suite_tier1_cpu_m2.py",
    "F06": "suite_tier1_cpu_m2.py",
    "F07": "suite_tier1_cpu_m2.py",
    "F08": "suite_tier1_cpu_m2.py",
    "F09": "suite_tier1_cpu_m2.py",
    "F10": "suite_tier1_gpu_m3.py",
    "F11": "suite_tier1_gpu_m3.py",
    "F12": "suite_tier1_gpu_m3.py",
    "F13": "suite_tier1_gpu_m3.py",
    "F14": "suite_tier1_gpu_m3.py",
    "F15": "suite_tier1_arch_m4.py",
    "F16": "suite_tier1_arch_m4.py",
    "F17": "suite_tier1_arch_m4.py",
    "F18": "suite_tier1_cli_m5.py",
    "F19": "suite_tier1_cli_m5.py",
    "F20": "suite_tier1_cli_m5.py",
}

_SUITE_MAP_T2 = {k: v.replace("suite_tier1_", "suite_tier2_") for k, v in _SUITE_MAP_T1.items()}


def _t1(case_id: str, feature: str, title: str, channels: tuple[str, ...], policy: str, oracle: str, hw_device: str | None = None) -> TestCaseSpec:
    return TestCaseSpec(
        id=case_id,
        tier=1,
        feature=feature,
        title=title,
        channels=channels,
        phase_policy=policy,
        oracle=oracle,
        suite_file=_SUITE_MAP_T1[feature],
        hw_device=hw_device,
    )


def _t2(case_id: str, feature: str, title: str, channels: tuple[str, ...], policy: str, oracle: str, hw_device: str | None = None) -> TestCaseSpec:
    return TestCaseSpec(
        id=case_id,
        tier=2,
        feature=feature,
        title=title,
        channels=channels,
        phase_policy=policy,
        oracle=oracle,
        suite_file=_SUITE_MAP_T2[feature],
        hw_device=hw_device,
    )


TIER1_CASES: tuple[TestCaseSpec, ...] = (
    # F01: basicToneFieldCache_ Decoupling
    _t1("T1-F01-01", "F01", "Render RAW highlights=-0.5, shadows=0.6 at ev=0.0 then ev=+1.0 reusing session (Auto) matches Off ref (RMSE <= 1.0/255)", ("CABI",), PARITY_ALWAYS, "linear-uncompressed.dng + Off ref"),
    _t1("T1-F01-02", "F01", "Render RAW across 3 WB temperature shifts (5000K, 5500K, 6500K) reusing session matches fresh-session render", ("CABI",), PARITY_ALWAYS, "bayer-demosaic.dng"),
    _t1("T1-F01-03", "F01", "Warm session EV drag across 10 steps (-1.0..+1.0) with highlights/shadows active achieves post-opt speedup <= 0.45x cold rebuild", ("CABI",), POST_OPT_STRICT, "DSC06251.ARW (.cache/shared/raw) 1280px preview"),
    _t1("T1-F01-04", "F01", "10-step EV drag with highlights/shadows maintains pixel equivalence vs fresh uncached renders (max_diff <= 1)", ("CABI",), PARITY_ALWAYS, "DSC06251.ARW (.cache/shared/raw)"),
    _t1("T1-F01-05", "F01", "ev=0.0 vs ev=+1.5 with highlights=0, shadows=0 bypasses basicToneFieldCache_ cleanly", ("CLI",), PARITY_ALWAYS, "linear-uncompressed.dng"),

    # F02: Android HDR Direct Native Output
    _t1("T1-F02-01", "F02", "C ABI sony2fuji_hdr_analyze_luminance + sony2fuji_hdr_display_into RGBA16F matches hdr-display-goldens-v1.json", ("CABI",), PARITY_ALWAYS, "Shared/fixtures/hdr-display-goldens-v1.json"),
    _t1("T1-F02-02", "F02", "Android host Gradle :app:testDebugUnitTest & jni-session-lock.sh pass cleanly", ("AND",), PARITY_ALWAYS, "RawLabAndroid host build"),
    _t1("T1-F02-03", "F02", "Android NDK cross-compile builds librawlab_jni.so with direct native HDR display entry points", ("AND",), POST_OPT_STRICT, "RawLabAndroid NDK + nm/objdump"),
    _t1("T1-F02-04", "F02", "Direct host JNI pair -> RGBA_F16 buffer output matches band-wise sony2fuji_hdr_display_into reference", ("AND",), POST_OPT_STRICT, "lutools/tests/fixtures/hdr/apple-legacy-macos26.jpg"),
    _t1("T1-F02-05", "F02", "On-device Android HDR display pipeline renders without full-frame JVM FloatArray/ShortArray allocation", ("AND",), POST_OPT_STRICT, "hdr/apple-legacy-macos26.jpg", hw_device="android"),

    # F03: Mac Conditional Clipping Mask
    _t1("T1-F03-01", "F03", "sony2fuji_analyze_image with non-null clipping_mask returns valid 768-bin histogram and RGBA8 mask", ("CABI",), PARITY_ALWAYS, "lutools/tests/fixtures/golden-raster.png"),
    _t1("T1-F03-02", "F03", "sony2fuji_analyze_image with out_mask=nullptr returns identical histogram bins, black_count, white_count", ("CABI",), PARITY_ALWAYS, "lutools/tests/fixtures/golden-raster.png"),
    _t1("T1-F03-03", "F03", "Mac PreviewStatistics.analyze(..., includeClipping: false) returns clipping==nil and valid histogram/shadows/highlights", ("MAC",), POST_OPT_STRICT, "mac_probe.swift + DSC06251.ARW"),
    _t1("T1-F03-04", "F03", "Mac PreviewStatistics.analyze(..., includeClipping: true) returns non-nil CGImage matching C ABI clipping mask", ("MAC",), PARITY_ALWAYS, "mac_probe.swift + golden-raster.png"),
    _t1("T1-F03-05", "F03", "RawLabMac/tests/rendering/histogram.sh passes end-to-end", ("MAC",), PARITY_ALWAYS, "RawLabMac/tests/rendering/histogram.sh"),

    # F04: Desktop/CLI GpuMode::Auto & MCP Session Reuse
    _t1("T1-F04-01", "F04", "sony2fuji_session_create default GPU config equals SONY2FUJI_GPU_AUTO on desktop", ("CABI",), POST_OPT_STRICT, "cabi_probe session default GPU backend probe"),
    _t1("T1-F04-02", "F04", "CLI --capabilities --json & --preview succeed with default GPU config and match C ABI GPU Off reference (CLI has no --gpu flag)", ("CABI", "CLI"), PARITY_ALWAYS, "DSC06251.ARW + cabi_probe off vs cli default"),
    _t1("T1-F04-03", "F04", "MCP CliAdapter executes validate_recipe -> render_preview -> export_photo matching direct CLI bytes", ("MCP",), PARITY_ALWAYS, "linear-uncompressed.dng"),
    _t1("T1-F04-04", "F04", "MCP render_preview + export_photo spawns <= 1 worker process per call (persistent worker reuse)", ("MCP",), POST_OPT_STRICT, "Spy --cli spawn log + linear-uncompressed.dng"),
    _t1("T1-F04-05", "F04", "10 consecutive MCP render_preview calls on same RAW reuse warm worker without restarting CLI (spawn_count <= 1)", ("MCP",), POST_OPT_STRICT, "Spy --cli spawn log + DSC06251.ARW"),

    # F05: C5 Wavelet Parallelism & ARM64 Legacy
    _t1("T1-F05-01", "F05", "C5 wavelet (processing.version=2, wavelet.enabled=true) on >1024x1024 RAW completes and reduces noise variance", ("CLI",), PARITY_ALWAYS, "DSC06251.ARW (--analyze)"),
    _t1("T1-F05-02", "F05", "C5 wavelet (version=2) output matches processing-wavelet-reference.json within tolerance", ("CABI",), PARITY_ALWAYS, "lutools/tests/fixtures/processing-wavelet-reference.json (v2)"),
    _t1("T1-F05-03", "F05", "ARM64 Legacy wavelet (version=1) matches processing-wavelet-reference.json version=1 golden pixels (not unpaired denoise-raw-local.json)", ("CABI", "CLI"), PARITY_ALWAYS, "lutools/tests/fixtures/processing-wavelet-reference.json (v1)"),
    _t1("T1-F05-04", "F05", "C5 wavelet on 24MP+ ARW scales multi-core (wall_time < 0.55 * single_thread_time, single pyramid pass)", ("CABI",), POST_OPT_STRICT, "DSC06251.ARW 1-thread vs default"),
    _t1("T1-F05-05", "F05", "ARM64 Legacy filterWorking scales multi-core on 24MP ARW (wall_time < 0.60 * single_thread_time)", ("CABI",), POST_OPT_STRICT, "DSC06251.ARW"),

    # F06: Cross-Stage CPU Strip-Mining, applyPhotoLook, ToneCurve 1D LUT
    _t1("T1-F06-01", "F06", "Full CPU chain (defringe+dehaze+clarity+sharpenV2+vignette+grain) matches Off reference (max_diff <= 1)", ("CABI",), PARITY_ALWAYS, "DSC06251.ARW"),
    _t1("T1-F06-02", "F06", "Non-sRGB LUT (golden-flog2-look.cube) with lut_strength=0.8 matches reference pixels (RMSE <= 0.5/255)", ("CLI",), PARITY_ALWAYS, "linear-uncompressed.dng + golden-flog2-look.cube"),
    _t1("T1-F06-03", "F06", "Custom PCHIP ToneCurve matches tone-curve-v1-reference.json (RMSE <= 1e-4)", ("CABI",), PARITY_ALWAYS, "lutools/tests/fixtures/tone-curve-v1-reference.json"),
    _t1("T1-F06-04", "F06", "sony2fuji_sample_tone_curve_v2 256 samples match sony2fuji_session_render curve transform", ("CABI",), PARITY_ALWAYS, "Custom curve + ramp raster"),
    _t1("T1-F06-05", "F06", "Full CPU spatial chain on 24MP ARW stays below post-strip-mine peak RSS delta (< 450 MiB)", ("CLI",), POST_OPT_STRICT, "DSC06251.ARW (--recipe)"),

    # F07: Google Highway SIMD & 3rd-Party SIMD
    _t1("T1-F07-01", "F07", "HDR Display P3 & BT.2100 JPEG/GainMap export preserves exact color primaries (no swapped YCbCr)", ("CLI", "CABI"), PARITY_ALWAYS, "hdr/apple-legacy-macos26.jpg + hdr-display-goldens-v1.json"),
    _t1("T1-F07-02", "F07", "ICC color transform (lcms2 Display P3 <-> sRGB) matches reference pixels (max_diff <= 1)", ("CLI",), PARITY_ALWAYS, "golden-raster.png + HDR raster"),
    _t1("T1-F07-03", "F07", "Lens correction (lensfun distortion + TCA + vignetting) produces matched state and expected geometry", ("CLI",), PARITY_ALWAYS, "linear-lens.dng + lenses.xml"),
    _t1("T1-F07-04", "F07", "Highway SIMD kernels (tone/LUT/sharpen/stats) match edit-pixel-goldens-v1.json", ("CABI",), PARITY_ALWAYS, "lutools/tests/fixtures/edit-pixel-goldens-v1.json"),
    _t1("T1-F07-05", "F07", "Build/runtime capability probe confirms Highway SIMD + lcms2 FastFloat + lensfun SIMD active", ("CABI", "WIN"), POST_OPT_STRICT, "Build & runtime capability probe"),

    # F08: Remaining CPU ST Loops, HDR Copies/Locks & Mobile LibRaw
    _t1("T1-F08-01", "F08", "Geometry transform (quarter_turns=1, straighten=4.5, perspective_h=0.25) + rendered_dng produces valid readable DNG", ("CLI",), PARITY_ALWAYS, "DSC06251.ARW -> .dng -> --info"),
    _t1("T1-F08-02", "F08", "sony2fuji_diagnose_image & sony2fuji_analyze_image produce deterministic B->S->H stats", ("CABI",), PARITY_ALWAYS, "golden-raster.png / 24MP buffer"),
    _t1("T1-F08-03", "F08", "Cached HDR source preserves source immutability across repeated hdr_render_json calls", ("CABI",), PARITY_ALWAYS, "hdr/apple-legacy-macos26.jpg"),
    _t1("T1-F08-04", "F08", "HDR multi-threaded rendering + hdr_detail + image_stats + bsh_diagnostics show >= 2.0x speedup vs 1 thread", ("CABI",), POST_OPT_STRICT, "iphone12pro-12.dng (.cache/shared/proraw-hdr)"),
    _t1("T1-F08-05", "F08", "X-Trans RAF + AHD/DHT + FBDD demosaic renders cleanly with valid dimensions & color", ("CLI", "AND"), PARITY_ALWAYS, ".cache/shared/raw/*.raf + Bayer DNG FBDD"),

    # F09: Global Thread Pool Unification & Bounded Concurrency
    _t1("T1-F09-01", "F09", "Concurrent sony2fuji_process across 4 sessions (ARW + JXL-DNG + X3F + raster) succeeds with 0 errors", ("CABI",), PARITY_ALWAYS, "DSC06251.ARW, linear-jxl.dng, .X3F"),
    _t1("T1-F09-02", "F09", "Mixed concurrent decode+encode under global pool stays within bounded peak OS threads (<= 3*cpu + 8)", ("CABI",), POST_OPT_STRICT, "4-thread parallel session probe"),
    _t1("T1-F09-03", "F09", "JXL-compressed DNG (linear-jxl.dng) + X3F (normal-v1) decode & export match golden pixels", ("CLI",), PARITY_ALWAYS, "linear-jxl.dng + .X3F (.cache/shared/raw-reference)"),
    _t1("T1-F09-04", "F09", "Nested LibRaw + wavelet + encode RSS <= 2.2x single-session peak RSS & bounded threads for 2 concurrent full-res exports", ("CABI",), POST_OPT_STRICT, "32MP DSC06251.ARW"),
    _t1("T1-F09-05", "F09", "Repeated session create/render/destroy (20 cycles) leaves thread count & RSS flat", ("CABI",), PARITY_ALWAYS, "linear-uncompressed.dng"),

    # F10: GPU Guidance Fields, chromaDenoise & Unified ComputeContext
    _t1("T1-F10-01", "F10", "GPU Auto render with BasicToneV3 + dehaze + clarity + chroma_denoise=1 matches CPU Off (RMSE <= 1.5/255)", ("CABI",), PARITY_ALWAYS, "DSC06251.ARW"),
    _t1("T1-F10-02", "F10", "GPU Force with BasicToneV3 + dehaze + clarity + chroma_denoise=2 succeeds (zero CPU fallback)", ("CABI",), POST_OPT_STRICT, "DSC06251.ARW"),
    _t1("T1-F10-03", "F10", "2 concurrent GPU sessions with chromaDenoise + photoEffects execute without deadlock or serialization", ("CABI",), POST_OPT_STRICT, "bayer-demosaic.dng"),
    _t1("T1-F10-04", "F10", "sony2fuji_session_supports_fast_full_res_gpu reports 1 when guidance fields + chromaDenoise active", ("CABI",), POST_OPT_STRICT, "DSC06251.ARW"),
    _t1("T1-F10-05", "F10", "Windows D3D11 (207 WARP & 125 RTX 4090 D) GPU guidance & chromaDenoise parity matches CPU reference", ("WIN",), POST_OPT_STRICT, "remote_win cabi_probe.exe"),

    # F11: Metal Zero-Copy rawCache_ & Precompiled Shader Caches
    _t1("T1-F11-01", "F11", "Metal repeated renders on same RAW (rawCache_ hit) produce identical pixels to cold render", ("CABI",), PARITY_ALWAYS, "DSC06251.ARW"),
    _t1("T1-F11-02", "F11", "Cold Metal session create + first render latency <= 150 ms (precompiled .metallib)", ("CABI",), POST_OPT_STRICT, "Cold subprocess linear-uncompressed.dng"),
    _t1("T1-F11-03", "F11", "Metal fullResident upload RSS overhead for 24MP rawCache_ stays minimal (zero-copy page-aligned)", ("CABI",), POST_OPT_STRICT, "DSC06251.ARW ru_maxrss delta"),
    _t1("T1-F11-04", "F11", "Android GLES glProgramBinary persistent cache file created and reused across cold restarts", ("AND",), POST_OPT_STRICT, "gles-lut.sh / device GLES probe", hw_device="android"),
    _t1("T1-F11-05", "F11", "Windows D3D11 shader cache persists compiled DXBC blobs across cold process restarts", ("WIN",), PARITY_ALWAYS, "remote_win 207/125 cabi_probe.exe"),

    # F12: End-of-Pipeline GPU Geometry / Crop / Sharpen / Dither
    _t1("T1-F12-01", "F12", "GPU Auto with crop + straighten=3.2 + perspective_h=0.15 + output_sharpening=standard matches CPU Off", ("CABI",), PARITY_ALWAYS, "DSC06251.ARW"),
    _t1("T1-F12-02", "F12", "GPU Force with active geometry (crop + straighten + perspective) succeeds (SONY2FUJI_STATUS_OK)", ("CABI",), POST_OPT_STRICT, "DSC06251.ARW"),
    _t1("T1-F12-03", "F12", "GPU Force with output_sharpening=high + RGBA8 dithering succeeds matching CPU ramp stats", ("CABI",), POST_OPT_STRICT, "16-bit smooth gradient raster"),
    _t1("T1-F12-04", "F12", "sony2fuji_session_get_geometry_size returns exact expected dimensions after GPU geometry render", ("CABI",), PARITY_ALWAYS, "linear-uncompressed.dng"),
    _t1("T1-F12-05", "F12", "sony2fuji_session_supports_fast_full_res_gpu returns 1 for crop + straighten + output sharpening", ("CABI",), POST_OPT_STRICT, "DSC06251.ARW"),

    # F13: Full HDR GPU Pipeline & C5 Compute Shaders
    _t1("T1-F13-01", "F13", "HDR sony2fuji_hdr_render_json (exposure+tone+color_grading_v2+hdr_detail+look) matches golden HDR/SDR pixels", ("CABI",), PARITY_ALWAYS, "hdr/apple-legacy-macos26.jpg"),
    _t1("T1-F13-02", "F13", "CLI --capabilities --json reports hdr.backend GPU-capable and hdr.gpu_force != unsupported", ("CLI",), POST_OPT_STRICT, "--capabilities --json"),
    _t1("T1-F13-03", "F13", "HDR Force GPU render succeeds on Metal / D3D11 matching CPU HDR reference (RMSE <= 1e-3 linear)", ("CABI", "WIN"), POST_OPT_STRICT, "iphone12pro-12.dng (.cache/shared/proraw-hdr)"),
    _t1("T1-F13-04", "F13", "C5 6-level wavelet under GpuMode::Force succeeds and matches CPU C5 (RMSE <= 1.5/255)", ("CABI",), POST_OPT_STRICT, "DSC06251.ARW"),
    _t1("T1-F13-05", "F13", "HDR JPEG export (--recipe v19 --json) produces valid ISO/XMP GainMap JPEG verifiable by --info", ("CLI",), PARITY_ALWAYS, "iphone12pro-12.dng -> out_hdr.jpg"),

    # F14: AI DualDn Heterogeneous Double-Buffered Pipeline
    _t1("T1-F14-01", "F14", "sony2fuji_ai_hardware_available + prepare_ai + process succeed on Bayer ARW with DualDn model", ("CABI",), PARITY_ALWAYS, "DSC06251.ARW + .cache/shared/ai-models/..."),
    _t1("T1-F14-02", "F14", "sony2fuji_session_get_ai_backend reports GPU/ANE hardware execution for both DualDn AND isp.onnx", ("CABI",), POST_OPT_STRICT, "DSC06251.ARW"),
    _t1("T1-F14-03", "F14", "Camera RAW HDR AI (hdr_decode_camera_raw_json with AI) performs single demosaic (raw_decode_count == 1)", ("CABI",), POST_OPT_STRICT, "DSC06251.ARW"),
    _t1("T1-F14-04", "F14", "sony2fuji_session_set_ai_denoise_blend(0.5) blends cleanly without re-running AI inference (< 50 ms)", ("CABI",), PARITY_ALWAYS, "DSC06251.ARW"),
    _t1("T1-F14-05", "F14", "Mac/Win AI denoise regression gates pass cleanly", ("MAC", "WIN"), PARITY_ALWAYS, "RawLabMac/tests/dualdn-api-package.sh / Win 125"),

    # F15: Unified Persistence & Migration
    _t1("T1-F15-01", "F15", "CLI --sync-photo-edit + --save-preset round-trip v0.14.0 fields and preserve orthogonal/unknown keys", ("CLI",), PARITY_ALWAYS, "Isolated --data-dir"),
    _t1("T1-F15-02", "F15", "All 4 client persistence fixture suites pass (Shared/fixtures/edit-records-v1.json)", ("MAC", "IOS", "AND", "WIN"), PARITY_ALWAYS, "edit-records.sh / EditRecordFixtureTest"),
    _t1("T1-F15-03", "F15", "Legacy Mac camelCase edits.json (100 records) migrates automatically into unified M4 store with 0 field loss", ("CABI", "MAC"), POST_OPT_STRICT, "Synthetic legacy camelCase edits.json"),
    _t1("T1-F15-04", "F15", "Legacy Windows PascalCase edits.json & Android edits.properties (100 records each) migrate cleanly", ("CABI", "WIN", "AND"), POST_OPT_STRICT, "Synthetic PascalCase edits.json & edits.properties"),
    _t1("T1-F15-05", "F15", "Incremental single-photo write latency in 10,000-photo store stays O(1) (p95 <= 5 ms)", ("CABI", "CLI"), POST_OPT_STRICT, "10k-entry pre-populated store"),

    # F16: RawLabKit & Camera Stack Consolidation + Spec Reconciliation
    _t1("T1-F16-01", "F16", "scripts/specs/generate.py --check + adjustment-fields + decimal + transfer CI suites pass", ("SPEC",), PARITY_ALWAYS, "Shared/specs/adjustment-fields-v1.json"),
    _t1("T1-F16-02", "F16", "CLI --print-transfer --json matches CanonicalEditRecipe / AdjustmentTransfer across client model suites", ("CLI", "MAC", "WIN", "AND"), PARITY_ALWAYS, "adjustment-transfer-scenarios-v1.json"),
    _t1("T1-F16-03", "F16", "Spec reconciliation reduces divergent_fields < 60 while keeping divergence_policy untouched", ("SPEC",), POST_OPT_STRICT, "Shared/specs/adjustment-fields-v1.json"),
    _t1("T1-F16-04", "F16", "Consolidated C++ sony_ptpip protocol suite passes across core/iOS/Android", ("CABI", "IOS", "AND"), PARITY_ALWAYS, "sony2fuji_c.h sony_ptpip + camera-protocol.sh"),
    _t1("T1-F16-05", "F16", "Diagnostics redaction & AIModelPackageStore manifest verification pass across Mac/Win/CLI", ("MAC", "WIN"), PARITY_ALWAYS, "RawLabKitTests / AIDenoisePanelChecks"),

    # F17: pipeline.cpp Decomposition & Unified C ABI + Binary Params
    _t1("T1-F17-01", "F17", "Shared/fixtures/generate-abi-layout.sh diff check + test_single_param_channel.py pass 100%", ("SPEC", "WIN"), PARITY_ALWAYS, "Shared/fixtures/abi-layout-v1.json"),
    _t1("T1-F17-02", "F17", "Legacy sony2fuji_process + sony2fuji_session_render JSON + hdr_render_json remain backward-compatible", ("CABI",), PARITY_ALWAYS, "linear-uncompressed.dng"),
    _t1("T1-F17-03", "F17", "M4 unified SDR/HDR session + binary param channel renders identical pixels to canonical JSON (max_diff == 0)", ("CABI",), POST_OPT_STRICT, "DSC06251.ARW"),
    _t1("T1-F17-04", "F17", "Binary parameter apply/update overhead per frame <= 0.15 ms (zero JSON parse alloc)", ("CABI",), POST_OPT_STRICT, "120-frame parameter update loop"),
    _t1("T1-F17-05", "F17", "pipeline.cpp decomposed into cohesive subsystems (< 1000 LOC each) & ctest green", ("SPEC", "CABI"), POST_OPT_STRICT, "lutools/src/pipeline/sdr/ structure + ctest"),

    # F18: Zero-Copy Display Pass-Through & Viewport/Crop Fixes
    _t1("T1-F18-01", "F18", "Mac IOSurface + CAMetalLayer SDR pass-through & metal_stats.mm GPU histogram match CPU (RMSE <= 1/255)", ("MAC", "CABI"), POST_OPT_STRICT, "mac_probe.swift + DSC06251.ARW"),
    _t1("T1-F18-02", "F18", "Mac 1:1 inspection uses ViewportTileCache + sony2fuji_pyramid_tiles (no 60MP full-res CGImage)", ("MAC",), POST_OPT_STRICT, "mac_probe.swift + viewport-preview.sh"),
    _t1("T1-F18-03", "F18", "iOS ViewportRenderEngine level-0 tile slicing releases full-frame parent CGImage backing buffer", ("IOS",), POST_OPT_STRICT, "RawLab/tests/ui/viewing-state.sh / ViewportRenderEngine"),
    _t1("T1-F18-04", "F18", "Windows D3DImage/DXGI & Android HardwareBuffer SDR display pass-through probes pass", ("WIN", "AND"), POST_OPT_STRICT, "remote_win 125 / RawLabAndroid"),
    _t1("T1-F18-05", "F18", "Core pyramid & inspection ABI (pyramid_level0_grid, inspection_render_overlay, viewport-preview.sh) passes", ("CABI", "MAC"), PARITY_ALWAYS, "viewport-preview.sh + cabi_probe"),

    # F19: 4-Platform 3-Stage Batch Export Pipeline
    _t1("T1-F19-01", "F19", "Mac MacBatchExportRunner exports 4 RAWs cleanly with valid JPEG/PNG and journal (RawLabMac/tests/export/batch-export.sh)", ("MAC",), PARITY_ALWAYS, "4x linear-uncompressed.dng + RawLabMac/tests/export/batch-export.sh"),
    _t1("T1-F19-02", "F19", "iOS BatchExportRunner (RawLab/tests/export/batch-export.sh), Windows BatchRunner & Android BatchRunner pass model tests", ("IOS", "WIN", "AND"), PARITY_ALWAYS, "Existing batch test suites"),
    _t1("T1-F19-03", "F19", "Mac 6-photo batch export runs with 3-stage pipeline overlap (wall_time <= 0.70 * serial_sum)", ("MAC", "CABI"), POST_OPT_STRICT, "6x DSC06251.ARW copies"),
    _t1("T1-F19-04", "F19", "Windows 3-stage BatchRunner exports 6 photos faster than serial (<= 0.75 * serial)", ("WIN",), POST_OPT_STRICT, "remote_win 125/207 6x RAW"),
    _t1("T1-F19-05", "F19", "3-stage batch export peak RSS remains bounded (<= 2.2x single-photo export RSS)", ("MAC", "CABI"), POST_OPT_STRICT, "6x DSC06251.ARW"),

    # F20: Client UI State Decomposition (WPF & Apple @Observable)
    _t1("T1-F20-01", "F20", "Mac EditorModel & iOS EditorCoordinator/RawEditorViewModel pass model suites", ("MAC", "IOS"), PARITY_ALWAYS, "mac-viewing.sh / editor-coordinator.sh"),
    _t1("T1-F20-02", "F20", "Windows WPF MainWindow & WpfModel tests compile and pass interactions", ("WIN",), PARITY_ALWAYS, "dotnet test --filter Category=WpfModel"),
    _t1("T1-F20-03", "F20", "Apple EditorModel / EditorCoordinator / RawEditorViewModel adopt @Observable (0 @Published properties)", ("MAC", "IOS"), POST_OPT_STRICT, "mac_probe.swift Observation check"),
    _t1("T1-F20-04", "F20", "Mutating exposure on @Observable EditorModel does not fire observation invalidation on unrelated observers", ("MAC",), POST_OPT_STRICT, "mac_probe.swift withObservationTracking"),
    _t1("T1-F20-05", "F20", "WPF MainWindow decomposed into isolated viewmodels/controllers and passes WpfModel + UIA checks", ("WIN",), POST_OPT_STRICT, "RawLabWindows build & WpfModel suite"),
)


TIER2_CASES: tuple[TestCaseSpec, ...] = (
    # F01
    _t2("T2-F01-01", "F01", "Extreme highlights=-1.0, shadows=+1.0 + ev=-4.0..+4.0 drag stays bounded [0,255] matching Off ref", ("CABI",), PARITY_ALWAYS, "bayer-demosaic.dng"),
    _t2("T2-F01-02", "F01", "Switch processing.version 3 -> 2 -> 3 mid-session while dragging ev invalidates cache cleanly", ("CABI",), PARITY_ALWAYS, "bayer-demosaic.dng"),
    _t2("T2-F01-03", "F01", "Switch input photo (ARW -> DNG) on same session with identical highlights/shadows avoids cross-photo ghosting", ("CABI",), PARITY_ALWAYS, "DSC06251.ARW + bayer-demosaic.dng"),
    _t2("T2-F01-04", "F01", "Pass ev=NaN or ev=+100.0 rejected with SONY2FUJI_STATUS_INVALID_ARGUMENT preserving prior state", ("CABI",), PARITY_ALWAYS, "linear-uncompressed.dng"),
    _t2("T2-F01-05", "F01", "1x1 / 16x16 tiny raster with highlights=1.0, shadows=-1.0 avoids div-by-zero / OOB", ("CABI",), PARITY_ALWAYS, "Synthetic 1x1 & 16x16 raster"),

    # F02
    _t2("T2-F02-01", "F02", "sony2fuji_hdr_display_into with NaN/Inf in HDR float plane returns INVALID_ARGUMENT without crash", ("CABI",), PARITY_ALWAYS, "Synthetic NaN/Inf HDR buffer"),
    _t2("T2-F02-02", "F02", "sony2fuji_hdr_display_into with undersized output buffer (size_bytes - 1) rejected cleanly", ("CABI",), PARITY_ALWAYS, "Synthetic 4x4 HDR buffer"),
    _t2("T2-F02-03", "F02", "Out-of-half-float range pixels (> 65504.0) in HDR display mapping returns PROCESSING_ERROR", ("CABI", "AND"), PARITY_ALWAYS, "Synthetic >65504 HDR buffer"),
    _t2("T2-F02-04", "F02", "rowCount=0 or firstRow + rowCount > height rejected with INVALID_ARGUMENT / IllegalArgumentException", ("AND", "CABI"), PARITY_ALWAYS, "Host JNI / cabi_probe"),
    _t2("T2-F02-05", "F02", "Rapid 20-frame HDR slider drag on Android native bridge leaks 0 HardwareBuffer/Bitmap refs", ("AND",), POST_OPT_STRICT, "RawLabAndroid HDR bridge", hw_device="android"),

    # F03
    _t2("T2-F03-01", "F03", "sony2fuji_analyze_image on 0x0 or null buffer.data returns INVALID_ARGUMENT leaving bins untouched", ("CABI",), PARITY_ALWAYS, "Null/0x0 buffer"),
    _t2("T2-F03-02", "F03", "Pure black (0,0,0) & pure white (255,255,255) pixels with mask!=nullptr yield exact counts & alpha=255", ("CABI",), PARITY_ALWAYS, "Synthetic 8x8 black/white buffer"),
    _t2("T2-F03-03", "F03", "Mac originalCache / geometryReferenceCache render path never allocates clipping mask", ("MAC",), POST_OPT_STRICT, "mac_probe.swift"),
    _t2("T2-F03-04", "F03", "Toggle Mac clipping overlay OFF -> ON -> OFF allocates mask only while ON", ("MAC",), POST_OPT_STRICT, "mac_probe.swift"),
    _t2("T2-F03-05", "F03", "Odd-width (17x13) BGRA8 buffer with padded stride_bytes > width*4 respects stride without reading padding", ("CABI",), PARITY_ALWAYS, "Synthetic padded 17x13 BGRA8"),

    # F04
    _t2("T2-F04-01", "F04", "GpuMode::Force on unsupported CPU-only path returns UNSUPPORTED (never silently fakes GPU success)", ("CABI",), PARITY_ALWAYS, "bayer-demosaic.dng with Force on CPU-only feature"),
    _t2("T2-F04-02", "F04", "GpuMode::Auto falls back cleanly to CPU when GPU path unsupported (fallback_reason != NONE)", ("CABI",), PARITY_ALWAYS, "bayer-demosaic.dng"),
    _t2("T2-F04-03", "F04", "MCP render_preview with malformed JSON / missing input / path traversal rejected while persistent worker survives", ("MCP",), POST_OPT_STRICT, "MCP spy + invalid tool calls"),
    _t2("T2-F04-04", "F04", "MCP client cancels in-flight render_preview mid-execution without publishing partial output; worker recovers", ("MCP",), PARITY_ALWAYS, "MCP cancel + DSC06251.ARW"),
    _t2("T2-F04-05", "F04", "MCP with --enable-gui-sync disabled rejects save_preset / sync_photo_edit cleanly", ("MCP",), PARITY_ALWAYS, "MCP read-only mode"),

    # F05
    _t2("T2-F05-01", "F05", "Image smaller than C5 512x512 tile (64x48 & 511x511) has exact tile boundary handling, zero seams", ("CABI",), PARITY_ALWAYS, "Synthetic 64x48 & 511x511"),
    _t2("T2-F05-02", "F05", "Non-multiple tile dimensions (1025x769) with C5 wavelet strength=1.0 stitches cleanly", ("CABI",), PARITY_ALWAYS, "Synthetic 1025x769"),
    _t2("T2-F05-03", "F05", "Wavelet luma/chroma strength=0.0 bypasses cleanly vs negative -0.1 returns INVALID_ARGUMENT", ("CABI",), PARITY_ALWAYS, "linear-uncompressed.dng"),
    _t2("T2-F05-04", "F05", "C5 wavelet on 16-bit / ARM64 Legacy extreme dark/noisy synthetic frame produces zero NaNs or overflow", ("CABI",), PARITY_ALWAYS, "Synthetic dark noisy 16-bit frame"),
    _t2("T2-F05-05", "F05", "Cancellation callback firing mid-C5-tile returns CANCELLED with empty output buffer", ("CABI",), PARITY_ALWAYS, "DSC06251.ARW + cancel callback"),

    # F06
    _t2("T2-F06-01", "F06", "ToneCurve with duplicate X, decreasing X, or count=34 rejected with INVALID_ARGUMENT retaining prior curve", ("CABI",), PARITY_ALWAYS, "Invalid tone curve configs"),
    _t2("T2-F06-02", "F06", "ToneCurve v2 free endpoints y0=0.1, y1=0.9 + apply_to_luminosity=true matches sample_tone_curve_v2", ("CABI",), PARITY_ALWAYS, "Ramp raster + tone_curve_v2"),
    _t2("T2-F06-03", "F06", "Non-sRGB LUT (F-Log2 / ACEScg) on 1xN / Nx1 strip-mined dimensions matches reference (max_diff <= 1)", ("CABI",), PARITY_ALWAYS, "1x64 & 64x1 ramp + golden-flog2-look.cube"),
    _t2("T2-F06-04", "F06", "dehaze=-1/+1, clarity=-1/+1 extremes keep strip-mined spatial halos bounded in [0,255]", ("CABI",), PARITY_ALWAYS, "bayer-demosaic.dng"),
    _t2("T2-F06-05", "F06", "Corrupt / truncated .cube LUT file in CLI --lut or recipe fails with io_error/processing_error", ("CLI",), PARITY_ALWAYS, "Corrupt .cube file"),

    # F07
    _t2("T2-F07-01", "F07", "libultrahdr export with extreme content_headroom=8.0 and Display P3 base preserves GainMap bounds", ("CABI",), PARITY_ALWAYS, "hdr/apple-legacy-macos26.jpg"),
    _t2("T2-F07-02", "F07", "Unaligned image widths (1, 3, 7, 15, 17, 31) across Highway SIMD tail loops match padded pixels", ("CABI",), PARITY_ALWAYS, "Synthetic unaligned rasters"),
    _t2("T2-F07-03", "F07", "lensfun with missing/unknown lens or invalid XML database returns graceful no_database/no_lens", ("CLI",), PARITY_ALWAYS, "linear-lens.dng + missing XML"),
    _t2("T2-F07-04", "F07", "lcms2 profile conversion on out-of-gamut super-saturated colors clamps smoothly with zero NaNs", ("CABI",), PARITY_ALWAYS, "Out-of-gamut synthetic raster"),
    _t2("T2-F07-05", "F07", "Mixed sRGB + AdobeRGB + ACEScg .rlook/.cube contracts preserve sony2fuji_lut_color_state accurately", ("CABI",), PARITY_ALWAYS, "lutools/tests/fixtures/*.cube + *.rlook"),

    # F08
    _t2("T2-F08-01", "F08", "Sub-pixel tiny crop [0.99,0.99,1.0,1.0] + quarter_turns=3 produces >=1x1; invalid crop x1<=x0 rejected", ("CLI", "CABI"), PARITY_ALWAYS, "bayer-demosaic.dng"),
    _t2("T2-F08-02", "F08", "rendered_dng export with odd dimensions + active perspective produces valid DNG readable by --info", ("CLI",), PARITY_ALWAYS, "bayer-demosaic.dng"),
    _t2("T2-F08-03", "F08", "HDR render_json with invalid/null source or mismatched struct_size returns INVALID_ARGUMENT", ("CABI",), PARITY_ALWAYS, "hdr_diagnostic_v1 check"),
    _t2("T2-F08-04", "F08", "Corrupt/truncated X3F and corrupt Bayer ARW with FBDD=2 return IO_ERROR/UNSUPPORTED without crash", ("CLI",), PARITY_ALWAYS, "Truncated X3F & ARW bytes"),
    _t2("T2-F08-05", "F08", "Non-Bayer (raster / X3F) input with FBDD=1 returns SONY2FUJI_STATUS_UNSUPPORTED (never silent no-op)", ("CABI",), PARITY_ALWAYS, "golden-raster.png + FBDD=1"),

    # F09
    _t2("T2-F09-01", "F09", "Concurrent cancellation on 1 of 4 running sessions under global pool cancels only target session", ("CABI",), PARITY_ALWAYS, "4-thread concurrent sessions"),
    _t2("T2-F09-02", "F09", "Constrained thread budget (RAWLAB_MAX_THREADS=1) vs default yields identical pixels (max_diff == 0)", ("CABI",), POST_OPT_STRICT, "DSC06251.ARW"),
    _t2("T2-F09-03", "F09", "Concurrent X3F + JXL-DNG + HEIF export from read-only shared source keeps source SHA-256 unchanged", ("CABI",), PARITY_ALWAYS, "linear-jxl.dng + .X3F"),
    _t2("T2-F09-04", "F09", "Huge long_edge=65535 on 200MP ceiling cleanly returns INVALID_ARGUMENT / OUT_OF_MEMORY without abort", ("CLI",), PARITY_ALWAYS, "linear-uncompressed.dng"),
    _t2("T2-F09-05", "F09", "Rapid create/cancel/destroy storm (50 cycles across 4 threads) completes with zero deadlock/hang", ("CABI",), PARITY_ALWAYS, "bayer-demosaic.dng"),

    # F10
    _t2("T2-F10-01", "F10", "chroma_denoise=3 (out of range 0..2) rejected with INVALID_ARGUMENT", ("CABI",), PARITY_ALWAYS, "Invalid chroma_denoise"),
    _t2("T2-F10-02", "F10", "Extreme dehaze=+1.0 + clarity=-1.0 + highlights=-1.0 on GPU produces zero NaN/Inf artifacts", ("CABI",), PARITY_ALWAYS, "bayer-demosaic.dng"),
    _t2("T2-F10-03", "F10", "GPU Force with DisplayBuffer + chroma_denoise=2 on odd-stride input succeeds cleanly post-opt", ("CABI",), POST_OPT_STRICT, "Odd-stride DisplayBuffer"),
    _t2("T2-F10-04", "F10", "Windows WARP software D3D11 (--profile 207) handles GPU guidance & denoise without TDR/crash", ("WIN",), PARITY_ALWAYS, "remote_win 207 cabi_probe.exe"),
    _t2("T2-F10-05", "F10", "Switching GPU Off -> Auto -> Force -> Off on a reused session rebuilds/releases GPU resources cleanly", ("CABI",), PARITY_ALWAYS, "bayer-demosaic.dng"),

    # F11
    _t2("T2-F11-01", "F11", "Non-page-aligned DisplayBuffer (odd stride, unaligned ptr) falls back safely without SIGBUS/SIGSEGV", ("CABI",), PARITY_ALWAYS, "Unaligned offset+1 DisplayBuffer"),
    _t2("T2-F11-02", "F11", "Corrupt / stale / read-only shader cache directory gracefully falls back to source recompile", ("CABI", "WIN", "AND"), POST_OPT_STRICT, "Read-only shader cache dir"),
    _t2("T2-F11-03", "F11", "Alternating 2 different RAW files (A -> B -> A) on Metal fullResident invalidates cache on source change", ("CABI",), PARITY_ALWAYS, "DSC06251.ARW + bayer-demosaic.dng"),
    _t2("T2-F11-04", "F11", "Missing .metallib fallback path / macOS 14+ fast-math executes without NaN artifacts", ("CABI",), PARITY_ALWAYS, "DSC06251.ARW"),
    _t2("T2-F11-05", "F11", "100MB DNG (17fea9f7...dng) Metal upload/release cycle x3 leaks 0 memory after session destroy", ("CABI",), PARITY_ALWAYS, ".cache/shared/raw/17fea9f7...dng"),

    # F12
    _t2("T2-F12-01", "F12", "Out-of-bounds crop (crop_width=0, crop_x=1.5) or perspective=2.0 rejected with INVALID_ARGUMENT", ("CABI",), PARITY_ALWAYS, "Invalid geometry configs"),
    _t2("T2-F12-02", "F12", "Crop margin 1e-6 Float rounding tolerance: x1=1.0000005 accepted & clamped; 1.01 rejected", ("CABI",), PARITY_ALWAYS, "linear-uncompressed.dng"),
    _t2("T2-F12-03", "F12", "All 4 quarter_turns (0..3) + flip_h + flip_v under GPU Force match CPU Off dimensions & pixels", ("CABI",), POST_OPT_STRICT, "bayer-demosaic.dng"),
    _t2("T2-F12-04", "F12", "output_sharpening=99 invalid enum in recipe rejected with INVALID_ARGUMENT", ("CABI",), PARITY_ALWAYS, "Invalid JSON recipe"),
    _t2("T2-F12-05", "F12", "1x1 cropped output with GPU dithering enabled produces no OOB write or zero-dimension crash", ("CABI",), PARITY_ALWAYS, "bayer-demosaic.dng tiny crop"),

    # F13
    _t2("T2-F13-01", "F13", "Non-HDR SDR JPEG passed to sony2fuji_hdr_probe returns error with reason == SONY2FUJI_HDR_REASON_NOT_HDR", ("CABI",), PARITY_ALWAYS, "SDR JPEG"),
    _t2("T2-F13-02", "F13", "peak_limit_ev=0.0 vs 0.5 clamps headroom cleanly; -1.0 rejected with INVALID_ARGUMENT", ("CABI", "CLI"), PARITY_ALWAYS, "hdr/apple-legacy-macos26.jpg"),
    _t2("T2-F13-03", "F13", "HDR export overwrite guard (output == input or output == recipe) rejected cleanly leaving input untouched", ("CLI",), PARITY_ALWAYS, "hdr/apple-legacy-macos26.jpg"),
    _t2("T2-F13-04", "F13", "HDR Force GPU with invalid edit_state_json fails cleanly with diagnostic without corrupting session", ("CABI",), PARITY_ALWAYS, "hdr/apple-legacy-macos26.jpg"),
    _t2("T2-F13-05", "F13", "C5 compute shader on non-power-of-two 1921x1083 image (GpuMode::Force) matches CPU C5 (RMSE <= 1.5/255)", ("CABI",), POST_OPT_STRICT, "Synthetic 1921x1083 RGB buffer"),

    # F14
    _t2("T2-F14-01", "F14", "AI Denoise prepare_ai with missing/corrupt model files returns AI_NOT_READY/IO_ERROR (no CPU neural fallback)", ("CABI",), PARITY_ALWAYS, "Empty/corrupt model dir"),
    _t2("T2-F14-02", "F14", "sony2fuji_process with AI enabled BEFORE prepare_ai returns SONY2FUJI_STATUS_AI_NOT_READY", ("CABI",), PARITY_ALWAYS, "DSC06251.ARW"),
    _t2("T2-F14-03", "F14", "Cancel mid-prepare_ai via cancellation callback returns CANCELLED without publishing .scenecache", ("CABI",), PARITY_ALWAYS, "DSC06251.ARW + cancel callback"),
    _t2("T2-F14-04", "F14", "Non-Bayer / X3F / Raster input with AI Denoise enabled returns UNSUPPORTED cleanly", ("CABI",), PARITY_ALWAYS, "golden-raster.png / .X3F"),
    _t2("T2-F14-05", "F14", "ai_denoise_blend out of [0.0, 1.0] (-0.1, 1.5, NaN) returns INVALID_ARGUMENT", ("CABI",), PARITY_ALWAYS, "Invalid blend values"),

    # F15
    _t2("T2-F15-01", "F15", "Corrupt JSON / truncated edits.json rejected cleanly without wiping valid records", ("CLI", "MAC", "WIN", "AND"), PARITY_ALWAYS, "Corrupt edits.json"),
    _t2("T2-F15-02", "F15", "Concurrent writers (2 sony2fuji --sync-photo-edit processes) preserve both records under OS file lock", ("CLI",), PARITY_ALWAYS, "Parallel --sync-photo-edit"),
    _t2("T2-F15-03", "F15", "Migration of store containing unknown future keys & -0.0 & dormant hdr preserves all fields", ("CABI", "CLI"), POST_OPT_STRICT, "Synthetic legacy edits.json"),
    _t2("T2-F15-04", "F15", "Read-only / permission-denied data_dir during sync_photo_edit returns output_io_error (exit 6) cleanly", ("CLI",), PARITY_ALWAYS, "chmod 0555 data_dir"),
    _t2("T2-F15-05", "F15", "Re-run migration when unified store already exists is idempotent and does not clobber newer edits", ("CABI",), POST_OPT_STRICT, "Dual legacy + unified store"),

    # F16
    _t2("T2-F16-01", "F16", "test_adjustment_fields_spec.py negative guard verifies divergence_policy untouched (max_divergent_fields == 60)", ("SPEC",), PARITY_ALWAYS, "scripts/ci/test_adjustment_fields_spec.py"),
    _t2("T2-F16-02", "F16", "Transfer payload with out-of-range looks.strength=2.5 or light.contrast=999 rejected uniformly", ("CLI", "MAC", "WIN", "AND"), PARITY_ALWAYS, "Out-of-range transfer JSON"),
    _t2("T2-F16-03", "F16", "Diagnostics redaction scrubs user home paths & IP addresses from exported diagnostic bundle", ("MAC", "WIN"), PARITY_ALWAYS, "RawLabKitTests redaction"),
    _t2("T2-F16-04", "F16", "Malformed PTP/IP packet lengths / truncated 0x9209 property buffers return error without OOB read", ("CABI", "AND"), PARITY_ALWAYS, "sony2fuji_sony_ptpip_parse_*"),
    _t2("T2-F16-05", "F16", "AIModelPackageStore tampered SHA-256 manifest entry rejected before loading model", ("MAC", "WIN"), PARITY_ALWAYS, "RawLabKitTests / AIDenoisePanelChecks"),

    # F17
    _t2("T2-F17-01", "F17", "sony2fuji_request / sony2fuji_hdr_render_options_v1 with wrong version or struct_size returns INVALID_ARGUMENT", ("CABI",), PARITY_ALWAYS, "Bad struct version/size"),
    _t2("T2-F17-02", "F17", "sony2fuji_apply_params with malformed JSON / unknown strict key retains previous committed state atomically", ("CABI",), PARITY_ALWAYS, "Malformed recipe JSON"),
    _t2("T2-F17-03", "F17", "Binary parameter channel with invalid field tag, truncated payload, or NaN rejected atomically", ("CABI",), POST_OPT_STRICT, "Malformed binary param packet"),
    _t2("T2-F17-04", "F17", "Unified session switching SDR -> HDR -> SDR on same handle maintains clean cache/state isolation", ("CABI",), POST_OPT_STRICT, "DSC06251.ARW + iphone12pro-12.dng"),
    _t2("T2-F17-05", "F17", "test_single_param_channel.py ensures production clients do not call frozen sony2fuji_session_set_*", ("SPEC",), PARITY_ALWAYS, "scripts/ci/test_single_param_channel.py"),

    # F18
    _t2("T2-F18-01", "F18", "Viewport ROI out of [0,1] or inverted (x1 <= x0) rejected cleanly with INVALID_ARGUMENT", ("CABI",), PARITY_ALWAYS, "Invalid sony2fuji_viewport_roi"),
    _t2("T2-F18-02", "F18", "Rapid photo switching (20 photos) under Mac/Win display cache evicts previous surface/tile caches", ("MAC", "WIN"), POST_OPT_STRICT, "mac_probe.swift / Win probe"),
    _t2("T2-F18-03", "F18", "Zooming 100% -> 400% -> Fit on Mac ViewportTileCache stays strictly under byteBudget", ("MAC",), POST_OPT_STRICT, "mac_probe.swift ViewportTileCache"),
    _t2("T2-F18-04", "F18", "iOS level-0 tile slicing with out-of-bounds or 0x0 crop handles clamping without parent buffer pin", ("IOS",), POST_OPT_STRICT, "RawLab/tests/ui/viewing-state.sh"),
    _t2("T2-F18-05", "F18", "sony2fuji_detail_overlay_covers boundary zoom threshold check across 0.99x vs 1.0x", ("CABI",), PARITY_ALWAYS, "cabi_probe pyramid/detail"),

    # F19
    _t2("T2-F19-01", "F19", "Batch export cancel mid-flight halts remaining items cleanly with valid completed outputs & zero .tmp files", ("MAC", "WIN", "IOS", "AND"), PARITY_ALWAYS, "Mac BatchExportModel / batch-cancellation.sh"),
    _t2("T2-F19-02", "F19", "Batch containing 1 corrupt RAW among valid RAWs records failure in journal while others succeed", ("MAC", "WIN", "AND"), PARITY_ALWAYS, "Corrupt + valid RAW batch"),
    _t2("T2-F19-03", "F19", "Resume interrupted batch job from persisted journal skips completed items without duplicate overwrite", ("MAC", "WIN"), PARITY_ALWAYS, "MacBatchJournal resume"),
    _t2("T2-F19-04", "F19", "Read-only output directory during 3-stage encode+write fails cleanly and drains decode/GPU workers without deadlock", ("MAC", "WIN"), POST_OPT_STRICT, "Read-only batch output dir"),
    _t2("T2-F19-05", "F19", "20-item batch export with AI/HDR/JXL mix stays bounded (<= global_budget) with zero OOM", ("MAC", "WIN"), POST_OPT_STRICT, "20-item mixed batch"),

    # F20
    _t2("T2-F20-01", "F20", "Rapid 100-tick slider updates + photo switch + cancel in Mac EditorModel prevents stale async commit", ("MAC",), PARITY_ALWAYS, "mac_probe.swift / mac-viewing.sh"),
    _t2("T2-F20-02", "F20", "iOS EditorCoordinator preserves uncommitted drafts, anchors, and tool modes across transitions", ("IOS",), PARITY_ALWAYS, "RawLab/tests/editing/editor-coordinator.sh"),
    _t2("T2-F20-03", "F20", "Windows MainWindow viewmodels handle null/empty workspace & missing photo gracefully", ("WIN",), PARITY_ALWAYS, "WpfModel + UnhandledExceptionWindowChecks"),
    _t2("T2-F20-04", "F20", "High-frequency @Observable mutations maintain thread-safe main-actor publication without crashes", ("MAC",), POST_OPT_STRICT, "mac_probe.swift @Observable concurrency"),
    _t2("T2-F20-05", "F20", "Reset all adjustments returns all @Observable / WPF VM properties to reset-scenarios-v1.json defaults", ("MAC", "IOS", "WIN"), PARITY_ALWAYS, "Shared/fixtures/reset-scenarios-v1.json"),
)


TIER3_CASES: tuple[TestCaseSpec, ...] = tuple(
    TestCaseSpec(
        id=f"T3-{idx:02d}",
        tier=3,
        feature=pair[0],
        title=f"Pairwise {pair[0]} x {pair[1]}: {desc}",
        channels=channels,
        phase_policy=policy,
        oracle=oracle,
        suite_file="suite_tier3_pairwise.py",
    )
    for idx, (pair, desc, channels, policy, oracle) in enumerate(
        [
            (("F01", "F10"), "basicToneFieldCache_ hit during EV drag + GPU guidance/chromaDenoise", ("CABI",), POST_OPT_STRICT, "DSC06251.ARW"),
            (("F01", "F17"), "60-frame EV/WB drag via binary param channel with highlights/shadows", ("CABI",), POST_OPT_STRICT, "DSC06251.ARW"),
            (("F01", "F03"), "Mac EditorModel EV drag with clipping overlay OFF vs ON", ("MAC",), POST_OPT_STRICT, "mac_probe.swift"),
            (("F02", "F13"), "Android HDR GPU pipeline + direct Bitmap/HardwareBuffer output", ("AND",), POST_OPT_STRICT, "RawLabAndroid"),
            (("F04", "F10"), "CLI Auto + MCP persistent worker with chromaDenoise + clarity + dehaze", ("MCP", "CLI"), POST_OPT_STRICT, "DSC06251.ARW"),
            (("F04", "F15"), "MCP --enable-gui-sync persistent worker sync_photo_edit + save_preset + render_preview", ("MCP",), POST_OPT_STRICT, "linear-uncompressed.dng"),
            (("F05", "F09"), "C5 wavelet parallel tiles across 4 concurrent photos under global pool", ("CABI",), POST_OPT_STRICT, "4x RAW"),
            (("F05", "F13"), "C5 6-level wavelet compute shaders (Force) vs CPU parallel C5", ("CABI",), POST_OPT_STRICT, "DSC06251.ARW"),
            (("F06", "F07"), "Strip-mined CPU chain + ToneCurve 1D LUT + Highway + lensfun SIMD", ("CABI",), PARITY_ALWAYS, "DSC06251.ARW"),
            (("F06", "F12"), "GPU end-of-pipeline geometry + sharpen + dither vs CPU strip-mined chain", ("CABI",), POST_OPT_STRICT, "DSC06251.ARW"),
            (("F07", "F13"), "HDR GPU pipeline + libultrahdr Display P3 / BT.2100 GainMap JPEG export", ("CLI", "CABI"), POST_OPT_STRICT, "iphone12pro-12.dng"),
            (("F08", "F09"), "Concurrent rendered_dng + bsh_diagnostics + JXL-DNG under global pool", ("CABI",), POST_OPT_STRICT, "linear-jxl.dng"),
            (("F08", "F14"), "Camera RAW HDR AI single demosaic + lock-free parallel hdr_rendering", ("CABI",), POST_OPT_STRICT, "DSC06251.ARW"),
            (("F10", "F11"), "Metal rawCache_ BytesNoCopy + .metallib + GPU guidance/chromaDenoise", ("CABI",), POST_OPT_STRICT, "DSC06251.ARW"),
            (("F11", "F12"), "Metal rawCache_ zero-copy + GPU geometry/crop/sharpen/dither", ("CABI",), POST_OPT_STRICT, "DSC06251.ARW"),
            (("F11", "F18"), "Metal fullResident -> IOSurface + CAMetalLayer + metal_stats GPU histogram", ("MAC",), POST_OPT_STRICT, "mac_probe.swift"),
            (("F12", "F18"), "Mac 1:1 ViewportTileCache + active crop/straighten/perspective", ("MAC", "CABI"), POST_OPT_STRICT, "mac_probe.swift"),
            (("F13", "F14"), "Camera RAW HDR AI (isp.onnx GPU + DualDn) into HDR GPU pipeline", ("CABI",), POST_OPT_STRICT, "DSC06251.ARW"),
            (("F14", "F19"), "3-stage batch export over 4 RAWs with AI DualDn enabled", ("MAC", "WIN"), POST_OPT_STRICT, "4x DSC06251.ARW"),
            (("F15", "F16"), "Legacy 3-format persistence migration + reconciled AdjustmentTransfer round-trip", ("CLI", "MAC", "WIN", "AND"), POST_OPT_STRICT, "Synthetic 3-format stores"),
            (("F15", "F19"), "3-stage batch export updating journal + 1000-photo unified store under lock", ("MAC", "WIN"), POST_OPT_STRICT, "1k-photo store + batch"),
            (("F16", "F17"), "Reconciled adjustment-fields-v1.json mapped through unified session + binary params", ("CABI", "SPEC"), POST_OPT_STRICT, "adjustment-fields-v1.json"),
            (("F18", "F20"), "Mac @Observable EditorModel driving IOSurface + CAMetalLayer + GPU histogram", ("MAC",), POST_OPT_STRICT, "mac_probe.swift"),
            (("F19", "F20"), "Windows decomposed MainWindow/Batch controller + 3-stage BatchRunner", ("WIN",), POST_OPT_STRICT, "remote_win"),
        ],
        start=1,
    )
)


TIER4_CASES: tuple[TestCaseSpec, ...] = tuple(
    TestCaseSpec(
        id=f"T4-{idx:02d}",
        tier=4,
        feature=lead_feature,
        title=desc,
        channels=channels,
        phase_policy=policy,
        oracle=oracle,
        suite_file="suite_tier4_workloads.py",
        hw_device=hw,
    )
    for idx, (lead_feature, desc, channels, policy, oracle, hw) in enumerate(
        [
            ("F01", "60-120 Hz Interactive RAW Editing Drag Session (F1,F4,F10,F11,F12,F17,F18,F20)", ("CABI", "MAC", "WIN"), POST_OPT_STRICT, "DSC06251.ARW", None),
            ("F05", "Full Creative SDR Development & Multi-Format Export (F4,F5,F6,F7,F8,F10,F12)", ("CLI",), PARITY_ALWAYS, "DSC06251.ARW -> JPEG/PNG/DNG", None),
            ("F13", "End-to-End HDR + AI DualDn Camera RAW Pipeline (F7,F8,F9,F13,F14,F17)", ("CABI", "CLI"), POST_OPT_STRICT, "DSC06251.ARW + iphone12pro-12.dng", None),
            ("F19", "Multi-Photo 3-Stage Batch Export (Mac + Windows)", ("MAC", "WIN"), POST_OPT_STRICT, "12 mixed RAW/raster", None),
            ("F04", "MCP AI Agent Photo-Editing & GUI-Sync Session (F4,F6,F15,F16,F17)", ("MCP",), POST_OPT_STRICT, "DSC06251.ARW", None),
            ("F15", "Cross-Platform Persistence Migration & Transfer Round-Trip (F15,F16)", ("CLI", "MAC", "WIN", "AND"), POST_OPT_STRICT, "500x3 legacy records", None),
            ("F18", "Mac 1:1 Inspection Loupe + Zero-Copy Display + Overlays (F3,F11,F16,F18,F20)", ("MAC",), POST_OPT_STRICT, "60MP/100MB DNG", None),
            ("F10", "Windows Hardware D3D11 + DirectML (125) vs WARP (207)", ("WIN",), POST_OPT_STRICT, "remote_win 207 & 125", None),
            ("F02", "Android Host + NDK + HDR Native + Camera JNI Workflow", ("AND",), POST_OPT_STRICT, "RawLabAndroid + optional adb", "android"),
            ("F20", "iOS Simulator + Core/RawLabKit + Viewport Tile Workflow", ("IOS",), POST_OPT_STRICT, "apple-models.sh ios + xcodebuild", None),
            ("F09", "Sigma X3F (normal-v1 + legacy) & JXL-DNG Mixed Library Stress", ("CLI", "CABI"), POST_OPT_STRICT, "5x X3F + 5x JXL-DNG", None),
            ("F16", "Full CI Contract & Regression Shield Gate", ("SPEC", "WIN"), PARITY_ALWAYS, "pytest + generate.py + ctest inventory", None),
        ],
        start=1,
    )
)


ALL_CASES: tuple[TestCaseSpec, ...] = TIER1_CASES + TIER2_CASES + TIER3_CASES + TIER4_CASES
CASE_BY_ID: dict[str, TestCaseSpec] = {c.id: c for c in ALL_CASES}
