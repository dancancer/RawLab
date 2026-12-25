# X3F Rendering Reference (`normal-v1` vs `legacy`)

Defines how `lutools` detects, admits, and renders Sigma Foveon X3F (`FOVb`) RAW files through `X3fMode::Normal` (`normal-v1`) versus `X3fMode::Legacy` (`legacy`).

- Bridge crate & C ABI: [`lutools/x3f-bridge/README.md`](../x3f-bridge/README.md), [`lutools/x3f-bridge/rawlab_x3f.h`](../x3f-bridge/rawlab_x3f.h)
- C++ adapter & session API: [`lutools/src/codecs/raw/x3f_processor.cpp`](../src/codecs/raw/x3f_processor.cpp), [`lutools/src/pipeline/sdr/pipeline_x3f.cpp`](../src/pipeline/sdr/pipeline_x3f.cpp)
- CMake toolchain integration: [`lutools/cmake/x3f.cmake`](../cmake/x3f.cmake)

## 1. Mode Matrix

| Surface / Behavior | `normal-v1` (`X3fMode::Normal`) | `legacy` (`X3fMode::Legacy`) |
| :--- | :--- | :--- |
| Decoder & tone engine | Pinned Rust bridge (`rawlab-x3f` / `x3fuse-core` `00f9ef206a2d629bca35ceead4b3951833b85d3d`) via `rawlab_x3f_decode()` | LibRaw Foveon path (`RAWProcessor`) |
| Input signature | File must start with `"FOVb"` magic bytes (`hasX3fSignature`) | Standard LibRaw / non-X3F RAW |
| Admitted camera models | Sigma Classic (`DP1`, `DP1S`, `DP1X`, `DP2`, `DP2S`, `DP2X`, `SD9`, `SD10`, `SD14`, `SD15`), Merrill (`SD1`, `SD1/DP1/DP2/DP3 Merrill`), and Quattro (`dp0`–`dp3 Quattro`, `sd Quattro`, `sd Quattro H`) | All models (including non-Sigma Foveon such as `Polaroid x530`) |
| `sony2fuji_x3f_default_mode` | `SONY2FUJI_X3F_MODE_NORMAL` when bridge enabled and `x3fModelSupported()` matches | `SONY2FUJI_X3F_MODE_LEGACY` otherwise (or if not `"FOVb"`) |
| Sensor-relative `exposure_ev` / WB | Rejected on unsupported/incompatible saved states (`RawExposureMode::Scene` and custom WB follow `normal-v1` calibrated stage) | Legacy sensor / LibRaw WB path |
| `edits.input_profile` (DCP) | Rejected (`edit_recipe_json.cpp` disallows `input_profile` with `normal-v1`) | Rejected (`raw_processor_metadata.cpp` rejects all `is_foveon` inputs with `CameraInputProfileError::UnsupportedSource`) |
| HDR pipeline | Not supported (`hdr_raster`/`raw` Bayer/ProRAW/DNG only) | Not supported in HDR |

## 2. Pipeline Routing & Color Encoding (`rawlab_x3f.h`)

`x3f_processor.cpp` selects `pipeline` (`0..2`) from decoded `RAWProcessor::getCameraModel()`:

| Camera Family | Pipeline ID | Output Encoding (`rawlab_x3f_image::encoding`) | Saved X3F Metadata / Profile Guard |
| :--- | :--- | :--- | :--- |
| Classic (`DP1`, `DP1S`, `DP1X`, `DP2`, `DP2S`, `DP2X`, `SD9`, `SD10`, `SD14`, `SD15`) | `0` | `1` (display sRGB `f32`) or `2` (extended-linear sRGB `f32`, `[0, 16]`) | CAMF scene calibration (`classic_highlight` on TRUE sensors, `highlight_recovery` on pre-TRUE `SD9`/`SD10`/`SD14`) with [`dp1s-v1.json`](../x3f-bridge/profiles/dp1s-v1.json); finite EV clamped to `[-8, 8]`, positive RGB color-wheel gains, contrast/shadows clamped to `[-0.5, 0.5]`, saturation/highlights clamped to `[-2, 2]`, Fill Light clamped to `[-0.5, 0.6]`; sharpness and unknown extension slots ignored |
| Quattro (`dp0`–`dp3 Quattro`, `sd Quattro`, `sd Quattro H`) | `1` | `1` (display sRGB `f32`) or `2` (extended-linear sRGB `f32`, `[0, 16]`) | Native AsShot renderer with CAMF sRGB fallback; uses camera AsShot regardless of saved SPPA edits |
| Merrill (`SD1`, `SD1/DP1/DP2/DP3 Merrill`) | `2` | `1` (display sRGB `f32`) or `2` (extended-linear sRGB `f32`, `[0, 16]`) | Native SPP-style renderer (original `SIGMA SD1` shares the `1.0 / 0.55` WB count scale) with automatic fallback to native Merrill / CAMF sRGB when SPP denoise does not admit FPN or non-HI modes; finite exposure, contrast, shadows, highlights, and saturation clamped to `[-2, 2]`; sharpness, Fill Light, color wheel, and unknown extensions ignored |

