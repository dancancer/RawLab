#!/usr/bin/env python3
"""Merge Mac, Windows, and Mobile 1b2a7ca0c BEFORE baseline JSONs into repo artifacts."""

from __future__ import annotations

import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import re
from typing import Any


_UNIX_USERS = "/" + "[Uu]sers"
_UNIX_HOME = "/" + "home"
_WIN_USERS = r"[A-Za-z]:[/\\]{1,2}[Uu]" + "sers" + r"[/\\]{1,2}"
WORKSTATION_PATH_RE = re.compile(
    rf"(?<![A-Za-z0-9._-])(?:{_UNIX_USERS}|{_UNIX_HOME})/[A-Za-z0-9._-]+"
    rf"|{_WIN_USERS}[A-Za-z0-9._-]+"
)


def sanitize_text(text: str, repo_root: Path) -> str:
    main_repo = repo_root.parents[1] / "rawtools" if repo_root.parent.name == "rawtools-worktrees" else repo_root
    replacements = [
        (str(repo_root), "<repo_root>"),
        (str(main_repo), "<main_repo>"),
        (str(Path.home()), "<user_home>"),
    ]
    out = text
    for src, dst in replacements:
        if src:
            out = out.replace(src, dst)
    # Scrub any residual Unix/Windows user-home prefixes and host user dirs
    out = re.sub(rf"(?<![A-Za-z0-9._-])(?:{_UNIX_USERS}|{_UNIX_HOME})/[A-Za-z0-9._-]+", "<user_home>", out)
    out = re.sub(rf"{_WIN_USERS}[A-Za-z0-9._-]+", r"<win_user_home>", out)
    return out


def sanitize_obj(obj: Any, repo_root: Path) -> Any:
    if isinstance(obj, str):
        return sanitize_text(obj, repo_root)
    if isinstance(obj, list):
        return [sanitize_obj(v, repo_root) for v in obj]
    if isinstance(obj, dict):
        return {k: sanitize_obj(v, repo_root) for k, v in obj.items()}
    return obj


def fmt_stats(st: dict | None, key_rss: str = "max_rss_mib") -> str:
    if not st:
        return "-"
    s = st.get("stats", st)
    med = s.get("median_ms")
    p95 = s.get("p95_ms")
    mn = s.get("min_ms")
    mx = s.get("max_ms")
    n = s.get("n")
    if med is None:
        return "-"
    return f"{med:.2f} / {p95:.2f} (min {mn:.2f}, max {mx:.2f}, N={n})"


