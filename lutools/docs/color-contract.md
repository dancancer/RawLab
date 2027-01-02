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
| 1. Sensor decode & demosaic | Linear sensor RGB (`uint16[4]` -> scene linear `f32`) | [`codecs/raw/raw_processor.cpp`](../src/codecs/raw/raw_processor.cpp), [`raw_processor_decode.cpp`](../src/codecs/raw/raw_processor_decode.cpp), [`codecs/raw/xtrans/`](../src/codecs/raw/xtrans/) |
| 1b. DNG brightness correction (v5) | Per-channel gain on balanced camera RGB, before the camera matrix | [`codecs/raw/dng_gain_map.cpp`](../src/codecs/raw/dng_gain_map.cpp) |
| 2. White balance & `input_profile` (v4+) | Balanced camera RGB -> linear ProPhoto -> linear BT.709/sRGB | [`codecs/raw/white_balance.cpp`](../src/codecs/raw/white_balance.cpp), [`domain/color/camera_input_profile.cpp`](../src/domain/color/camera_input_profile.cpp) |
| 3. Capture sharpening (`raw_detail`, v4+ RAW) | Linear working luminance `Y` (`sigma=0.8`, `iterations=3`, `clipGuardRadius=3`) | [`codecs/raw/capture_sharpening.cpp`](../src/codecs/raw/capture_sharpening.cpp) |
| 4. Geometry & lens correction | Upright orientation, straighten, crop, distortion/TCA/vignetting | [`domain/geometry/photo_geometry.cpp`](../src/domain/geometry/photo_geometry.cpp), [`pipeline/sdr/pipeline_lens.cpp`](../src/pipeline/sdr/pipeline_lens.cpp) |
| 5. Denoise & defringe | Chroma denoise, C5/EAW wavelet denoise, AI denoise (`DualDn`, GPU only), defringe | [`pipeline/sdr/chroma_denoise.cpp`](../src/pipeline/sdr/chroma_denoise.cpp), [`wavelet_denoise.cpp`](../src/pipeline/sdr/wavelet_denoise.cpp), [`backends/ai/ai_session.cpp`](../src/backends/ai/ai_session.cpp) |
| 6. Pre-look exposure, basic tone & OkLCh soft gamut mapping (v4+) | Scene linear -> `OkLCh_LMSReg` (v4+) -> display/working buffer | [`domain/tone/photo_basic_controls_v3.cpp`](../src/domain/tone/photo_basic_controls_v3.cpp), [`domain/color/photo_gamut.h`](../src/domain/color/photo_gamut.h) |
| 7. Tone curve, HSL, color grading, calibration, local masks, spot heal | Display/linear RGB stages (including ProPhoto D50 + signed sRGB TRC hue-preserving curves) | [`domain/tone/photo_tone_curve.cpp`](../src/domain/tone/photo_tone_curve.cpp), [`photo_tone_curve_hue_preserving.h`](../src/domain/tone/photo_tone_curve_hue_preserving.h), [`parametric_tables.h`](../src/domain/tone/parametric_tables.h), [`domain/color/photo_color_grading.cpp`](../src/domain/color/photo_color_grading.cpp), [`domain/effects/photo_local_masks.cpp`](../src/domain/effects/photo_local_masks.cpp) |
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

## DNG Brightness Correction (Processing Version 5)

Many DNG files (drones, phones, compact cameras) carry their lens shading correction as `GainMap` opcodes and expect the reader to apply it; without it the corners are too dark and tinted. `usesDngGainMap(v)` applies it for `ProcessingVersion::BasicV5` = 5 only.

