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
| Admitted camera models | `DP1S` / `SIGMA DP1S`, models matching `"Merrill"`, models matching `"Quattro"` / `"quattro"` | All models (including SD9/SD10/SD14/SD15/DP1/DP2/DP2x not admitted by `normal-v1`) |
| `sony2fuji_x3f_default_mode` | `SONY2FUJI_X3F_MODE_NORMAL` when bridge enabled and `x3fModelSupported()` matches | `SONY2FUJI_X3F_MODE_LEGACY` otherwise (or if not `"FOVb"`) |
| Sensor-relative `exposure_ev` / WB | Rejected on unsupported/incompatible saved states (`RawExposureMode::Scene` and custom WB follow `normal-v1` calibrated stage) | Legacy sensor / LibRaw WB path |
| `edits.input_profile` (DCP) | Rejected (`edit_recipe_json.cpp` disallows `input_profile` with `normal-v1`) | Rejected (`raw_processor_metadata.cpp` rejects all `is_foveon` inputs with `CameraInputProfileError::UnsupportedSource`) |
| HDR pipeline | Not supported (`hdr_raster`/`raw` Bayer/ProRAW/DNG only) | Not supported in HDR |

## 2. Pipeline Routing & Color Encoding (`rawlab_x3f.h`)

`x3f_processor.cpp` selects `pipeline` (`0..2`) from decoded `RAWProcessor::getCameraModel()`:

| Camera Family | Pipeline ID | Output Encoding (`rawlab_x3f_image::encoding`) | Saved X3F Metadata / Profile Guard |
| :--- | :--- | :--- | :--- |
| `DP1S` / `SIGMA DP1S` | `0` | `1` (display-encoded sRGB `f32`, linearized via `removeSRGBGamma`) | Validated against bundled [`dp1s-v1.json`](../x3f-bridge/profiles/dp1s-v1.json); unsupported saved controls or mismatched active crop return failure without fallback |
| `*Quattro*` / `*quattro*` | `1` | `1` (display-encoded sRGB `f32`) | Native AsShot; SPPA adjustments compared against neutral [`quattro-neutral-v1.json`](../x3f-bridge/profiles/quattro-neutral-v1.json); non-neutral SPPA adjustments are rejected explicitly |
| `*Merrill*` | `2` | `1` (display-encoded sRGB `f32`) | Merrill SPP path; unsupported color modes or sharpness/Fill Light/color wheel adjustments reject cleanly |

- **Encoding & gamma contract**: All three active `x3f-bridge` pipelines emit `encoding: 1` (display-encoded sRGB `f32`, finite everywhere), and `x3f_processor.cpp` strictly requires `decoded.encoding == 1` before linearizing via `GammaConverter::removeSRGBGamma()` (rejecting any non-`1` encoding as `"Invalid native X3F pixel contract"`).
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
