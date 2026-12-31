# HDR Color Contract (`rawlab_hdr`)

Reference specification for RawLab's dual-plane HDR rendering, container provenance, headroom preservation, gain-map JPEG/HEIF export, and Camera RAW / ProRAW HDR ingestion.

- C ABI: [`lutools/include/sony2fuji/ffi/sony2fuji_hdr.h`](../include/sony2fuji/ffi/sony2fuji_hdr.h)
- Rendering & pipeline: [`lutools/src/pipeline/hdr/hdr_rendering.cpp`](../src/pipeline/hdr/hdr_rendering.cpp), [`hdr_pipeline.cpp`](../src/pipeline/hdr/hdr_pipeline.cpp), [`hdr_display.cpp`](../src/pipeline/hdr/hdr_display.cpp), [`hdr_stream.cpp`](../src/pipeline/hdr/hdr_stream.cpp)
- Codecs & containers: [`lutools/src/codecs/hdr/hdr_jpeg.cpp`](../src/codecs/hdr/hdr_jpeg.cpp), [`hdr_heif.cpp`](../src/codecs/hdr/hdr_heif.cpp), [`hdr_image_apple.mm`](../src/codecs/hdr/hdr_image_apple.mm), [`hdr_image_portable.cpp`](../src/codecs/hdr/hdr_image_portable.cpp), [`lutools/src/codecs/raw/proraw_source.cpp`](../src/codecs/raw/proraw_source.cpp)

---

## 1. Working Spaces & Dual-Plane Representation

| Plane | Pixel Format (`sony2fuji_hdr_pixel_format`) | Colorimetric Space | `SONY2FUJI_HDR_RGB32F_LINEAR` Invariant |
| :--- | :--- | :--- | :--- |
| **HDR Plane** (`hdr`) | `SONY2FUJI_HDR_RGB32F_LINEAR` (`float32 x 3`) | Linear BT.709 / sRGB primaries (`1.0` = SDR diffuse white, values `> 1.0` carry specular/highlight headroom) | Finite everywhere; no `[0, 1]` clipping prior to final export |
| **SDR Plane** (`sdr`) | `SONY2FUJI_HDR_RGB8_SRGB` or `RGB32F_LINEAR` | Display-referred / linear sRGB base rendition | Preserves unmodified original pixels when all edits are neutral (`editRange` short-circuit) |

**Container & Color Support (`sony2fuji_hdr_container_kind`, `sony2fuji_hdr_color_space`)**:
- Containers: `JPEG` (Ultra HDR / ISO / XMP / Apple gain map), `HEIF` (`hdr_heif`), `CAMERA_RAW`, `PRORAW`.
- Declared primaries (`SONY2FUJI_HDR_COLOR_*`): `sRGB`, `Display P3`, `BT.2020`.
- `source_headroom_kind`: `UNKNOWN (0)`, `DECLARED (1)` (written from parsed gain-map metadata without scanning pixels), `MEASURED (2)` (computed across linear HDR luminance when metadata headroom is absent or after pixel edits).

---

## 2. HDR Processing Versions (`rawlab_hdr`, `1..10`)

Mapped 1:1 from [`sony2fuji_hdr.h`](../include/sony2fuji/ffi/sony2fuji_hdr.h) and `HDRRenderOptions::processingVersion`:

| Version | Constant | Capabilities Added |
| :--- | :--- | :--- |
| `1` | `SONY2FUJI_HDR_PROCESSING_VERSION` | Relative WB (`relative_temperature` `[2000, 50000]`, `relative_tint` `[-150, 150]`), `exposure_ev` `[-4, 4]`, basic SDR/HDR tone (`contrast`, `highlights`, `shadows`, `saturation`), geometry |
| `2` | `SONY2FUJI_HDR_PROCESSING_TONE_VERSION` | `black_point`, `white_point`, master logarithmic tone curve (`Pinned` endpoints, `[-8, +8]` stops) |
| `3` | `SONY2FUJI_HDR_PROCESSING_COLOR_VERSION` | `vibrance`, HSL mixer, Color Grading v1 (`shadows`, `midtones`, `highlights`) |
| `4` | `SONY2FUJI_HDR_PROCESSING_RENDITION_VERSION` | `peak_limit_ev` `[0, 6]` (smooth highlight compression above `knee = max(1, peak * 0.5)`) and independent SDR base adjustments (`sdr_exposure_ev`, `sdr_contrast`, `sdr_saturation`) |
| `5` | `SONY2FUJI_HDR_PROCESSING_EFFECTS_VERSION` | Effects (`vignette`, `grain`, etc.) |
| `6` | `SONY2FUJI_HDR_PROCESSING_DETAIL_VERSION` | Detail (`sharpening`, `clarity`, `dehaze`, `denoise`) |
| `7` | `SONY2FUJI_HDR_PROCESSING_LOOK_VERSION` | 3D LUT / Look (`path`, SHA-256 verified, `strength` `[0, 2]`) |
| `8` | `SONY2FUJI_HDR_PROCESSING_CHANNEL_CURVES_VERSION` | Per-channel RGB logarithmic curves (`Pinned` endpoints) |
| `9` | `SONY2FUJI_HDR_PROCESSING_V2_GRADING_CURVE_VERSION` | Parametric tone curve, Color Grading v2 (`global`, `blending`, `balance`), `output_sharpening`, `FreeY` curve endpoints |
| `10` | `SONY2FUJI_HDR_PROCESSING_FREE_CURVE_X_VERSION` | Free curve endpoint `x` and `y` (`ToneCurveEndpoints::Free`) |