- **Source**: `GainMap` (opcode 9) in `OpcodeList2` and `OpcodeList3`. All other opcodes are skipped; distortion opcodes are not applied. The bytes are untrusted: a broken, unsupported or partly covering list, or a map of ones, means no correction at all, never part of one.
- **Position**: normalized to `ActiveArea` as the DNG specification defines it, with `DefaultCrop`, half-size decoding, orientation and lens distortion on top. Bilinear between the grid points, edge value outside.
- **Order**: after demosaic and capture sharpening, before the camera matrix. `OpcodeList2` addresses single Bayer positions; the two green positions are averaged because only one green channel is left after demosaic.
- **One source for all paths**: `CameraCorrection` (`codecs/raw/dng_gain_map.h`) serves the whole picture, the half-size preview, the local highlight decode and the AI denoise residual, in SDR and camera HDR.
- **Exposure**: the match to the embedded preview is measured without this correction, so version 5 keeps the exposure of version 4 and only the corners get brighter. Some cameras store a preview with dark corners; matching the corrected picture to it would darken the whole photo. Exception: with lens database vignetting switched on, version 4 includes that gain in the match, so version 5 can be brighter overall.
- **Highlights**: nothing is cut off at white. A pixel that LibRaw already treats as clipped gets one common gain, the largest of the three, so white corners stay neutral; the change-over starts at `white * min(gain) / max(gain)`.
- **Applied once**: a list the DNG SDK has already executed while unpacking is skipped. Rendered DNG exports carry no opcode lists.
- **Lens database**: the correction in the file replaces the lens database vignetting and counts as applied when vignetting is requested. Distortion and TCA still come from the lens database.
- **Caches**: the demosaic cache holds pixels from before the gain. Developed RAW, HDR and AI scene caches keep version 5 apart from versions 1–4.

---

## Fuji X-Trans CA-Aligned Demosaic (Processing Version 5)

For canonical three-color `6×6` Fujifilm X-Trans sensors under `xTransDemosaicFor(v) == XTransDemosaicMethod::AlignedFreqLslc` (`ProcessingVersion::BasicV5` = 5 only; full-resolution SDR, camera HDR, capture-sharpening mask probe, and AI-denoised `RAWBayerOverride` replacement mosaics):

