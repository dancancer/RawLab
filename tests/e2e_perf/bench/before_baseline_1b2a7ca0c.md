# E2E Performance & Stability BEFORE Baseline (`1b2a7ca0c`)

- **Baseline Commit**: `1b2a7ca0c555f549b7626749c33886335948b074`
- **Captured At (UTC)**: `2026-12-03T05:05:33Z`
- **Harness Mode**: `baseline`
- **Isolation**: Isolated worktree `<repo_root>`, remote Windows workspace `C:/RawLabBuild/e2e-perf-baseline/rawtools`, private `RAWLAB_APPDATA_ROOT`, private Android ADB port `5039`, ephemeral iOS Simulator UDID.

## Reproduction Commands

```bash
# Inside worktree <repo_root>:
export RAWLAB_DUALDN=1
export RAWLAB_ONNXRUNTIME_ROOT="<shared_cache>/onnxruntime/1.23.2/onnxruntime-osx-arm64-1.23.2"
export RAWLAB_DUALDN_MODEL_DIR="<shared_cache>/ai-models/dualdn-v1-9bd36c18-640-release-20261026/complete"
export RAWLAB_HDR_SOURCE_CACHE="<shared_cache>/hdr-codecs"
bash RawLabMac/build.sh
cmake --build lutools/build-macos --target render_benchmark raw_decode_benchmark geometry_benchmark dualdn_probe sony2fuji_cli -j 14
ctest --test-dir lutools/build-macos --output-on-failure -j 8
bash tests/e2e_perf/bench/build_bench.sh
python3 tests/e2e_perf/bench/run_mac_baseline.py --mode baseline --json-out .cache/tmp/mac_baseline_1b2a7ca0c.json
python3 tests/e2e_perf/bench/run_windows_baseline.py --profiles 207 125 --workspace C:/RawLabBuild/e2e-perf-baseline/rawtools --mode baseline --json-out .cache/tmp/windows_baseline_1b2a7ca0c.json
bash tests/e2e_perf/bench/run_mobile_baseline.sh --json-out .cache/tmp/mobile_baseline_1b2a7ca0c.json
```

## 1. macOS Apple M3 Max (Metal + CoreML DualDn)

- **Host**: `macos_arm64`, CPU `Apple M3 Max`, Memory `36.0 GiB`, macOS `27.0.1`
- **Core CTest (`lutools/build-macos`)**: `100% tests passed, 0 tests failed out of 230 (202 ran, 28 skipped for external SONY2FUJI_TEST_RAW / dualdn_onnx_skip)` (`202` passed, `28` skipped for external `SONY2FUJI_TEST_RAW` / `dualdn_onnx_skip`, `0` failed out of `230`).

### B1. Cold Decode + Develop (`N=5`, single-session subprocess isolation)

