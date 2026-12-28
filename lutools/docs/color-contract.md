# SDR Color, Pipeline & Hardware Execution Contract

Canonical reference for `lutools` SDR RAW/raster rendering order, math contracts, GPU backends, Rendered DNG export, and verification boundaries.

- Pipeline orchestration: [`lutools/src/pipeline/sdr/pipeline.h`](../src/pipeline/sdr/pipeline.h), [`pipeline_render.cpp`](../src/pipeline/sdr/pipeline_render.cpp), [`photo_pipeline_stages.cpp`](../src/pipeline/sdr/photo_pipeline_stages.cpp), [`photo_pipeline_look.cpp`](../src/pipeline/sdr/photo_pipeline_look.cpp), [`photo_pipeline_post_look.cpp`](../src/pipeline/sdr/photo_pipeline_post_look.cpp)
- Color math & gamut: [`lutools/src/domain/color/photo_rendering.h`](../src/domain/color/photo_rendering.h), [`photo_gamut.h`](../src/domain/color/photo_gamut.h), [`photo_lut.h`](../src/domain/color/photo_lut.h)
- Related contracts: [`processing-version.md`](processing-version.md), [`camera-input-profile.md`](camera-input-profile.md), [`edit-json.md`](edit-json.md), [`x3f-rendering.md`](x3f-rendering.md), [`hdr-color-contract.md`](hdr-color-contract.md)

---

## End-to-End Stage Order (SDR Pipeline)

For normal Bayer/multi-sample RAW inputs (when not routed to `normal-v1` X3F):

| Stage | Domain / Space | Key Implementation |
| :--- | :--- | :--- |
| 1. Sensor decode & demosaic | Linear sensor RGB (`uint16[4]` -> scene linear `f32`) | [`codecs/raw/raw_processor.cpp`](../src/codecs/raw/raw_processor.cpp), [`raw_processor_decode.cpp`](../src/codecs/raw/raw_processor_decode.cpp) |
| 2. White balance & `input_profile` (v4+) | Balanced camera RGB -> linear ProPhoto -> linear BT.709/sRGB | [`codecs/raw/white_balance.cpp`](../src/codecs/raw/white_balance.cpp), [`domain/color/camera_input_profile.cpp`](../src/domain/color/camera_input_profile.cpp) |
| 3. Capture sharpening (`raw_detail`, v4+ RAW) | Linear working luminance `Y` (`sigma=0.8`, `iterations=3`, `clipGuardRadius=3`) | [`codecs/raw/capture_sharpening.cpp`](../src/codecs/raw/capture_sharpening.cpp) |
| 4. Geometry & lens correction | Upright orientation, straighten, crop, distortion/TCA/vignetting | [`domain/geometry/photo_geometry.cpp`](../src/domain/geometry/photo_geometry.cpp), [`pipeline/sdr/pipeline_lens.cpp`](../src/pipeline/sdr/pipeline_lens.cpp) |
| 5. Denoise & defringe | Chroma denoise, C5/EAW wavelet denoise, AI denoise (`DualDn`, GPU only), defringe | [`pipeline/sdr/chroma_denoise.cpp`](../src/pipeline/sdr/chroma_denoise.cpp), [`wavelet_denoise.cpp`](../src/pipeline/sdr/wavelet_denoise.cpp), [`backends/ai/ai_session.cpp`](../src/backends/ai/ai_session.cpp) |
| 6. Pre-look exposure, basic tone & OkLCh soft gamut mapping (v4+) | Scene linear -> `OkLCh_LMSReg` (v4+) -> display/working buffer | [`domain/tone/photo_basic_controls_v3.cpp`](../src/domain/tone/photo_basic_controls_v3.cpp), [`domain/color/photo_gamut.h`](../src/domain/color/photo_gamut.h) |
| 7. Tone curve, HSL, color grading, calibration, local masks, spot heal | Display/linear RGB stages | [`domain/tone/photo_tone_curve.cpp`](../src/domain/tone/photo_tone_curve.cpp), [`domain/color/photo_color_grading.cpp`](../src/domain/color/photo_color_grading.cpp), [`domain/effects/photo_local_masks.cpp`](../src/domain/effects/photo_local_masks.cpp) |
| 8. Analog / Film / 3D LUT / DCP Look | Pre-look + `.cube` / `.rlook` / `.dcp` + film emulsion / optical diffusion | [`pipeline/sdr/photo_pipeline_look.cpp`](../src/pipeline/sdr/photo_pipeline_look.cpp), [`analog/`](../src/analog/) |
| 9. Post-look detail, grain, vignette, output sharpening, export gamut & encode | Target export primaries (`srgb`, `display_p3`, `adobe_rgb`, `prophoto_rgb`), JPEG/PNG/16-bit TIFF/Rendered DNG | [`pipeline/sdr/photo_pipeline_post_look.cpp`](../src/pipeline/sdr/photo_pipeline_post_look.cpp), [`codecs/raster/image_encoder.cpp`](../src/codecs/raster/image_encoder.cpp) |