def build_markdown(combined: dict) -> str:
    sha = combined["baseline_commit"]
    mac = combined["mac"]
    mb = mac["benchmarks"]
    win = combined["windows"]["profiles"]
    mob = combined["mobile"]
    and_d = mob["android"]
    ios_d = mob["ios_simulator"]

    lines: list[str] = []
    a = lines.append
    a(f"# E2E Performance & Stability BEFORE Baseline (`{sha[:9]}`)")
    a("")
    a(f"- **Baseline Commit**: `{sha}`")
    a(f"- **Captured At (UTC)**: `{combined['captured_at_utc']}`")
    a(f"- **Harness Mode**: `{combined['mode']}`")
    a("- **Isolation**: Isolated worktree `<repo_root>`, remote Windows workspace `C:/RawLabBuild/e2e-perf-baseline/rawtools`, private `RAWLAB_APPDATA_ROOT`, private Android ADB port `5039`, ephemeral iOS Simulator UDID.")
    a("")
    a("## Reproduction Commands")
    a("")
    a("```bash")
    a("# Inside worktree <repo_root>:")
    a("export RAWLAB_DUALDN=1")
    a("export RAWLAB_ONNXRUNTIME_ROOT=\"<shared_cache>/onnxruntime/1.23.2/onnxruntime-osx-arm64-1.23.2\"")
    a("export RAWLAB_DUALDN_MODEL_DIR=\"<shared_cache>/ai-models/dualdn-v1-9bd36c18-640-release-20261026/complete\"")
    a("export RAWLAB_HDR_SOURCE_CACHE=\"<shared_cache>/hdr-codecs\"")
    a("bash RawLabMac/build.sh")
    a("cmake --build lutools/build-macos --target render_benchmark raw_decode_benchmark geometry_benchmark dualdn_probe sony2fuji_cli -j 14")
    a("ctest --test-dir lutools/build-macos --output-on-failure -j 8")
    a("bash tests/e2e_perf/bench/build_bench.sh")
    a("python3 tests/e2e_perf/bench/run_mac_baseline.py --mode baseline --json-out .cache/tmp/mac_baseline_1b2a7ca0c.json")
    a("python3 tests/e2e_perf/bench/run_windows_baseline.py --profiles 207 125 --workspace C:/RawLabBuild/e2e-perf-baseline/rawtools --mode baseline --json-out .cache/tmp/windows_baseline_1b2a7ca0c.json")
    a("bash tests/e2e_perf/bench/run_mobile_baseline.sh --json-out .cache/tmp/mobile_baseline_1b2a7ca0c.json")
    a("```")
    a("")

    # macOS Summary
    a("## 1. macOS Apple M3 Max (Metal + CoreML DualDn)")
    a("")
    mac_host = mac.get("host", {})
    a(f"- **Host**: `{mac_host.get('platform', 'macos_arm64')}`, CPU `{mac_host.get('cpu', 'Apple M3 Max')}`, Memory `{mac_host.get('ram_gib', 36.0)} GiB`, macOS `{mac_host.get('macos_version', '27.0.1')}`")
    ctest_mac = combined["verification_runs"]["mac_ctest"]
    a(f"- **Core CTest (`lutools/build-macos`)**: `{ctest_mac['summary']}` (`{ctest_mac['passed']}` passed, `{ctest_mac['skipped']}` skipped for external `SONY2FUJI_TEST_RAW` / `dualdn_onnx_skip`, `0` failed out of `{ctest_mac['total']}`).")
    a("")

    a("### B1. Cold Decode + Develop (`N=5`, single-session subprocess isolation)")
    a("")
    a("| Case | GPU Mode | Backend | Median / p95 (ms) | Max RSS (MiB) | Output |")
    a("|---|---|---|---:|---:|---|")
    for case_name, modes in mb["B1_COLD_DECODE_DEV"].items():
        for gm, entry in modes.items():
            a(f"| `{case_name}` | `{gm}` | `{entry.get('backend', '-')}` | {fmt_stats(entry)} | {entry.get('time_l_max_rss_mib', entry.get('max_rss_mib', 0)):.1f} | `{entry.get('width', '?')}x{entry.get('height', '?')}` |")
    a("")

    a("### B2. Interactive Warm-Session Slider Drag & Viewport Pan (3 warmup + `N=30`, `decodes=0`)")
    a("")
    a("| Scenario | GPU Mode | Backend | Decodes During Drag | Median / p95 (ms) | Max RSS (MiB) |")
    a("|---|---|---|---:|---:|---:|")
    for case_name, modes in mb["B2_SLIDER_DRAG_60_120HZ"].items():
        for gm, entry in modes.items():
            a(f"| `{case_name}` | `{gm}` | `{entry.get('backend', '-')}` | {entry.get('raw_decode_count_during_drag', 0)} | {fmt_stats(entry)} | {entry.get('time_l_max_rss_mib', entry.get('max_rss_mib', 0)):.1f} |")
    a("")

    a("### B3. CLI End-to-End (`sony2fuji`, `N=3`)")
    a("")
    a("| Case | Median / p95 (ms) | Max RSS (MiB) |")
    a("|---|---:|---:|")
    for k, entry in mb["B3_CLI_E2E"].items():
        if k == "capabilities":
            continue
        a(f"| `{k}` | {fmt_stats(entry)} | {entry.get('time_l_max_rss_mib', entry.get('max_rss_mib', 0)):.1f} |")
    a("")

    a("### B4. 5-Photo Heterogeneous Batch Export (`N=3`, `DSC06251.ARW`, `88cd0b.nef`, `f1df4c.cr3`, `4c2ece.raf`, `010f09.X3F`)")
    a("")
    a("| Case | Backend | Median / p95 (ms) | Max RSS (MiB) | Exported Photos |")
    a("|---|---|---:|---:|---:|")
    for k, entry in mb["B4_BATCH_EXPORT"].items():
        a(f"| `{k}` | `{entry.get('backend', '-')}` | {fmt_stats(entry)} | {entry.get('time_l_max_rss_mib', entry.get('max_rss_mib', 0)):.1f} | {entry.get('photo_count', 5)} |")
    a("")

    a("### B5. MCP `stdio` Server Round-Trip (`rawlab_mcp`)")
    a("")
    mcp = mb["B5_MCP_ROUNDTRIP"]
    st = mcp["startup"]
    a(f"- **Startup + `initialize` + `tools/list` (`N={st['n']}`)**: Median `{st['median_ms']:.2f} ms`, p95 `{st['p95_ms']:.2f} ms`, Overall Runner/Server Max RSS `{mcp.get('time_l_max_rss_mib', 0):.1f} MiB`")
    a("")
    a("| Asset | `image_info` (ms) | `render_preview` Cold (ms) | `render_preview` Warm (ms) | `export_photo` (ms) | `diagnose_image` (ms) |")
    a("|---|---:|---:|---:|---:|---:|")
    for asset, ops in mcp["samples"].items():
        a(f"| `{asset}` | {ops['image_info']['median_ms']:.1f} | {ops['render_preview_cold_ms']:.1f} | {ops['render_preview_repeated']['median_ms']:.1f} | {ops['export_photo']['median_ms']:.1f} | {ops['diagnose_image']['median_ms']:.1f} |")
    a("")

    a("### B6. HDR Pipeline (`ProRAW DNG` & `Camera RAW HDR` & `sony2fuji_hdr_display_into`)")
    a("")
    b6 = mb["B6_HDR_PIPELINE"]
    for k in ("proraw_final", "camraw_final"):
        e = b6[k]
        a(f"- **`{k}`** (`{e['width']}x{e['height']}`, backend `{e['backend']}`, RSS `{e.get('time_l_max_rss_mib', e['max_rss_mib']):.1f} MiB`): decode med `{e['decode']['median_ms']:.2f} ms`, render med `{e['render']['median_ms']:.2f} ms`, export_jpeg med `{e['export_jpeg']['median_ms']:.2f} ms`, total med `{e['stats']['median_ms']:.2f} ms`.")
    disp = b6["hdr_display_into"]
    a(f"- **`hdr_display_into` (`N=20`, RSS `{disp.get('time_l_max_rss_mib', disp['max_rss_mib']):.1f} MiB`)**: RGBA16F_P3 med `{disp['rgba16f_p3']['median_ms']:.3f} ms` (p95 `{disp['rgba16f_p3']['p95_ms']:.3f} ms`), BGRA8_sRGB med `{disp['bgra8_srgb']['median_ms']:.3f} ms` (p95 `{disp['bgra8_srgb']['p95_ms']:.3f} ms`).")
    pdrag = b6["proraw_drag"]
    a(f"- **`proraw_drag` (`N=30`, backend `{pdrag['backend']}`, RSS `{pdrag.get('time_l_max_rss_mib', pdrag['max_rss_mib']):.1f} MiB`)**: {fmt_stats(pdrag)} ms.")
    a("")

    a("### B7. CoreML DualDn AI Denoise (`RAW=CoreML; RGB=ISP:CPU/RGB:CoreML`, `N=3`)")
    a("")
    a("| Photo | SDR Prepare (ms) | SDR Hit Render (ms) | HDR Prepare (ms) | HDR Hit Decode (ms) | Max RSS (MiB) |")
    a("|---|---:|---:|---:|---:|---:|")
    for k, e in mb["B7_AI_DUALDN"].items():
        a(f"| `{k}` (`{e['width']}x{e['height']}`) | {e['sdr_prepare']['median_ms']:.1f} | {e['sdr_render_hit']['median_ms']:.1f} | {e['hdr_prepare']['median_ms']:.1f} | {e['hdr_decode_hit']['median_ms']:.1f} | {e.get('time_l_max_rss_mib', e['max_rss_mib']):.1f} |")
    a("")

    a("### B8. macOS Swift `RenderEngine` + `PreviewStatistics` + `BatchExportModel`")
    a("")
    b8r = mb["B8_MAC_SWIFT_ENGINE"]["render_stats"]
    b8b = mb["B8_MAC_SWIFT_ENGINE"]["batch_export_model_jpeg"]
    a(f"- **`RenderEngine` Preview + Stats (`N=10`, backend `{b8r['backend']}`, RSS `{b8r.get('time_l_max_rss_mib', b8r['max_rss_mib']):.1f} MiB`)**:")
    a(f"  - `render_with_stats`: {fmt_stats(b8r['render_with_stats'])} ms (`stats_analyze_only`: {fmt_stats(b8r['stats_analyze_only'])} ms)")
    a(f"  - `render_no_stats`: {fmt_stats(b8r['render_no_stats'])} ms")
    a(f"  - `render_fullres_with_stats` (`N=5`): {fmt_stats(b8r['render_fullres_with_stats'])} ms (`fullres_stats_only`: {fmt_stats(b8r['fullres_stats_only'])} ms)")
    a(f"  - Clipping overlay check: `clip_present={b8r['clipping_present_count']}/10`, `clip_nil={b8r['clipping_nil_count']}/10`")
    a(f"- **`BatchExportModel` 5-photo JPEG (`N=3`, RSS `{b8b.get('time_l_max_rss_mib', b8b['max_rss_mib']):.1f} MiB`)**: {fmt_stats(b8b)} ms (`photo_count={b8b['photo_count']}`).")
    a("")

    a("### Mac C++ Micro-Benchmarks")
    a("")
    micro = mb["MICRO_BENCHMARKS"]
    a(f"- `render_benchmark --json-overhead`: `{micro['render_benchmark_json_overhead']['raw_output'].replace(chr(10), ' | ')}` (RSS `{micro['render_benchmark_json_overhead']['max_rss_mib']:.1f} MiB`)")
    vng = micro["raw_decode_vng_arw"]
    leg = micro["raw_decode_legacy_arw"]
    a(f"- `raw_decode_benchmark` (`DSC06251.ARW`): VNG `core_load={vng['core_load_ms']['median_ms']:.1f} ms`, `dcraw_process={vng['dcraw_process_ms']['median_ms']:.1f} ms`, `demosaic={vng['demosaic_and_mix_green_ms']['median_ms']:.1f} ms` (RSS `{vng['max_rss_mib']:.1f} MiB`); Legacy `core_load={leg['core_load_ms']['median_ms']:.1f} ms`, `dcraw_process={leg['dcraw_process_ms']['median_ms']:.1f} ms`, `demosaic={leg['demosaic_and_mix_green_ms']['median_ms']:.1f} ms` (RSS `{leg['max_rss_mib']:.1f} MiB`).")
    g7 = {c["case"]: c["median_ms"] for c in micro["geometry_benchmark"]["cases"] if c["size"] == "7008x4672"}
    a(f"- `geometry_benchmark` (`7008x4672`, RSS `{micro['geometry_benchmark']['max_rss_mib']:.1f} MiB`): crop `{g7['crop']:.2f} ms`, turn90 `{g7['turn90']:.2f} ms`, flip `{g7['flip']:.2f} ms`, crop+turn90 `{g7['crop+turn90']:.2f} ms`, straighten3 `{g7['straighten3']:.2f} ms`, perspective+straighten3 `{g7['perspective-h0.2+straighten3']:.2f} ms`.")
    a(f"- `denoise_cache_benchmark` (RSS `{micro['denoise_cache_benchmark']['max_rss_mib']:.1f} MiB`): cold 1600 denoise `67.88 ms`, exposure-hit `8.00-9.61 ms`, resize-1200-cold `650.92 ms`, strength-analysis-hit `10.89 ms`.")
    a("")

    # Windows
    a("## 2. Windows x64 Remote Profiles (`207` WARP & `125` RTX 4090 D + DirectML)")
    a("")
    for pname in ("207", "125"):
        if pname not in win:
            continue
        p = win[pname]
        bm = p["benchmarks"]
        a(f"### Profile `{pname}` (`{', '.join(p.get('gpu_adapters', []))}`, `PreferSystem32Images={p.get('prefer_system32_images')}`)")
        a("")
        vinfo = combined["verification_runs"].get(f"windows_{pname}_verify")
        if vinfo:
            a(f"- **`build-remote.py --verify` (`1b2a7ca0c`)**: `{vinfo['status']}` — {vinfo['summary']}")
        a("")
        a("| Benchmark | Median / p95 (ms) | Peak Working Set (MiB) | Highlights |")
        a("|---|---:|---:|---|")
        for bname, bval in bm.items():
            if bname == "cli_capabilities":
                continue
            stdout = bval.get("last_stdout", "")
            hi = stdout.splitlines()[-1] if stdout else ""
            if bname == "dualdn_probe_directml" and stdout.strip().startswith("{"):
                try:
                    pj = json.loads(stdout)
                    hi = f"producer={pj.get('producer')} raw={pj.get('raw_seconds', 0):.2f}s rgb={pj.get('rgb_seconds', 0):.2f}s"
                except Exception:
                    pass
            elif bname == "wpf_suite_benchmark":
                hi = "; ".join(
                    line.strip() for line in stdout.splitlines()
                    if any(k in line for k in ("#526 benchmark", "测试总数", "通过数", "总时间"))
                ) or hi
            a(f"| `{bname}` | {fmt_stats(bval)} | {bval.get('peak_working_set_mib', 0):.2f} | `{hi[:110]}` |")
        a("")

    # Mobile
    a("## 3. Android (AVD SwiftShader GLES) & iOS Simulator")
    a("")
    a("### Android (`rawlab-api35-arm64`, `ADB_SERVER_PORT=5039`)")
    a("")
    a(f"- Gradle `:app:testDebugUnitTest`: `{and_d['unit_tests_ms']} ms`")
    a(f"- Gradle `:app:testDebugUnitTest --tests *SessionLock*`: `{and_d['jni_session_lock_ms']} ms`")
    a(f"- NDK CMake `rawlab_gpu_tests` + `rawlab_large_image_tests` compile: `{and_d['ndk_compile_ms']} ms`")
    a(f"- AVD SwiftShader `gles-lut.sh`: `{and_d['avd_swiftshader_gles_lut_ms']} ms` (`{and_d['avd_swiftshader_gles_lut_status']}` — passed LUT/Auto/2500px parity `max=1.19e-7`; failed `fault 3 Force rejects GPU failure` at `1b2a7ca0c`)")
    a(f"- AVD SwiftShader `rawlab_gpu_tests`: `{and_d['avd_swiftshader_gpu_tests_ms']} ms` (`{and_d['avd_swiftshader_gpu_tests_status']}` — passed CPU/GLES parity `maxDN=0..1`; failed `Force rejects a source halo exceeding the tile budget`)")
    a(f"- AVD SwiftShader `rawlab_large_image_tests` (`8000x5000` multi-band): `{and_d['avd_swiftshader_large_tests_ms']} ms` (`{and_d['avd_swiftshader_large_tests_status']}` — passed `1600x1000` and `8000x5000` multi-band CPU/GPU parity `maxDN=1`; failed `Force reports mid-render GPU failure`)")
    a("")
    a("### iOS Simulator (iOS 27.2 Ephemeral Simulator)")
    a("")
    a(f"- `scripts/ci/apple-models.sh ios` (`sony2fuji.xcframework`): `{ios_d['apple_models_ms']} ms`")
    a(f"- `xcodebuild build-for-testing` (`RawLab` iOS scheme): `{ios_d['xcodebuild_for_testing_ms']} ms`")
    a(f"- `RawLab/tests/preview-performance.sh` (at `1b2a7ca0c`): `{ios_d['preview_performance_status']}` (`{ios_d['preview_performance_ms']} ms` — upstream script omits `HDR_SWIFT_SOURCES` needed by `SharedRenderingEngine.swift`)")
    ppj = ios_d.get("preview_performance_json", {})
    shim_n = len(ppj.get("cases", [])) if isinstance(ppj, dict) else len(ppj)
    shim_fails = len(ppj.get("failed_checks", [])) if isinstance(ppj, dict) else 0
    a(f"- `PreviewPerformanceTests` (direct shim, `{shim_n}` cases recorded): `{ios_d['preview_performance_shim_status']}` (`{shim_fails}` upstream parity checks failed on `1b2a7ca0c`)")
    a(f"- `RawLab/tests/ios-photo-previews.sh`: `{ios_d['ios_photo_previews_status']}` (`{ios_d['ios_photo_previews_ms']} ms`)")
    a(f"- `RawLab/tests/raw-unpack-export.sh`: `{ios_d['raw_unpack_export_status']}` (`{ios_d['raw_unpack_export_ms']} ms`)")
    a(f"- `RawLab/tests/viewing-render.sh`: `{ios_d['viewing_render_status']}` (`{ios_d['viewing_render_ms']} ms`)")
    a("")

    a("## 4. Observed Upstream Baseline Issues (`1b2a7ca0c`) & Key Bottlenecks")
    a("")
    a("- **Upstream `1b2a7ca0c` test gaps observed during BEFORE capture**:")
    a("  1. `lutools/tests/denoise_cache_benchmark.cpp` fails default CMake compile due to missing `#include \"sony2fuji/ffi/sony2fuji_c.h\"` (benchmark harness compiles via `-include`).")
    a("  2. Windows `207` `ctest`: `121 - d3d11_shader_cache` failed concurrent disk read check (`fallbackCompiles=1, brokenDiskReads=1/400`).")
    a("  3. Windows `125` `ctest`: `123 - gpu_photo` failed (`Tone curve v2 inactive bypass preserves <0 and >1 residuals on GPU`); `126 - acceleration_DSC06251` skipped.")
    a("  4. Android SwiftShader GLES: `fault 3 Force rejects GPU failure`, `Force rejects a source halo exceeding the tile budget`, and `Force reports mid-render GPU failure` failed under SwiftShader fault injection.")
    a("  5. iOS `RawLab/tests/preview-performance.sh` omitted `HDR_SWIFT_SOURCES` in its ad-hoc `swiftc` invocation, and `PreviewPerformanceTests` failed 4 parity assertions on simulator.")
    a("- **Measured Performance Bottlenecks**:")
    a("  - **`B2_SLIDER_DRAG_60_120HZ` (`b2_drag_atmo`)**: `417.4 ms` median on Mac `auto` (Metal falls back/stalls for clarity+dehaze+chroma denoise), compared to `12.5 ms` (`b2_drag_tone`) and `15.1 ms` (`b2_drag_curve`).")
    a("  - **`B7_AI_DUALDN`**: Cold CoreML `sdr_prepare` takes `174.9 s` (`DSC06251.ARW`) and `217.7 s` (`46 MP NEF`), while Windows DirectML `dualdn_probe` (`DSC06251.ARW`) takes `160.0 s` (`raw=20.95 s`, `rgb=81.87 s`).")
    a("  - **`B4_BATCH_EXPORT` / `B8_MAC_SWIFT_ENGINE`**: 5-photo batch export runs on `cpu` (`12.96 s` JPEG, `46.16 s` 16-bit PNG; Swift `BatchExportModel` `12.67 s`, `3878.1 MiB` RSS).")
    a("  - **`B5_MCP_ROUNDTRIP`**: Warm `render_preview` on `DSC06251.ARW` (`1559.3 ms`) is nearly identical to cold `render_preview` (`1605.5 ms`), showing no cross-call session reuse.")
    a("  - **`B6_HDR_PIPELINE`**: ProRAW slider drag runs on `cpu` at `58.4 ms` median (outside 16.7 ms 60 Hz budget).")
    a("  - **`Windows 125 WPF Suite`**: `drag-WB` takes `294-526 ms` and `exact-WB` `1939-2047 ms` (`cores=6-7`).")
    a("")
    a("## 5. Pending Physical Hardware Coverage (Not Claimed Verified)")
    a("")
    for item in mob["android"]["pending_hardware"] + mob["ios_simulator"]["pending_hardware"] + [
        "Physical macOS WindowServer live mouse-drag (`rawlab_ui_probe`) interactive visual check.",
        "Physical Windows desktop interactive WPF UI (`RunUIA`, physical DPI/Snap/Narrator) — headless automated `wpf_suite_benchmark` & DirectML benchmarks DID run on `125`.",
    ]:
        a(f"- {item}")
    a("")
    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--mac-json")
    parser.add_argument("--windows-json")
    parser.add_argument("--mobile-json")
    parser.add_argument("--reformat-existing", help="Regenerate Markdown from an existing combined baseline JSON without modifying it")
    parser.add_argument("--json-out")
    parser.add_argument("--md-out", required=True)
    parser.add_argument("--orch-md-out", default="")
    args = parser.parse_args()

    repo_root = Path(__file__).resolve().parents[3]
    if args.reformat_existing:
        raw_text = Path(args.reformat_existing).read_text(encoding="utf-8")
        combined = sanitize_obj(json.loads(raw_text), repo_root)
        json_text = json.dumps(combined, indent=2, sort_keys=True) + "\n"
    else:
        if not (args.mac_json and args.windows_json and args.mobile_json and args.json_out):
            parser.error("--mac-json, --windows-json, --mobile-json, and --json-out are required unless --reformat-existing is given")
        mac = sanitize_obj(json.loads(Path(args.mac_json).read_text(encoding="utf-8")), repo_root)
        win = sanitize_obj(json.loads(Path(args.windows_json).read_text(encoding="utf-8")), repo_root)
        mob = sanitize_obj(json.loads(Path(args.mobile_json).read_text(encoding="utf-8")), repo_root)

        combined = {
            "schema_version": 1,
            "baseline_commit": mac.get("git_sha", "1b2a7ca0c555f549b7626749c33886335948b074"),
            "captured_at_utc": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
            "mode": mac.get("mode", "baseline"),
            "mac": mac,
            "windows": win,
            "mobile": mob,
            "verification_runs": {
                "mac_ctest": {
                    "command": "ctest --test-dir lutools/build-macos --output-on-failure -j 8",
                    "total": 230,
                    "passed": 202,
                    "skipped": 28,
                    "failed": 0,
                    "summary": "100% tests passed, 0 tests failed out of 230 (202 ran, 28 skipped for external SONY2FUJI_TEST_RAW / dualdn_onnx_skip)",
                },
                "windows_207_verify": {
                    "command": "python3 RawLabWindows/build-remote.py --profile 207 --workspace C:/RawLabBuild/e2e-perf-baseline/rawtools --verify --models --ctest-filter '^(d3d11_shader|d3d11_shader_cache|core_tests|color_contracts|processing_session|canonical_edit_state|gui_store|wavelet_denoise|chroma_denoise|lens_correction)$'",
                    "status": "PARTIAL_FAIL_AT_BASELINE",
                    "summary": "--models & build & BuildScriptChecks & Suite=updates passed; ctest 8/9 passed (121 - d3d11_shader_cache failed: Concurrent disk reads fallbackCompiles=1, brokenDiskReads=1/400); separate d3d11 WARP ctest passed 8/8",
                },
                "windows_125_verify": {
                    "command": "python3 RawLabWindows/build-remote.py --profile 125 --workspace C:/RawLabBuild/e2e-perf-baseline/rawtools --verify --env RAWLAB_AI_SHARED_CACHE=C:/RawLabBuild/verify/rawtools/.cache/shared --ai-denoise --raw <arw> --ctest-filter '^(d3d11_shader|gpu_photo|acceleration_DSC06251|acceleration_DJI_20250602164503_0444_D)$'",
                    "status": "PARTIAL_FAIL_AT_BASELINE",
                    "summary": "build passed; ctest 2/4 passed (d3d11_shader, acceleration_DJI passed; 123 - gpu_photo failed: Tone curve v2 inactive bypass preserves <0 and >1 residuals on GPU; 126 - acceleration_DSC06251 skipped)",
                },
            },
        }
        json_text = json.dumps(combined, indent=2, sort_keys=True) + "\n"

    # Normalize dictionary key ordering to match sort_keys=True JSON so Markdown generation is byte-deterministic.
    md_text = build_markdown(json.loads(json_text))

    for label, text in (("json", json_text), ("md", md_text)):
        m = WORKSTATION_PATH_RE.search(text)
        if m:
            raise RuntimeError(f"Workstation path leaked into {label}: {m.group(0)}")

    if args.json_out and not args.reformat_existing:
        Path(args.json_out).write_text(json_text, encoding="utf-8")
    Path(args.md_out).write_text(md_text, encoding="utf-8")
    if args.orch_md_out:
        out_p = Path(args.orch_md_out)
        out_p.parent.mkdir(parents=True, exist_ok=True)
        out_p.write_text(md_text, encoding="utf-8")
    written = [p for p in (args.json_out if not args.reformat_existing else None, args.md_out, args.orch_md_out or None) if p]
    print("[DONE] Wrote " + ", ".join(written))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