| Case | GPU Mode | Backend | Median / p95 (ms) | Max RSS (MiB) | Output |
|---|---|---|---:|---:|---|
| `arw_33mp_final` | `auto` | `metal` | 1852.62 / 1895.10 (min 1762.50, max 1895.10, N=3) | 1782.6 | `4672x7008` |
| `arw_33mp_final` | `force` | `metal` | 1832.60 / 2069.92 (min 1823.91, max 2069.92, N=3) | 1783.1 | `4672x7008` |
| `arw_33mp_final` | `off` | `cpu` | 2127.36 / 2195.81 (min 2100.64, max 2195.81, N=3) | 890.2 | `4672x7008` |
| `arw_33mp_preview2048` | `auto` | `metal` | 1846.57 / 1881.45 (min 1774.21, max 1881.45, N=5) | 1026.8 | `1365x2048` |
| `arw_33mp_preview2048` | `force` | `metal` | 1812.86 / 1906.56 (min 1721.39, max 1906.56, N=5) | 1020.4 | `1365x2048` |
| `arw_33mp_preview2048` | `off` | `cpu` | 2119.30 / 2231.31 (min 2077.77, max 2231.31, N=5) | 1182.6 | `1365x2048` |
| `arw_73mp_preview2048` | `auto` | `metal` | 3234.76 / 3412.67 (min 3226.05, max 3412.67, N=3) | 1754.7 | `2048x1365` |
| `arw_73mp_preview2048` | `force` | `metal` | 3232.37 / 3325.57 (min 3218.89, max 3325.57, N=3) | 1758.1 | `2048x1365` |
| `arw_73mp_preview2048` | `off` | `cpu` | 4152.08 / 4167.76 (min 4049.35, max 4167.76, N=3) | 2283.2 | `2048x1365` |
| `dng_60mp_preview2048` | `auto` | `metal` | 3386.53 / 3542.39 (min 3354.19, max 3542.39, N=3) | 1609.1 | `2048x1363` |
| `dng_60mp_preview2048` | `force` | `metal` | 3248.76 / 3390.96 (min 3225.51, max 3390.96, N=3) | 1603.5 | `2048x1363` |
| `dng_60mp_preview2048` | `off` | `cpu` | 3901.10 / 3959.06 (min 3881.70, max 3959.06, N=3) | 2078.5 | `2048x1363` |
| `raf_40mp_xtrans_preview2048` | `auto` | `metal` | 4758.64 / 5242.89 (min 4748.24, max 5242.89, N=3) | 1839.0 | `2048x1365` |
| `raf_40mp_xtrans_preview2048` | `force` | `metal` | 4982.52 / 5582.72 (min 4712.91, max 5582.72, N=3) | 1838.1 | `2048x1365` |
| `raf_40mp_xtrans_preview2048` | `off` | `cpu` | 5316.39 / 5971.90 (min 5191.76, max 5971.90, N=3) | 2037.8 | `2048x1365` |
| `raster_gold_preview` | `auto` | `metal` | 5.24 / 56.07 (min 4.76, max 56.07, N=5) | 49.4 | `32x24` |
| `raster_gold_preview` | `off` | `cpu` | 4.21 / 16.32 (min 4.12, max 16.32, N=5) | 33.7 | `32x24` |
| `x3f_5mp_preview2048` | `auto` | `cpu` | 983.03 / 1008.07 (min 964.12, max 1008.07, N=5) | 561.0 | `2048x1365` |
| `x3f_5mp_preview2048` | `off` | `cpu` | 952.45 / 1026.94 (min 947.14, max 1026.94, N=5) | 560.8 | `2048x1365` |

### B2. Interactive Warm-Session Slider Drag & Viewport Pan (3 warmup + `N=30`, `decodes=0`)

| Scenario | GPU Mode | Backend | Decodes During Drag | Median / p95 (ms) | Max RSS (MiB) |
|---|---|---|---:|---:|---:|
| `b2_drag_atmo` | `auto` | `metal` | 0 | 417.41 / 434.82 (min 393.94, max 466.47, N=30) | 1014.1 |
| `b2_drag_atmo` | `off` | `cpu` | 0 | 464.39 / 471.18 (min 448.51, max 474.25, N=30) | 902.6 |
| `b2_drag_curve` | `auto` | `metal` | 0 | 15.09 / 17.68 (min 13.25, max 17.71, N=30) | 562.1 |
| `b2_drag_curve` | `off` | `cpu` | 0 | 45.11 / 48.51 (min 41.93, max 49.01, N=30) | 451.2 |
| `b2_drag_tone` | `auto` | `metal` | 0 | 12.55 / 14.18 (min 11.35, max 14.40, N=30) | 443.7 |
| `b2_drag_tone` | `off` | `cpu` | 0 | 40.45 / 42.31 (min 38.82, max 51.81, N=30) | 372.3 |
| `b2_roi_pan` | `auto` | `metal` | 0 | 22.00 / 23.65 (min 20.53, max 24.03, N=30) | 923.7 |
| `b2_roi_pan` | `off` | `cpu` | 0 | 36.74 / 38.98 (min 34.81, max 39.06, N=30) | 832.8 |

### B3. CLI End-to-End (`sony2fuji`, `N=3`)

| Case | Median / p95 (ms) | Max RSS (MiB) |
|---|---:|---:|
| `legacy_arw_lut_jpeg` | 1176.72 / 1194.16 (min 1176.28, max 1194.16, N=3) | 877.1 |
| `recipe_v14_hdr_proraw` | 2500.37 / 2619.88 (min 2462.43, max 2619.88, N=3) | 521.0 |
| `recipe_v5_sdr_arw` | 1672.19 / 1682.51 (min 1667.02, max 1682.51, N=3) | 853.3 |
| `recipe_v7_x3f` | 996.23 / 1037.94 (min 995.53, max 1037.94, N=3) | 542.7 |