---

## Processing Version 4 RAW Front-End

### Dual Demosaic (Processing Version 4)

For three-color Bayer RAW files under `usesFrontEndV4(v)` (`ProcessingVersion::FrontEndV4` = 4 and `ProcessingVersion::BasicV5` = 5; `bayerDemosaicFor(v) == BayerDemosaicMethod::DualAAHDVNG`):
- **Method** (`lutools/src/codecs/raw/dual_demosaic_weight.h`, [`dual_demosaic_weight.cpp`](../src/codecs/raw/dual_demosaic_weight.cpp)):
  1. Interpolate both **VNG** and **AAHD** on the same sensor mosaic.
  2. Fit per-photo VNG luminance noise model `varY(L) = a * max(L, 0) + b` and calibration medians `(kPixel, kWindow)` over flat tiles (`>= 8` tiles required; falls back to `weight == 1` pure AAHD if unavailable).
  3. Compute normalized gradient energy on pre-smoothed VNG luminance (`kPreSigma = 1.0`, capped at `kEnergyCap = 16.0`), window-smooth (`kWindowSigma = 2.0`), ramp with smoothstep over `[kRampLow, kRampHigh] = [1.5, 3.0]`, and post-smooth (`kPostSigma = 1.0`, halo reach `kReach = 17` px).
  4. Blend linearly in camera RGB: `out = VNG + w * (AAHD - VNG)`.
- **Determinism**: Every filter is strictly local within `+-kReach` pixels (`17` px), making full-frame, 256-row banded, and ROI evaluations bitwise invariant to thread count.
- **Non-Bayer / X3F / Linear DNG**: Bypass Bayer dual demosaic and execute each format's native decoder.

### Capture Sharpening (Processing Version 4)

Enabled by default for RAW under `usesCaptureSharpening(v)` (`ProcessingVersion::FrontEndV4` = 4 and `ProcessingVersion::BasicV5` = 5; `raw_detail: "on"`, disable per recipe with `raw_detail: "off"`):
- **Method** (`lutools/src/codecs/raw/capture_sharpening.h`, [`capture_sharpening.cpp`](../src/codecs/raw/capture_sharpening.cpp)):
  1. Runs **Richardson–Lucy deconvolution** (`sigma = 0.8f`, `iterations = 3`) in linear working luminance `Y`.
  2. Gates updates using the shared flat-tile noise model gradient SNR mask (`smoothstep` over `[maskLow, maskHigh] = [2.0, 4.0]`) and `3x3` local range clamping (`rangeTolerance = 0`).
  3. Preserves saturated regions strictly unmodified inside a `clipGuardRadius = 3` pixel dilation of raw CFA white-level saturation (`CaptureClipMask`).
  4. Scales all camera channels proportionally by `Y' / Y` to preserve chromaticity.
- **Invariants**: Clean-room implementation; rejected if specified on `raster` inputs or `!usesCaptureSharpening(processing_version)` (`processing_version < 4`).

---

## Scene-Referred Color, OkLCh Gamut Mapping & HSL Sampling

### OkLCh LMSReg Gamut Compression & Export Target Primaries (`photo_gamut.h`)

