# Scene-Linear DCP Camera Input Calibration (WP4)

This contract defines RawLab's **camera input profile** mode for ordinary 3-channel Bayer and X-Trans SDR RAW files in **processing version 4** (`processingVersion >= 4`). It is orthogonal to the existing display-referred `.rlook` film/DCP look pipeline in [color-contract.md](color-contract.md): a camera input profile calibrates sensor RGB into scene-linear working space, and any `.rlook` or CUBE look can stack on top of it unchanged.

---

## 1. Scope & Applicability

- **Supported**: 3-channel CFA SDR RAW files (Bayer and Fujifilm X-Trans) with `processing.version == 4`.
- **Rejected with typed `CameraInputProfileError` (`sony2fuji_camera_input_profile_error`)**:
  - `ProcessingVersion < 4` (`UnsupportedProcessingVersion` / `11`)
  - Raster inputs, LinearRaw DNG, 4-color sensors, Foveon/X3F normal mode, HDR camera RAW (`hdrCameraProfile` remains separate) (`UnsupportedSource` / `10`)
  - DNG 1.6+ (`DngVersionTooNew` / `13`) or non-identity DNG `AnalogBalance` / `CameraCalibration1/2` (`NonIdentityDngCalibration` / `12`)
  - Camera model mismatch against `UniqueCameraModel` (case-insensitive ASCII match: DNG `UniqueCameraModel`, or LibRaw `normalized_make + " " + normalized_model`) (`CameraModelMismatch` / `9`)
  - DNG 1.6 triple-illuminant DCPs (`TripleIlluminant` / `3`), custom illuminant 255 (`UnsupportedIlluminant` / `4`), `ProfileGainTableMap` (`UnsupportedStages` / `8`), oversized files > 128 MiB (`TooLarge` / `2`), singular/invalid matrices (`InvalidCalibration` / `5`), invalid HSV table dimensions/encoding (`InvalidTable` / `6`), non-monotonic tone curve (`InvalidToneCurve` / `7`), malformed TIFF/DCP (`Malformed` / `1`).

---

## 2. Scene-Linear Transform Order & Unbounded Invariants

Replaces LibRaw's embedded `rgb_cam` matrix in `RAWProcessor::process()` (after demosaicing and highlight blending, before exposure and downstream working-space stages):

1. **Dual-illuminant resolution (DNG Spec Chapter 6)**:
   - Calibrations (1 or 2) are sorted ascending by `dngIlluminantTemperature(illuminant)`.
   - From camera neutral `(g/r, 1, g/b)` (or explicit Kelvin/tint in temperature WB mode), solve white chromaticity `(x, y)` and correlated color temperature `T`, then interpolate `ColorMatrix`, `ForwardMatrix`, and `HueSatMap` using reciprocal-temperature (mired) weight `g = clamp((1/T - 1/T2) / (1/T1 - 1/T2), 0, 1)`.
   - **ForwardMatrix present**: white-balanced camera RGB → `ForwardMatrix(T)` → XYZ D50.
   - **ColorMatrix-only fallback**: white-balanced camera RGB → `Bradford(whiteXY -> D50) * inv(ColorMatrix(T)) * diag(camWhite)` → XYZ D50.
   - Cross-checked against Adobe DNG SDK `dng_color_spec` (`<= 1e-6`; measured `0.000000` on both FM and CM-only paths).
2. **XYZ D50 → Linear ProPhoto RGB**.
3. **Optional `HueSatMap(T)`** (`hue_sat_map`, default `true`): unbounded scene-linear evaluation. Table lookup coordinates are clamped to `[0, 1]`, while hue shift, saturation scale, and value scale act on unclamped linear values so `V > 1` HDR headroom and `S > 1` wide-gamut colors are preserved. Pixels with any negative ProPhoto channel pass through HSV tables unchanged and are counted once per pixel in `RAWInputProfileReport::outOfProPhotoPixels`. Non-finite channels pass through unchanged.
4. **Optional `LookTable`** (`look_table`, default `true`): same unbounded scene-linear evaluation (supporting both linear and sRGB encoding).
   - **Known intentional difference vs Adobe Camera Raw**: `LookTable` evaluates in scene-linear space before user exposure EV (whereas Adobe evaluates after exposure). Look tables with `val_divs > 1` will therefore differ from Camera Raw when user exposure EV is non-zero.
5. **Optional `ProfileToneCurve`** (`tone_curve`, default `false`): Adobe cubic spline resampled to 4097 points, with smooth linear overrange extension above `1.0` using the slope at `1.0`. Enabling this stacks with RawLab's display curve and is intended as an advanced "closer to Adobe look" option.
6. **Linear ProPhoto RGB → XYZ D50 → Bradford D50→D65 → Linear working space** (BT.709/sRGB or AdobeRGB as requested by `RAWProcessOptions`).
7. **Recorded-only metadata (D6)**: `BaselineExposureOffset` and `DefaultBlackRender` are parsed and exposed for inspection, never applied during scene-linear decode.

---

## 3. Caching, White Balance & Integrity

- **RAW cache key**: includes `input_profile` source, SHA-256 (or DNG embedded index + optional SHA-256), and all three stage toggles (`hue_sat_map`, `look_table`, `tone_curve`) in both the decoded RAW cache key and preview exposure anchor key.
- **SHA-256 tamper protection**: `dcp_file` profiles are pinned and hashed via `PinnedSourceFile` (`<= 128 MiB`). If the file at `path` is missing or its SHA-256 no longer matches `edits.input_profile.sha256`, the cache entry is evicted and decoding fails explicitly rather than silently rendering with replaced bytes.
- **Interactive WB**: linear 3×3 WB drag shortcut is automatically disabled when an input profile is active; half-size interactive preview uses the same DCP transform (flat-patch ΔE2000 `<= 0.5` vs full-size).
- **Licensing**: RawLab never bundles Adobe DCPs and never scans external Adobe directories.

---

## 4. Schema v25, `RFB1` TLV & Read-Only C ABI

- **Recipe JSON**: [edit-json-v25.schema.json](edit-json-v25.schema.json) adds optional `edits.input_profile` (`null` or absent = embedded matrix; default-elided so inactive recipes emit the lowest compatible schema version). See [edit-json.md](edit-json.md).
- **`RFB1` Binary TLV** (SDR-only, rejected in HDR frames):
  - `0x000E` `InputProfileSource` (`U32`: `0=None`, `1=DcpFile`, `2=DngEmbedded`)
  - `0x000F` `InputProfilePath` (nullable `Utf8`)
  - `0x0010` `InputProfileSha256` (nullable `Utf8`, 64-char lowercase hex)
  - `0x0011` `InputProfileName` (nullable `Utf8`)
  - `0x0012` `InputProfileCameraModel` (nullable `Utf8`)
  - `0x0013` `InputProfileDngIndex` (`U32`)
  - `0x0014` `InputProfileFlags` (`U32` bitmask: bit 0 `hue_sat_map`, bit 1 `look_table`, bit 2 `tone_curve`, max `0x07`)
- **Read-only C ABI** (`sony2fuji_c.h`, no new `sony2fuji_session_set_*` setters):
  - `sony2fuji_probe_camera_input_profile(dcp_path, raw_path, out_info)`
  - `sony2fuji_list_dng_embedded_profiles(dng_path, out_json_blob)`