### B4. 5-Photo Heterogeneous Batch Export (`N=3`, `DSC06251.ARW`, `88cd0b.nef`, `f1df4c.cr3`, `4c2ece.raf`, `010f09.X3F`)

| Case | Backend | Median / p95 (ms) | Max RSS (MiB) | Exported Photos |
|---|---|---:|---:|---:|
| `jpeg_auto` | `cpu` | 12960.46 / 13556.67 (min 12536.36, max 13556.67, N=3) | 3568.4 | 5 |
| `jpeg_off` | `cpu` | 13690.86 / 15156.22 (min 13305.64, max 15156.22, N=3) | 2167.4 | 5 |
| `png16_auto` | `cpu` | 46156.79 / 46303.44 (min 46104.54, max 46303.44, N=3) | 2704.7 | 5 |

### B5. MCP `stdio` Server Round-Trip (`rawlab_mcp`)

- **Startup + `initialize` + `tools/list` (`N=3`)**: Median `345.93 ms`, p95 `366.86 ms`, Overall Runner/Server Max RSS `844.1 MiB`

| Asset | `image_info` (ms) | `render_preview` Cold (ms) | `render_preview` Warm (ms) | `export_photo` (ms) | `diagnose_image` (ms) |
|---|---:|---:|---:|---:|---:|
| `DJI_20250602164503_0444_D.DNG` | 18.7 | 660.8 | 669.0 | 363.2 | 299.8 |
| `DSC06251.ARW` | 19.9 | 1605.5 | 1559.3 | 1491.0 | 1244.9 |

### B6. HDR Pipeline (`ProRAW DNG` & `Camera RAW HDR` & `sony2fuji_hdr_display_into`)

- **`proraw_final`** (`3024x4032`, backend `cpu`, RSS `1502.5 MiB`): decode med `1650.69 ms`, render med `205.74 ms`, export_jpeg med `277.60 ms`, total med `2134.04 ms`.
- **`camraw_final`** (`4672x7008`, backend `cpu`, RSS `3430.0 MiB`): decode med `706.45 ms`, render med `559.81 ms`, export_jpeg med `642.65 ms`, total med `1926.02 ms`.
- **`hdr_display_into` (`N=20`, RSS `210.8 MiB`)**: RGBA16F_P3 med `2.020 ms` (p95 `2.115 ms`), BGRA8_sRGB med `1.941 ms` (p95 `2.017 ms`).
- **`proraw_drag` (`N=30`, backend `cpu`, RSS `192.3 MiB`)**: 58.44 / 63.63 (min 56.50, max 67.32, N=30) ms.

### B7. CoreML DualDn AI Denoise (`RAW=CoreML; RGB=ISP:CPU/RGB:CoreML`, `N=3`)

| Photo | SDR Prepare (ms) | SDR Hit Render (ms) | HDR Prepare (ms) | HDR Hit Decode (ms) | Max RSS (MiB) |
|---|---:|---:|---:|---:|---:|
| `arw_33mp` (`4672x7008`) | 174871.4 | 2389.0 | 56187.4 | 1220.0 | 2295.8 |
| `nef_46mp` (`8256x5504`) | 217692.2 | 2707.5 | 61828.9 | 1188.2 | 2800.8 |

### B8. macOS Swift `RenderEngine` + `PreviewStatistics` + `BatchExportModel`

- **`RenderEngine` Preview + Stats (`N=10`, backend `metal`, RSS `2084.6 MiB`)**:
  - `render_with_stats`: 68.32 / 72.92 (min 64.41, max 72.92, N=10) ms (`stats_analyze_only`: 3.25 / 3.38 (min 3.10, max 3.38, N=10) ms)
  - `render_no_stats`: 47.56 / 50.80 (min 43.88, max 50.80, N=10) ms
  - `render_fullres_with_stats` (`N=5`): 1258.20 / 1280.00 (min 173.27, max 1280.00, N=5) ms (`fullres_stats_only`: 42.72 / 52.51 (min 41.63, max 52.51, N=5) ms)
  - Clipping overlay check: `clip_present=10/10`, `clip_nil=0/10`