- `TargetGamut` enumerates `sRGB`, `DisplayP3`, `AdobeRGB`, and `ProPhotoRGB`, supplying paired `Oklab LMS <-> target linear RGB` matrices (`gamutMatricesFor()`).
- **Scene-side compression** (`usesSceneGamutCompression(v)` for `FrontEndV4` / `BasicV5`): Smoothly compresses out-of-gamut high-chroma colors toward the target cusp along constant Oklab lightness/hue prior to neutral display rendering.
- **Export color encoding**: Pre-encode gamut mapping targets the declared export ICC profile (`srgb`, `display_p3`, `adobe_rgb`, `prophoto_rgb`). Rendered DNG rejects non-`srgb` export color spaces.

### LUT & DCP Look Contracts

- Lookup caches (`LUTParser::loadLUTCached`, `DcpLook::loadCached`) run inside an 8-slot lock-minimal `ParsedResourceCache` ([`base/parsed_resource_cache.h`](../src/base/parsed_resource_cache.h)); file I/O and parsing execute outside the cache mutex.
- LUT parsing/application math lives exclusively in `domain/color/` ([`lut_parser.cpp`](../src/domain/color/lut_parser.cpp), [`lut_applicator.cpp`](../src/domain/color/lut_applicator.cpp)) and hardware shaders ([`backends/gpu/*`](../src/backends/gpu/)).

### Target HSL Sampling & Scopes (`hsl_probe.cpp`, `scopes.cpp`)