---

## 3. Core Color & Tone Stage Contract (`hdr_rendering.cpp`)

1. **Neutral Fast-Path**: When exposure/WB/tone/color/look/rendition are all at defaults, `editRange` skips pixel modification (exact identity) and only computes `contentMax` if requested.
2. **Relative White Balance (`hdrRelativeWhiteBalance`)**: `6500K / tint 0` is exact `(1, 1, 1)` identity. Warmth and tint multiply linear RGB symmetrically in chromaticity space without `[0, 1]` clipping.
3. **Logarithmic Tone & Channel Curves (`v2`, `v8`, `v9`, `v10`)**:
   - Curves map log2 scene luminance/channel intensity normalized over `[-8, +8]` stops (`u = (log2(v) + 8) / 16`).
   - `v9` applies `ToneCurveParametricLut` then `ToneCurveLut`; channel curves (`v8+`) preserve values outside `[-8, +8]` stops untouched.
4. **HDR Vibrance & HSL (`v3+`)**: Hue/chroma operates against Rec.709 luminance (`0.2126R + 0.7152G + 0.0722B`), computing unbounded `spread = max - min` and linear lightness gain `2^(L/100)` so HDR highlights retain positive headroom.
5. **Auto Exposure (`sony2fuji_hdr_auto_exposure`)**: Evaluates target brightness in linear HDR headroom while respecting `maxSourcePixels` and finite bounds (`SONY2FUJI_HDR_REASON_NONFINITE` on non-finite input).
6. **Look Transfer (`v7+`)**: `HDRLook` (`hdr_look.cpp`) parses `.cube`/`.rlook` via 8-entry `ParsedResourceCache` with SHA-256 verification and runs both SDR-domain and extended-headroom paths identically across CPU and GPU backends.

---

## 4. Camera RAW & ProRAW HDR Paths

| Source | Ingress Implementation | Key Contract |
| :--- | :--- | :--- |
| **Bayer / Camera RAW** | `hdr_pipeline.cpp`, `CameraRawDevelopmentSpec` | Decodes with `ProcessingVersion` `1..5` (`raw_detail`, lens correction, optional WP4 DCP `camera_profile` under `v4+`, optional hardware AI denoise); supports lazy SDR materialization via `sony2fuji_hdr_decode_camera_raw_lazy_json` + `sony2fuji_hdr_ensure_sdr` |
| **Apple ProRAW (`Linear DNG`)** | `lutools/src/codecs/raw/proraw_source.cpp`, `hdr_image_portable.cpp` | Decodes Adobe/Apple Linear DNG (`SONY2FUJI_HDR_CONTAINER_PRORAW`) without CPU sRGB round-tripping prior to HDR plane synthesis; rejects non-ProRAW Bayer DNGs routed exclusively to ProRAW endpoints |
| **GPU Execution** | `hdr_gpu_facade.cpp`, `backends/gpu/{metal,gles,d3d11}/*_hdr*` | Tile-banded GPU dispatch (`hdr_gpu_band_runners.h`) matching CPU output within numeric acceptance bounds (`AUTO` falls back to CPU on capability miss; `FORCE` fails explicitly) |

---

## 5. Export, Streaming & Memory Admission

| Feature | Implementation | Contract / Memory Bound |
| :--- | :--- | :--- |
| **Adaptive HDR HEIF** | `lutools/src/codecs/hdr/hdr_heif.cpp`, `hdr_heif_color.cpp` | Supports 10-bit PQ/HLG + ISO 21496-1 / Apple gain-map HEIF across `sRGB` and `Display P3` (`SONY2FUJI_HDR_COLOR_*`) |
| **Ultra HDR / Gain-Map JPEG** | `lutools/src/codecs/hdr/hdr_jpeg.cpp`, `jpeg_mpf.cpp` | Encodes with pinned `libultrahdr` (2.0.2); honors `jpeg_quality`, EXIF orientation once, MPF secondary gain-map box, and optional `peak_limit_ev` |
| **Direct Single-Plane Export** | `sony2fuji_hdr_render_export_{jpeg,heif,sdr}_json` | Renders and exports one plane at a time without retaining both edited full-size planes simultaneously |
| **Streamed Raster Export** | `hdr_stream.cpp`, `sony2fuji_hdr_export_raster_stream_json` | Streams HDR JPEG/HEIF through bounded row decoding + `sdr_memory_admission` into Ultra HDR JPEG without holding full-resolution `float32` buffers in memory |
| **Host Memory Admission** | `lutools/src/platform/host_memory_budget.*`, `sdr_memory_admission.*` | Enforces physical-RAM admission ceilings (`kMaxSourcePixels`) before allocating full-frame dual planes (`SONY2FUJI_HDR_REASON_OUT_OF_MEMORY`) |

---

## 6. Verification

```bash
ctest --test-dir lutools/build-macos --output-on-failure -L hdr
```

See also [`lutools/tests/hdr/CMakeLists.txt`](../tests/hdr/CMakeLists.txt) and [`lutools/tests/hdr_codec/README.md`](../tests/hdr_codec/README.md).
