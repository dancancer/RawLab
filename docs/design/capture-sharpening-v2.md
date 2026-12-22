# RawLab Capture Sharpening v2 Design Specification

## Why

Capture sharpening (`raw_detail`) in Processing Version 4 (`FrontEndV4`) currently sits inside the bottom `Photo Processing Settings` popover as an opaque boolean toggle (`RAW 细节优化`) with hardcoded parameters (`sigma = 0.8`, `iterations = 3`, `maskLow = 2.0`, `maskHigh = 4.0`, `rangeTolerance = 0`, `clipGuardRadius = 3`), runs inside `RAWProcessor::Impl::process()` so parameter changes force full RAW re-demosaicing, and is silently skipped during `halfSize` interactive preview.

This design promotes Capture Sharpening to a first-class, RawTherapee-inspired interactive tool at the top of the **Detail** group while preserving 100% bit-exact compatibility for all existing `v1–v4` (`schema_version <= 26`) recipes.

## Locked Product Decisions

1. **Placement (Option A)**: Top card in the **Detail** group across all clients, ordered by pipeline stage: `Capture Sharpening [RAW Front-End] -> Denoise -> Sharpening [Post-Look]`. The bottom processing settings popover drops the duplicate toggle and shows a compact read-only status summary when applicable.
2. **Default & Global Preferences**:
   - New v4 RAW edits default to **enabled** with **Auto** radius.
   - Four-platform General Preferences expose:
     - `rawlab.defaultCaptureSharpeningEnabled` (`Bool`, default `true`)
     - `rawlab.defaultCaptureSharpeningRadiusMode` (`"auto" | "fixed"`, default `"auto"`)
     - `rawlab.defaultCaptureSharpeningRadiusPx` (`Double` in `[0.40, 1.50]`, default `0.80`)
   - Preferences apply only when opening a brand-new RAW with no saved edit record, injected via `EditorAdjustmentContext` so browsing untouched photos never marks them dirty or mutates existing edits.
3. **Full Scope**:
   - Decoupled post-demosaic cache + 1:1 viewport ROI preview (zero re-demosaicing on slider drag; fixes `halfSize` preview blind spot).
   - Interactive controls: Enable toggle, Radius (`0.40–1.50 px` + Auto EXIF diffraction/PSF estimator), Noise Protection Threshold (`0–100` + Auto SNR model), Mask Preview (white = sharpened, black = noise-protected, red tint = sensor clip guard), expandable Fine Adjustments (`Iterations 1–10`, `Anti-Ringing`, `Corner Radius Boost 0.00–0.50 px`).
   - Highway SIMD CPU acceleration + Metal / D3D11 / GLES 3.1 GPU Compute parity (`<= 2 DN`).
   - Edit JSON `schema_version = 27`, `RFB1` TLV tags (`0x0015–0x0019` SDR, `0x0810–0x0814` HDR camera development), C ABI read-only query & mask preview endpoints, CLI/MCP parity, and four-platform UI + 6-language localization.

## Domain Model & Algorithms (`lutools`)

### 1. Core Data Shapes

- `CaptureSharpeningRadiusMode`: `V4Legacy` (`0.80 px` bit-exact), `Auto`, `Manual`.
- `CaptureSharpeningThresholdMode`: `Auto` (`[2.0, 4.0]` SNR window), `Manual` (`[0, 100]` smooth mapping with `50 == [2.0, 4.0]`).
- `CaptureSharpeningConfig`: `{ enabled, radiusMode, radius, thresholdMode, threshold, iterations, antiRinging, cornerBoost }`.
- `CaptureSharpeningAutoSource`: `None`, `ExifDiffractionAndImage`, `ExifDiffractionOnly`, `ImageOnly`, `FallbackBaseline`.

### 2. Automatic Diffraction & PSF Radius Estimation

- **EXIF Diffraction Prior**: resolves aperture $N$ (`imgdata.other.aperture`) and pixel pitch $p_{\mu\text{m}}$ (DNG/EXIF focal-plane resolution or sensor format crop factor + active pixel diagonal). Airy equivalent Gaussian sigma at $\lambda = 0.55\ \mu\text{m}$ is $\sigma_{\text{diff}} = 0.231 \cdot N / p_{\mu\text{m}}$, combined in quadrature with sensor baseline $\sigma_{\text{base}}$ (Bayer `0.62 px`, X-Trans `0.66 px`).
- **Image-Driven PSF Probe**: across high-SNR, non-clipped tiles (top 15% sharpest in-focus tiles, ignoring out-of-focus bokeh), measures gradient ratio $\|\nabla (G_{0.6} * Y)\|_2 / \|\nabla (G_{1.5} * Y)\|_2$ to infer empirical $\sigma_{\text{img}} \in [0.45, 1.35]$, working even on unchipped manual lenses (`aperture == 0`).
- **Deterministic Fusion**: computed once on the full-resolution sensor grid independent of thread count or viewport ROI; fused result clamped to `[0.45, 1.50]`, with `0.80 px` fallback when no signal is available.