- Point/radius HSL sampling (`sony2fuji_hsl_probe*`) and waveforms/vectorscopes (`sony2fuji_scopes_*`) operate on processed pipeline buffers inside `lutools/src/domain/color/hsl_probe.cpp` and `scopes.cpp` (never duplicated in Swift/Kotlin/C#/Python).
- Read-only coordinate queries use `SessionReadSnapshot` ([`ffi/raw_focus_point_c.cpp`](../src/ffi/raw_focus_point_c.cpp)).

### Auto Adjust (`photo_auto_adjust.cpp`)

- `estimateAutoAdjust` suggests exposure, white balance, highlights/shadows, black/white points and a little vibrance from a 256 px metering grid of the decoded image. It always starts from the editor defaults for a new photo (`preview_display` exposure baseline, camera white balance), so the result depends only on the file and the scene hint.
- Highlights and shadows are evaluated with the rendering operator itself (`BasicToneV3Prepared`), and the white-balance suggestion is converted by the same solver as the picker (`Pipeline::solveRawNeutral`); neither formula is duplicated.
- The estimator deliberately under-corrects: absolute scene luminance (capture EV100) caps the lift of night and stage scenes, coloured bright areas mark sunset or candlelight and suppress white-balance and shadow changes, and blue daylight scenes are treated as sky rather than as a colour cast.
- It never lowers exposure when the starting point already is the camera's own brightness (`preview_display` baseline or a raster photo), so the result is not darker than the camera JPEG. Highlights are recovered with the highlights control instead.
- It is separate from the editor's `estimateAutoExposure`, whose behavior is unchanged.

---

## Rendered DNG

Implemented in [`lutools/src/codecs/raw/rendered_dng.cpp`](../src/codecs/raw/rendered_dng.cpp):
- **Output format**: 16-bit uncompressed linear RGB DNG (`RenderOutputFormat::DNG`, `SamplesPerPixel = 3`, `PhotometricInterpretation = 34892` LinearRaw) carrying the active `exposure`, `white_balance`, scene/look color rendition, geometry, lens correction, and denoise edits.
- **Constraints**:
  - `output.color_space` must be `srgb` (other export color spaces throw/reject with invalid argument).
  - Adapts D65 sRGB primaries to D50 PCS with Bradford (`kColorMatrix`, `kForwardMatrix`), writes `TIFFTAG_CALIBRATIONILLUMINANT1 = 23` (`D50`), and embeds neutral Adobe Camera Raw XMP alongside permitted camera/EXIF metadata subject to `--include-location` / `--include-serial-numbers` privacy gates.
  - Checks cooperative cancellation periodically per strip (`checkProcessingCancellation()`).

---

## Display-Referred Raster Input

Supports JPEG, PNG, 8/16-bit TIFF, WebP, and HEIF via [`lutools/src/codecs/raster/display_image.cpp`](../src/codecs/raster/display_image.cpp), [`image_header_probe.cpp`](../src/codecs/raster/image_header_probe.cpp), and [`raster_icc_color.h`](../src/codecs/raster/raster_icc_color.h) and [`icc_profiles.cpp`](../src/codecs/raster/icc_profiles.cpp) (`input.type = "raster"`, `RenderInputType::DisplayBuffer`):
- Decodes embedded ICC profiles (`Display P3`, `Adobe RGB`, `ProPhoto RGB`, `sRGB`) into the working pipeline buffer before color/tone edits.
- Geometry remains unified with RAW recipes via normalized upright-first coordinates ([`edit-json.md#geometry-in-recipe-v2`](edit-json.md#geometry-in-recipe-v2)).
- **Raster restrictions** (`edit_recipe_json.cpp`):
  - `edits.exposure.mode` must be `"sensor"`.
  - `denoise.raw_nr` must be `0`.
  - `raw_detail` and `edits.input_profile` are forbidden.
  - `edits.white_balance.mode` allows `"none"` or (`schema_version >= 17`) `"relative"` (`relative_temperature`, `relative_tint`).

---

## GPU Denoising

Hybrid wavelet / Edge-Avoiding À-Trous (EAW) and hardware AI denoising span CPU SIMD (`cpu_hwy`) and GPU compute backends:

| Component | Backends & Location | Contract |
| :--- | :--- | :--- |
| **Wavelet + C5 EAW Denoise** | CPU Highway (`backends/cpu_hwy/eaw_hwy.cpp`), Metal (`backends/gpu/metal/metal_denoise.mm`), D3D11 (`backends/gpu/d3d11/d3d11_photo*.cpp`), GLES (`backends/gpu/gles/gles_photo*.cpp`) | Tile-consistent edge-avoiding à-trous filtering matching CPU reference within tolerance; obeys `GpuMemoryBudget` |
| **Hardware AI Denoise (`DualDn` / `Restormer`)** | Core ML (Apple) / DirectML (Windows) via [`lutools/src/backends/ai/`](../src/backends/ai/) | **Hardware GPU only** — never silently falls back to slow CPU neural execution; governed by calibration bounds in [`lutools/tools/dualdn/README.md`](../tools/dualdn/README.md) |
| **GPU Execution Modes (`sony2fuji_gpu_mode`)** | `AUTO` (`0`), `OFF` (`1`), `FORCE` (`2`) | `AUTO` falls back to CPU only when GPU lacks capability or memory admission fails; `FORCE` returns explicit failure (`SONY2FUJI_STATUS_UNSUPPORTED` / `OUT_OF_MEMORY`) and never spoofs GPU success |

---

## Hardware Acceleration, Precision & Verification Boundaries

| Surface | Policy |
| :--- | :--- |
| **GPU Memory Admission & Banding** | [`base/gpu_memory_budget.*`](../src/base/gpu_memory_budget.h), [`platform/host_memory_budget.*`](../src/platform/host_memory_budget.h), [`pipeline/sdr/gpu_admission.cpp`](../src/pipeline/sdr/gpu_admission.cpp) compute safe VRAM/shared-memory tile budgets before dispatch |
| **Metal / D3D11 / GLES Parity** | All three backends compile shared color/tone math plans (`domain/gpu_plan/`) and run automated CPU-vs-GPU parity suites in `lutools/tests/color/` and `lutools/tests/denoise/` |
| **Apple Byte Reproducibility** | Core CPU transforms and Metal compute kernels avoid platform-nondeterministic math across Apple Silicon releases; `LUT` / `Color` contracts verify bit/ULP bounds per test fixture |
| **Verification** | `ctest --test-dir lutools/build-macos --output-on-failure -L "core\|dcp\|lut\|denoise"` (see [`tests/color/CMakeLists.txt`](../tests/color/CMakeLists.txt) and [`tests/denoise/CMakeLists.txt`](../tests/denoise/CMakeLists.txt)) |