- **Method & Public Literature** ([`codecs/raw/xtrans/`](../src/codecs/raw/xtrans/)):
  1. Clean-room implementation grounded solely in published signal-processing papers: **Dubois (IEEE SPL 2005)** and **Leung–Jeon–Dubois (IEEE TIP 2011)** (`6×6` X-Trans frequency-domain carrier demodulation), **Kiku et al. (IEEE TIP 2016)** (guided color-difference residual interpolation), and **Keys (IEEE ASSP 1981)** (cubic convolution subpixel correlation).
  2. Reconstructs a pure-green `6×6` phase-specific pilot `G0` (`xtrans_green_only.cpp`), applies a single-pass radial green-difference subpixel alignment to unsaturated Red/Blue raw samples (`84%–96%` smooth per-channel saturation roll-off to protect clipped highlights, plus a `7×7` source-neighborhood same-channel range clamp around `p + dRad·(dx, dy)/r` to prevent false single-channel step halos), then runs `6×6` frequency-domain luminance/chroma carrier demodulation (`xtrans_lslc_hwy.cpp`, Google Highway SIMD) followed by two-pass range- and noise-gated guided residual refinement (`xtrans_demosaic_strip.cpp`).
  3. When an AI-denoised `RAWBayerOverride` mosaic is supplied (`replacementBlend > 0`), the raw-estimated green noise threshold `noiseSigmaG` is scaled down by `1 - blend` (floored at `1.5e-4`) so residual guided filtering does not re-blur fine detail preserved by AI denoise.
  4. Executes in 128-row bands reusing three shared strip buffers plus heap-allocated `6×6` phase kernel tables (`<= ~16 MB` working memory on 40 MP vs `~318 MB` for Markesteijn, keeping peak RSS below LibRaw's 3-pass Markesteijn) and writes directly into `imgdata.image`; results are bitwise invariant to thread count. Known trade-off: on ultra-narrow (`2–3 px`) saturated colored LED/neon strips where Green/Blue approach clipping while Red stays near zero, `5×5` isotropic green-guided chroma smoothing can show phase beading at 200% compared with 4-direction Markesteijn.
- **Blind Quintic Radial CA Estimation (`xtrans_ca_estimate.cpp`, `xtrans_ca_fit.cpp`)**:
  - Estimated once per loaded RAW file directly from untouched black-subtracted raw samples (`imgdata.rawdata`) multiplied by fixed camera WB (`cam_mul`, falling back to `pre_mul`), and cached on the loaded `RAWProcessor` instance. The curve is strictly invariant to user white balance, exposure, AI denoise strength, crop, or half-size preview vs full-size export. Embedded RAF `0xf00f` tables are intentionally unused.
  - Measures subpixel radial Red-vs-Green and Blue-vs-Green shifts across high-SNR radial-gradient patches (`R² >= 0.955`) and fits an odd-degree quintic polynomial $\delta_c(\rho) = a_1 \rho + a_3 \rho^3 + a_5 \rho^5$ (`1e-4` numerical ridge) via deterministic stratified multi-start Tukey biweight IRLS to track non-monotonic mid-to-corner optical lateral CA.
- **When Pixels Are Not Shifted (Per-Channel Safety Guards & Overall Fallback)**:
  - Red and Blue are validated independently; failing any guard leaves that channel at exact zero shift:
    1. **4 radial bands** (`[0.12, 0.35)`, `[0.35, 0.55)`, `[0.55, 0.75)`, `[0.75, 1.00]`): every band with `>= 8` patches must have post-alignment weighted-median residual within `±0.20 px` and not worse than before alignment.
    2. **4 azimuthal hemispheres** (`Left`, `Right`, `Top`, `Bottom`): all four hemispheres must have `>= 6` valid patches (`>= 3` quadrants with `>= 2` inliers), and any hemisphere with `>= 8` patches must pass the same `±0.20 px` and non-worsening residual check.
    3. **Unconditional inlier weight share**: points within `±0.20 px` of the curve must carry `>= 57%` of total valid patch weight (never waived at high patch counts), with `maxSupportedRho >= 0.52` and peak shift `>= 0.08 px`.
    4. **No outward extrapolation**: for $\rho > \rho_{\max}$ (second-outermost inlier radius), radial shift is held constant at $\delta_c(\rho_{\max})$.
    5. **Split-half cross-validation**: disjoint checkerboard halves fit independently must agree within `<= 0.35 px` at `min(0.71, rCommon)` and `rCommon`.
  - **Single overall fallback**: unrecognized CFA pattern, image `< 528×528` (`kMinXTransAlignedDim`), non-square pixel aspect, half-size/fast preview decode, `std::bad_alloc` (during either CA estimation or banded demosaic), or any non-cancellation internal error atomically restores `imgdata.image` via RAII rollback and falls back to LibRaw's 3-pass Markesteijn (`XTransFallbackReason` recorded in `RAWXTransDemosaicReport`) without caching degraded demosaic frames. Versions `1`–`4` and non-X-Trans formats never enter this callback.
- **Per-Channel Coordination with `lensTca` (`CameraCorrection`)**:
  - `RAWProcessor` and `PostDemosaicCaptureCache` (keyed by `xTransDemosaic` in `PostDemosaicCaptureKey`) track `(mosaicRedTcaApplied, mosaicBlueTcaApplied)` independently.
  - When Lensfun TCA is enabled, Lensfun profile lookup still populates `report_.profile` (and reports `NoLens` on an invalid manual `profileID` without overriding `GainMap` `fileGain_`), while `CameraCorrection::map` replaces any already mosaic-aligned channel's coordinate with the Green distorted coordinate (and keeps `!hasGeometry()` for zero resampling when distortion is off and both channels were mosaic-aligned). `LensCorrectionReport::appliedTCA` (and `Matched` status when TCA is requested) holds when both Red and Blue are covered by either mosaic alignment or Lensfun.

---

## Scene-Referred Color, OkLCh Gamut Mapping & HSL Sampling

### OkLCh LMSReg Gamut Compression & Export Target Primaries (`photo_gamut.h`)

- `TargetGamut` enumerates `sRGB`, `DisplayP3`, `AdobeRGB`, and `ProPhotoRGB`, supplying paired `Oklab LMS <-> target linear RGB` matrices (`gamutMatricesFor()`).
- **Scene-side compression** (`usesSceneGamutCompression(v)` for `FrontEndV4` / `BasicV5`): Smoothly compresses out-of-gamut high-chroma colors toward the target cusp along constant Oklab lightness/hue prior to neutral display rendering.
- **Export color encoding**: Pre-encode gamut mapping targets the declared export ICC profile (`srgb`, `display_p3`, `adobe_rgb`, `prophoto_rgb`). Rendered DNG rejects non-`srgb` export color spaces.

### LUT & DCP Look Contracts

- Lookup caches (`LUTParser::loadLUTCached`, `DcpLook::loadCached`) run inside an 8-slot lock-minimal `ParsedResourceCache` ([`base/parsed_resource_cache.h`](../src/base/parsed_resource_cache.h)); file I/O and parsing execute outside the cache mutex.
- LUT parsing/application math lives exclusively in `domain/color/` ([`lut_parser.cpp`](../src/domain/color/lut_parser.cpp), [`lut_applicator.cpp`](../src/domain/color/lut_applicator.cpp)) and hardware shaders ([`backends/gpu/*`](../src/backends/gpu/)).

### Hue-Preserving Tone Curves (`edits.tone.curve.algorithm = "hue_preserving"`, SDR Versions 1..5)

Implemented in [`domain/tone/photo_tone_curve.cpp`](../src/domain/tone/photo_tone_curve.cpp), [`photo_tone_curve_hue_preserving.h`](../src/domain/tone/photo_tone_curve_hue_preserving.h), [`parametric_tables.h`](../src/domain/tone/parametric_tables.h), and [`pipeline/sdr/photo_pipeline_post_look.cpp`](../src/pipeline/sdr/photo_pipeline_post_look.cpp):

- **Pipeline stage order**: Executes at the end of `PreparedPostLook::applyPreContrastChunk` — after exposure and v3–v5 basic contrast (`BasicContrastV5Lut` / `BasicContrastV3Lut`), and before v1–v2 contrast/saturation and downstream color/detail stages. Within the block, operators compose strictly as **Parametric curve -> Master white curve -> Independent Red, Green, Blue channel curves**. Legacy `per_channel` curves remain at their original stage and PCHIP math untouched.
- **Working color space**: Linear working sRGB (or current linear working space) converts to linear ProPhoto RGB (D50) and encodes through the signed sRGB working transfer curve (`BasicContrastV5Lut::applyColor` matrices and TRC in [`photo_basic_controls_v3.h`](../src/domain/tone/photo_basic_controls_v3.h)). After curve evaluation, values decode back to the linear working space (clamping to `[0, 1]` when bounded, preserving unbounded negative/super-white excursion when upstream stages run unbounded).
- **Curve operators**:
  1. **Point & channel spline**: Natural boundary $C^2$ cubic spline ($S''(x_0) = S''(x_{n-1}) = 0$) over $2..33$ strictly-increasing-$x$ control points in $[0, 1]^2$ (non-monotone / decreasing $y$ permitted), clamped flat outside $[x_0, x_{n-1}]$ and clamped to $[0, 1]$.
  2. **Parametric curve**: Pre-bakes a 4097-point `[0, 1]` lookup table during stage preparation from 16 smoothed 65-point single-band reference tables (`Shadows`, `Darks`, `Lights`, `Highlights` at $\pm 50, \pm 100$ in [`parametric_tables.h`](../src/domain/tone/parametric_tables.h)) composed with a 3-point Möbius linear-light domain warp for `split_shadow` / `split_midtone` / `split_highlight` and two-stage smooth interpolation.
  3. **Hue-preserving 3-channel mapping** (parametric & master curves): Evaluates $f(\max)$ and $f(\min)$ and interpolates the middle channel by $\text{mid}' = \min' + (\max' - \min') \cdot (\text{mid} - \min) / (\max - \min)$ without re-sorting when decreasing segments yield $\max' < \min'$.
  4. **Saturation refinement (`refine_saturation` in `[0, 100]`, master curve only)**: At `refine_saturation < 100`, blends `a = refine_saturation / 100` between the hue-preserving result and a luminance-delta gamut-clipped result using weights $W = (0.30, 0.59, 0.11)$ on ProPhoto + sRGB-TRC coordinates.
  5. **RGB channel curves**: Evaluate independently per channel in the same ProPhoto + signed sRGB TRC working space.
- **Exact bypass & GPU fallback**: Inactive or diagonal straight-line sub-stages perform zero redundant color-space conversions (byte-identical to having no curve). Active `hue_preserving` curves currently execute on CPU (`SONY2FUJI_GPU_FALLBACK_CURVES` under `Auto`; clean `SONY2FUJI_STATUS_UNSUPPORTED` / `SONY2FUJI_UNSUPPORTED_FORCE_GPU` under `Force`), while all `per_channel` Metal/D3D11/GLES GPU paths remain unchanged.

### Target HSL Sampling & Scopes (`hsl_probe.cpp`, `scopes.cpp`)

- Point/radius HSL sampling (`sony2fuji_hsl_probe*`) and waveforms/vectorscopes (`sony2fuji_scopes_*`) operate on processed pipeline buffers inside `lutools/src/domain/color/hsl_probe.cpp` and `scopes.cpp` (never duplicated in Swift/Kotlin/C#/Python).
- Read-only coordinate queries use `SessionReadSnapshot` ([`ffi/raw_focus_point_c.cpp`](../src/ffi/raw_focus_point_c.cpp)).

### Auto Adjust (`photo_auto_adjust.cpp`)

- `estimateAutoAdjust` suggests exposure, white balance, contrast, highlights/shadows, black/white points and a little vibrance from a 256 px metering grid of the decoded image. It always starts from the editor defaults for a new photo (`preview_display` exposure baseline, camera white balance), so the result depends only on the file and the scene hint.
- Highlights and shadows are evaluated with the rendering operator itself (`BasicToneV3Prepared`), and the white-balance suggestion is converted by the same solver as the picker (`Pipeline::solveRawNeutral`); neither formula is duplicated.
- The estimator deliberately under-corrects: absolute scene luminance (capture EV100) caps the lift of night and stage scenes, coloured bright areas mark sunset or candlelight and suppress white-balance and shadow changes, and blue daylight scenes are treated as sky rather than as a colour cast.
- It never lowers exposure when the starting point already is the camera's own brightness (`preview_display` baseline or a raster photo). Highlights are recovered with the highlights control instead. This covers the exposure control only: version 5 may also add contrast, so a photo filled by a bright sky can still end up somewhat darker than the camera JPEG.
- Processing version 5 RAW files use their own scene rules (`usesV5SceneRules`), calibrated against photos the owner had approved: the brightness target of the subject rises with the absolute scene luminance and is capped by the brightest tones, flat hazy daylight is lifted by the distance of its brightest tones from white (dense foliage is not haze), a frame that is mostly shade is lifted a little even when a small area is already white, night scenes keep the camera's brightness, bright daylight skies are held back with the highlights control and get a little contrast (more of both when a bright sky fills the frame), and pale colours get more vibrance. Versions 1-4 and raster photos keep the earlier rules.
- For the same files `refineRawWhiteBalance` adjusts the absolute temperature and tint after the gray estimate. It needs agreement between the picture and the camera's own values: a magenta cast is removed only when at least two of the gray, bright and dark areas show it and the as-shot tint is already high; a low daylight temperature moves part of the way towards 5200 K; direct sun above about 5500 K moves back towards it; and when the camera neutralised weak skylight (above about 6000 K) some of the blue and the afterglow is kept. In rooms and at night the gray estimate, solved to an absolute temperature and tint (`RawWhiteBalanceReading`), removes most of a green lamp cast and about half of a warm one, the latter only when the camera did not already treat the light as a lamp; orange street lamps at night move towards 3400 K. Foliage, flowers and stage light are left alone, a `sunset` hint keeps the warm light, and a `snow` hint is never taken for direct sun.
- `sony2fuji --auto-adjust` also raises the starting colour noise reduction for RAW files whose ISO, doubled for every stop of suggested exposure, reaches 2500. Luminance noise reduction stays at 0 because grain carries detail.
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