- **`BatchExportModel` 5-photo JPEG (`N=3`, RSS `3878.1 MiB`)**: 12673.68 / 23440.07 (min 9142.03, max 23440.07, N=3) ms (`photo_count=5`).

### Mac C++ Micro-Benchmarks

- `render_benchmark --json-overhead`: `ADR D3 CanonicalEditState JSON overhead (2000 iters): |   SDR parse+apply: 25.4863 us/call (50.9725 ms total) |   HDR parse+opts:  16.911 us/call (33.8219 ms total) |   Legacy struct:   0.0022915 us/call (0.004583 ms total)` (RSS `13.4 MiB`)
- `raw_decode_benchmark` (`DSC06251.ARW`): VNG `core_load=381.2 ms`, `dcraw_process=892.0 ms`, `demosaic=622.0 ms` (RSS `735.2 MiB`); Legacy `core_load=362.2 ms`, `dcraw_process=259.4 ms`, `demosaic=95.7 ms` (RSS `803.5 MiB`).
- `geometry_benchmark` (`7008x4672`, RSS `1444.6 MiB`): crop `6.96 ms`, turn90 `47.52 ms`, flip `19.19 ms`, crop+turn90 `32.21 ms`, straighten3 `24.61 ms`, perspective+straighten3 `22.00 ms`.
- `denoise_cache_benchmark` (RSS `1263.1 MiB`): cold 1600 denoise `67.88 ms`, exposure-hit `8.00-9.61 ms`, resize-1200-cold `650.92 ms`, strength-analysis-hit `10.89 ms`.

## 2. Windows x64 Remote Profiles (`207` WARP & `125` RTX 4090 D + DirectML)

### Profile `207` (`Microsoft Basic Display Adapter`, `PreferSystem32Images=False`)

- **`build-remote.py --verify` (`1b2a7ca0c`)**: `PARTIAL_FAIL_AT_BASELINE` — --models & build & BuildScriptChecks & Suite=updates passed; ctest 8/9 passed (121 - d3d11_shader_cache failed: Concurrent disk reads fallbackCompiles=1, brokenDiskReads=1/400); separate d3d11 WARP ctest passed 8/8

| Benchmark | Median / p95 (ms) | Peak Working Set (MiB) | Highlights |
|---|---:|---:|---|
| `d3d11_warp_ctest` | 78325.52 / 78325.52 (min 78325.52, max 78325.52, N=1) | 11.32 | `Total Test time (real) =  78.29 sec` |
| `geometry_benchmark` | 9419.09 / 9419.09 (min 9419.09, max 9419.09, N=1) | 1130.18 | `7008x4672,perspective-h0.2+straighten3,128.370,114.219,135.117,5.633` |
| `raw_decode_benchmark_legacy` | 20935.04 / 20935.04 (min 20935.04, max 20935.04, N=1) | 704.88 | `{"channels":3,"core_load_ms":1034.763,"core_process_with_preview_ms":1722.8189,"core_process_without_preview_m` |
| `raw_decode_benchmark_vng` | 28837.08 / 28837.08 (min 28837.08, max 28837.08, N=1) | 704.74 | `{"channels":3,"core_load_ms":1048.9198,"core_process_with_preview_ms":2648.8744,"core_process_without_preview_` |
| `render_benchmark_arw` | 77713.45 / 77713.45 (min 28658.44, max 77713.45, N=3) | 1046.58 | `Metal release-exact-film 381.653 ms status=0 backend=3` |
| `render_benchmark_json_overhead` | 393.53 / 393.53 (min 393.53, max 393.53, N=1) | 7.72 | `  Legacy struct:   0.00385 us/call (0.0077 ms total)` |
| `sony2fuji_cli_legacy` | 5088.02 / 5088.02 (min 4763.41, max 5088.02, N=3) | 710.17 | `Saved: C:\RawLabBuild\incoming\e2e-bench-207-20261203-125005-61746\cli_out.jpg` |

### Profile `125` (`Microsoft Remote Display Adapter, NVIDIA GeForce RTX 4090 D`, `PreferSystem32Images=False`)