### 3. Radial Corner Radius Boost

- When `cornerBoost == 0`, executes the exact v4 single-kernel path (zero overhead, bit-exact).
- When `cornerBoost > 0`, blends two separable Gaussian kernels ($\sigma_0$ and $\sigma_1 = \sigma_0 + \Delta\sigma$) via normalized radial weight $w(x,y) = \operatorname{smoothstep}(0.25, 1.0, r / R_{\max})$ using the exact linear adjoint $K^T v = G_{\sigma_0} * ((1-w) v) + G_{\sigma_1} * (w v)$ to preserve RL positivity, energy conservation, bounded band halo, and thread-count invariance.

### 4. Post-Demosaic Cache Decoupling & GPU/SIMD Acceleration

- Splits `RAWProcessor` decode into post-demosaic pre-sharpen capture (`uint16[3]`/linear sensor + 1-bit `CaptureClipMask` + `LumaNoiseFit` + `AutoPsfEstimate`) and Stage 3 Capture Sharpening.
- Desktop (`<= 64 MP`, memory-budget admitted): holds transient pre-sharpen snapshot while the tool is active (released on tool leave, photo switch, or memory pressure) so slider drags incur `0` extra demosaics.
- Large RAW (`> 64 MP` to `200 MP`) and mobile (`48/64 MiB` cap): uses bounded viewport ROI pre-sharpen tile (`<= 16 MiB`) for interactive dragging and banded full-frame commit on release.
- CPU path accelerated via Google Highway SIMD; GPU Compute implemented for Metal, D3D11, and GLES 3.1 with `<= 2 DN` parity against CPU reference.

## Persistence & Wire Contracts

- **Edit JSON**:
  - `schema_version <= 26`: `"raw_detail": "on" | "off"` unchanged; absent `capture_sharpening` decodes as `radius_mode = "v4_legacy"` (`0.80 px`) for bit-exact historical fidelity.
  - `schema_version = 27`: adds `edits.capture_sharpening` (SDR) and `input.camera_development.capture_sharpening` (HDR session mode). Minimal-compatible emission preserves `<= v23` when unmodified or simple `raw_detail: "off"`.
- **RFB1 TLV** ([params_binary_tlv.h](../../lutools/src/domain/recipe/params_binary_tlv.h)):
  - SDR: `0x0015` (`CaptureSharpeningFlags`), `0x0016` (`Radius`), `0x0017` (`Threshold`), `0x0018` (`Iterations`), `0x0019` (`CornerBoost`).
  - HDR Camera Development: `0x0810–0x0814`.
- **C ABI** ([sony2fuji_c.h](../../lutools/include/sony2fuji/ffi/sony2fuji_c.h)):
  - No new `sony2fuji_session_set_*` sticky setters (all edit parameters flow through `CanonicalEditRecipe` JSON / `RFB1` TLV per ABI header freeze).
  - Additive read-only query `sony2fuji_session_get_capture_sharpening_report` and mask preview renderer `sony2fuji_session_render_capture_sharpening_mask_preview`, with `Shared/fixtures/abi-layout-v1.json` regenerated.

## Milestones & Verification

- **M1**: Core DSP (`capture_sharpening_psf`, threshold mapping, radial `cornerBoost`, mask preview, Highway SIMD) + deterministic 200% visual & numerical comparison report on real multi-camera RAWs.
- **M2**: Schema `v27`, JSON/TLV/C ABI, CLI, `rawlab_mcp`, and `Shared/fixtures` parity + `scripts/ci` contract gates.
- **M3**: Post-demosaic cache decoupling (`demosaicCount` delta == `0`), `halfSize` blind-spot fix, HDR Camera RAW v4 parity, and Metal / D3D11 / GLES 3.1 GPU shaders (`<= 2 DN`).
- **M4**: `Shared/RawLabKit` + parallel four-platform UI (macOS, iOS, Android, Windows), General Preferences, Transfer/Reset integration, and 6-language localization.
- **M5**: Full CI contracts, live macOS build/smoke, audit trail verification, and `R-GOV-1` review readiness.