- **Encoding & gamma contract**: All three `x3f-bridge` pipelines emit `encoding: 1` (display-encoded sRGB `f32`, linearized once via `GammaConverter::removeSRGBGamma()`) when highlights stay below the knee, or `encoding: 2` (extended-linear sRGB `f32`, `[0, 16]`) when highlights approach or exceed display white by fusing C¹-smooth scene-linear headroom via `highlight_extend.rs`. `x3f_processor.cpp` accepts `1` or `2` (rejecting any other value as `"Invalid native X3F pixel contract"`), passes `encoding: 2` without clamping `1.0` so Exposure, `BasicToneV3` Highlights, Local Masks, Film LUTs, and exports recover highlight detail without re-decoding, and uses raw cache key `:x3f-v4:`.
- **Camera white balance name**: cameras and CAMF lists spell some settings differently (`Shadow`/`Shade`, `Florescent`/`Fluorescent`, `Sunlight`/`Daylight`). `x3f_get_wb` in the patched `x3f-sys` returns the spelling that has calibration data, so SPP, color mode, highlight and saved-adjustment steps all use the same one. A Merrill or Quattro setting without any calibration (`ColorTemp`, `Monochrome`, unknown names and codes) renders with the first of `Auto`, `Sunlight`, `Daylight` that has it; otherwise the decode fails with `missing white-balance calibration`. The replacement is not silent: after a successful render `sony2fuji_session_x3f_error()` returns, for example, `White balance "ColorTemp" has no calibration in this file; rendered with "Auto"`, and the desktop diagnostics record it with `exactPreviewRendered`. It stays until the next render on the session. Classic files have no replacement: a `Monochrome` setting still fails in `normal-v1`.
- **Non-Sigma Foveon**: Cameras without CAMF white-balance calibration (e.g., `Polaroid x530`) remain `legacy` by default and reject explicit `normal-v1` requests.

### Display-linear exposure vs SPP scene-domain exposure

Because RawLab caches the `EV 0` display-referred extended-linear output (`D = T(v)` plus `> 1.0` highlight headroom) for zero-redecode interactive editing, RawLab's Exposure slider multiplies display-linear RGB by `2^ev` (`0.25x` at `-2 EV`) *after* SPP's nonlinear contrast S-curve `T(·)`. Sigma Photo Pro applies Exposure in scene-linear space *before* `T(·)`, attenuating unclipped shadows and midtones by roughly `-2.6` to `-2.9 EV` (`~0.14x`) at `-2 EV` while attenuating clipped highlights by only `-0.66` to `-1.30 EV`. At `-2 EV`, RawLab therefore keeps unclipped shadows and midtones `~0.6–0.9 EV` brighter and softer-contrast than SPP while preserving `> 1.0` highlight detail. Pair negative Exposure with a slight Contrast increase (or pull Exposure an additional `-0.5` to `-0.8 EV` with Highlights/Shadows) to match SPP's steeper `-2 EV` darkening.
- **Orientation invariant**: `rawlab_x3f_decode` emits decoded pixel buffers with `orientation` (`1..8`); `x3f_processor.cpp` maps LibRaw `flip` to EXIF orientation once and applies the transpose/mirror switch without double-applying EXIF orientation.
- **Cancelation**: `X3fCancellation` polls `processingCancellation` every 10 ms and invokes `rawlab_x3f_cancel()`. On return code `4`, no pixel buffer (`pixels == NULL`, `sample_count == 0`) is published.
- **Memory & thread budget**: `x3f_processor.cpp` pushes `CpuExecutor::subBudget()` via `rawlab_x3f_set_max_threads()` before `rawlab_x3f_decode()` (capped `[1, 8]` by default, or `SONY2FUJI_MAX_THREADS` up to `64`).

## 3. Platform & Build Matrix (`lutools/cmake/x3f.cmake`)

| Flag / Target | Default / Contract |
| :--- | :--- |
| `SONY2FUJI_ENABLE_X3F` | `ON` on macOS (`APPLE AND NOT IOS`); `OFF` elsewhere by default |
| `RAWLAB_X3F_RUST_TARGET` | Auto-detected for native desktop builds; **required** for cross-compilation (`IOS`, `ANDROID`, Windows cross builds) |
| `RAWLAB_COLLECT_X3F_LICENSES` | `ON` — invokes `collect_licenses.py` to produce `x3f-licenses.txt` and `x3f-rust-licenses/` |
| Recipe & C ABI | `schema_version == 7` (X3F-specific) and `schema_version >= 17` accept `"x3f_mode": "normal-v1" \| "legacy"`; C ABI exposes `sony2fuji_session_set_x3f_mode()` and `sony2fuji_x3f_default_mode()` |

## 4. Verification

```bash
ctest --test-dir lutools/build-macos --output-on-failure -R "x3f_render|x3f_bridge_contracts|x3f_parallel_contracts|x3f_decoder_contracts"
```