- **`build-remote.py --verify` (`1b2a7ca0c`)**: `PARTIAL_FAIL_AT_BASELINE` — build passed; ctest 2/4 passed (d3d11_shader, acceleration_DJI passed; 123 - gpu_photo failed: Tone curve v2 inactive bypass preserves <0 and >1 residuals on GPU; 126 - acceleration_DSC06251 skipped)

| Benchmark | Median / p95 (ms) | Peak Working Set (MiB) | Highlights |
|---|---:|---:|---|
| `dualdn_directml_tests` | 11071.90 / 11071.90 (min 11071.90, max 11071.90, N=1) | 529.60 | `PASS hardware DirectML parity` |
| `dualdn_probe_directml` | 159958.50 / 159958.50 (min 159958.50, max 159958.50, N=1) | 1733.15 | `producer=RAW=DirectML; RGB=ISP:CPU/RGB:DirectML raw=20.95s rgb=81.87s` |
| `dualdn_validate` | 837.32 / 837.32 (min 837.32, max 837.32, N=1) | 10.08 | `Validated DualDn package 38cbd6884bb181db859ffc668cf754a55331be732592e0d4cdf9a2d41a19486a` |
| `geometry_benchmark` | 8435.65 / 8435.65 (min 8435.65, max 8435.65, N=1) | 1131.69 | `7008x4672,perspective-h0.2+straighten3,143.526,129.146,143.905,5.633` |
| `raw_decode_benchmark_legacy` | 16104.61 / 16104.61 (min 16104.61, max 16104.61, N=1) | 706.88 | `{"channels":3,"core_load_ms":746.6128,"core_process_with_preview_ms":1362.8126,"core_process_without_preview_m` |
| `raw_decode_benchmark_vng` | 18875.65 / 18875.65 (min 18875.65, max 18875.65, N=1) | 706.64 | `{"channels":3,"core_load_ms":743.7015,"core_process_with_preview_ms":1936.3076,"core_process_without_preview_m` |
| `render_benchmark_arw` | 66598.62 / 66598.62 (min 17425.51, max 66598.62, N=3) | 1171.51 | `Metal release-exact-film 84.8711 ms status=0 backend=3` |
| `render_benchmark_json_overhead` | 237.31 / 237.31 (min 237.31, max 237.31, N=1) | 11.46 | `  Legacy struct:   0.0017 us/call (0.0034 ms total)` |
| `sony2fuji_cli_legacy` | 2620.73 / 2620.73 (min 2607.15, max 2620.73, N=3) | 715.10 | `Saved: C:\RawLabBuild\incoming\e2e-bench-125-20261203-125510-61746\cli_out.jpg` |
| `wpf_suite_benchmark` | 19541.11 / 19541.11 (min 19541.11, max 19541.11, N=1) | 88.82 | `#526 benchmark (2000x1333, Vector<float>.Count=8): scalar_2pass=328.59ms simd_singlepass=15.70ms cached_read=0` |

## 3. Android (AVD SwiftShader GLES) & iOS Simulator

### Android (`rawlab-api35-arm64`, `ADB_SERVER_PORT=5039`)

- Gradle `:app:testDebugUnitTest`: `14536 ms`
- Gradle `:app:testDebugUnitTest --tests *SessionLock*`: `17708 ms`
- NDK CMake `rawlab_gpu_tests` + `rawlab_large_image_tests` compile: `4854 ms`
- AVD SwiftShader `gles-lut.sh`: `12793 ms` (`FAILED` — passed LUT/Auto/2500px parity `max=1.19e-7`; failed `fault 3 Force rejects GPU failure` at `1b2a7ca0c`)
- AVD SwiftShader `rawlab_gpu_tests`: `19976 ms` (`FAILED` — passed CPU/GLES parity `maxDN=0..1`; failed `Force rejects a source halo exceeding the tile budget`)
- AVD SwiftShader `rawlab_large_image_tests` (`8000x5000` multi-band): `73489 ms` (`FAILED` — passed `1600x1000` and `8000x5000` multi-band CPU/GPU parity `maxDN=1`; failed `Force reports mid-render GPU failure`)

### iOS Simulator (iOS 27.2 Ephemeral Simulator)

- `scripts/ci/apple-models.sh ios` (`sony2fuji.xcframework`): `288523 ms`
- `xcodebuild build-for-testing` (`RawLab` iOS scheme): `38538 ms`
- `RawLab/tests/preview-performance.sh` (at `1b2a7ca0c`): `FAILED` (`130571 ms` — upstream script omits `HDR_SWIFT_SOURCES` needed by `SharedRenderingEngine.swift`)
- `PreviewPerformanceTests` (direct shim, `34` cases recorded): `FAILED` (`4` upstream parity checks failed on `1b2a7ca0c`)
- `RawLab/tests/ios-photo-previews.sh`: `PASS` (`43676 ms`)
- `RawLab/tests/raw-unpack-export.sh`: `PASS` (`63124 ms`)
- `RawLab/tests/viewing-render.sh`: `PASS` (`95899 ms`)

## 4. Observed Upstream Baseline Issues (`1b2a7ca0c`) & Key Bottlenecks

- **Upstream `1b2a7ca0c` test gaps observed during BEFORE capture**:
  1. `lutools/tests/denoise_cache_benchmark.cpp` fails default CMake compile due to missing `#include "sony2fuji/ffi/sony2fuji_c.h"` (benchmark harness compiles via `-include`).
  2. Windows `207` `ctest`: `121 - d3d11_shader_cache` failed concurrent disk read check (`fallbackCompiles=1, brokenDiskReads=1/400`).
  3. Windows `125` `ctest`: `123 - gpu_photo` failed (`Tone curve v2 inactive bypass preserves <0 and >1 residuals on GPU`); `126 - acceleration_DSC06251` skipped.
  4. Android SwiftShader GLES: `fault 3 Force rejects GPU failure`, `Force rejects a source halo exceeding the tile budget`, and `Force reports mid-render GPU failure` failed under SwiftShader fault injection.
  5. iOS `RawLab/tests/preview-performance.sh` omitted `HDR_SWIFT_SOURCES` in its ad-hoc `swiftc` invocation, and `PreviewPerformanceTests` failed 4 parity assertions on simulator.
- **Measured Performance Bottlenecks**:
  - **`B2_SLIDER_DRAG_60_120HZ` (`b2_drag_atmo`)**: `417.4 ms` median on Mac `auto` (Metal falls back/stalls for clarity+dehaze+chroma denoise), compared to `12.5 ms` (`b2_drag_tone`) and `15.1 ms` (`b2_drag_curve`).
  - **`B7_AI_DUALDN`**: Cold CoreML `sdr_prepare` takes `174.9 s` (`DSC06251.ARW`) and `217.7 s` (`46 MP NEF`), while Windows DirectML `dualdn_probe` (`DSC06251.ARW`) takes `160.0 s` (`raw=20.95 s`, `rgb=81.87 s`).
  - **`B4_BATCH_EXPORT` / `B8_MAC_SWIFT_ENGINE`**: 5-photo batch export runs on `cpu` (`12.96 s` JPEG, `46.16 s` 16-bit PNG; Swift `BatchExportModel` `12.67 s`, `3878.1 MiB` RSS).
  - **`B5_MCP_ROUNDTRIP`**: Warm `render_preview` on `DSC06251.ARW` (`1559.3 ms`) is nearly identical to cold `render_preview` (`1605.5 ms`), showing no cross-call session reuse.
  - **`B6_HDR_PIPELINE`**: ProRAW slider drag runs on `cpu` at `58.4 ms` median (outside 16.7 ms 60 Hz budget).
  - **`Windows 125 WPF Suite`**: `drag-WB` takes `294-526 ms` and `exact-WB` `1939-2047 ms` (`cores=6-7`).

## 5. Pending Physical Hardware Coverage (Not Claimed Verified)

- Physical Android device (Adreno/Mali hardware GLES 3.1 compute & AHardwareBuffer HDR display)
- RawLab/tests/hdr-batch.sh (requires physical HDR-capable iPhone)
- Physical iPhone A-series Metal GPU, Photos library, thermal/memory & Wi-Fi/SSH camera tests
- Physical macOS WindowServer live mouse-drag (`rawlab_ui_probe`) interactive visual check.
- Physical Windows desktop interactive WPF UI (`RunUIA`, physical DPI/Snap/Narrator) — headless automated `wpf_suite_benchmark` & DirectML benchmarks DID run on `125`.
