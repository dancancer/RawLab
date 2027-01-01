# Scene-Linear Camera Input Profile Contract (DCP)

Defines the scene-linear `.dcp` / DNG embedded camera calibration contract supported by `lutools` under `usesFrontEndV4()` (`ProcessingVersion::FrontEndV4` = `4` and `ProcessingVersion::BasicV5` = `5`).

- Core header & implementation: [`lutools/include/sony2fuji/camera_input_profile.h`](../include/sony2fuji/camera_input_profile.h), [`lutools/src/domain/color/camera_input_profile.cpp`](../src/domain/color/camera_input_profile.cpp)
- C ABI inspection & TLV wire format: [`lutools/include/sony2fuji/ffi/sony2fuji_c.h`](../include/sony2fuji/ffi/sony2fuji_c.h), [`lutools/src/ffi/camera_input_profile_c.cpp`](../src/ffi/camera_input_profile_c.cpp), [`lutools/src/domain/recipe/params_binary_tlv.h`](../src/domain/recipe/params_binary_tlv.h)
- JSON schema contract: [`lutools/docs/edit-json.md`](edit-json.md) (`schema_version >= 25`)

## 1. Admission Boundaries

| Rule | Accepted Domain | Error / Rejection Behavior |
| :--- | :--- | :--- |
| Processing version | `usesFrontEndV4()` (`FrontEndV4` = `4`, `BasicV5` = `5`) | Older versions (`1`, `2`, `3`) fail with `CameraInputProfileError::UnsupportedProcessingVersion` |
| Input source type | Linear Bayer / multi-sample RAW (`raw`); not `raster`, not HDR, not `normal-v1` X3F | Fails with `UnsupportedSource` |
| Illuminant count | 1 (single-illuminant) or 2 (dual-illuminant, sorted ascending by `temperatureK`) | `0` or invalid -> `InvalidCalibration`; `3` -> `TripleIlluminant`; unsupported DNG illuminant tag -> `UnsupportedIlluminant` |
| Binary size & container | Standalone `.dcp` `<= maxDcpSourceBytes` (`128 MiB`, `128u * 1024u * 1024u` in `dcp_compiler.h`); DNG `Calibration1`/`Calibration2` must match `CameraCalibrationSignature` / `ProfileCalibrationSignature` | Oversized -> `TooLarge`; non-identity calibration -> `NonIdentityDngCalibration` |
| DNG compatibility version | Standard Adobe DNG DCP versions supported by parser | Newer unsupported version -> `DngVersionTooNew` |
| Camera model match | `UniqueCameraModel` empty (wildcard) or matching decoded RAW `UniqueCameraModel` | Mismatch -> `CameraModelMismatch` |
| Unsupported DNG stages | Unsupported look/hue/tone or extra DNG 1.7+ stages | Rejected with `UnsupportedStages` / `InvalidTable` / `InvalidToneCurve` |

## 2. Scene-Linear Transform Contract

For scene-linear white-balanced camera RGB $\mathbf{c}_{wb}$, `ResolvedInputTransform::applyPixel()` evaluates the following sequence **before** RawLab white-point/tint, exposure EV, and scene neutral tone/gamut mapping:

1. **Illuminant interpolation**: When 2 calibrations exist, compute mired weight $w_1 \in [0, 1]$ from resolved `temperatureK` between `calibrations[0]` and `calibrations[1]`; interpolate `ColorMatrix`, optional `ForwardMatrix`, and optional `HueSatMap`.
2. **Camera $\to$ Linear ProPhoto RGB (`ROMM`, D50)**:
   - Prefer `ForwardMatrix` $\to$ XYZ D50 $\to$ Linear ProPhoto when present (`usedForwardMatrix == true`).
   - Otherwise adapt interpolated `ColorMatrix` via chromatic adaptation at resolved `(whiteX, whiteY)` to XYZ D50 $\to$ Linear ProPhoto.
3. **Optional `HueSatMap`** (`hueSatMap == true` and table present): Evaluated in unbounded ProPhoto HSV space via `applyUnboundedHsvTable()`. Negative out-of-ProPhoto values bypass HSV lookup unchanged and increment `outOfProPhotoCount` when provided.
4. **Optional `LookTable`** (`lookTable == true` and table present): Evaluated in ProPhoto HSV space after `HueSatMap`.
5. **Optional `ToneCurve`** (`toneCurve == true` and `tone` present, Adobe spline resampled to 4097 samples): Applied cleanly with unbounded linear extrapolation above `1.0` using `toneSlopeAtOne`.
6. **Linear ProPhoto $\to$ Linear BT.709 / sRGB**: Multiplied by `proPhotoToLinearSrgb` without `[0, 1]` clamping.

> **Exposure invariant**: `BaselineExposureOffset` (`baselineExposureOffset`) and `DefaultBlackRender` are parsed for profile identity metadata (`D6`) and **never** added to `exposure_ev` or black-level decoding.

## 3. Data & Wire Representations

### 3.1 Edit JSON (`schema_version >= 25`)

Placed at `edits.input_profile` (nullable). Refer to [`lutools/docs/edit-json.md`](edit-json.md) and [`lutools/docs/edit-json-v25.schema.json`](edit-json-v25.schema.json):

| Field | `dcp_file` | `dng_embedded` | Type / Notes |
| :--- | :--- | :--- | :--- |
| `source` | `"dcp_file"` | `"dng_embedded"` | Required selector |
| `path` | Required string | Must be absent/`null` | Path to `.dcp` file |
| `sha256` | Required 64-hex lowercase | Optional 64-hex lowercase | Binary profile SHA-256 digest |
| `dng_profile_index` | Must be absent/`null` | Required integer (`0..1024`) | `0` = IFD0 primary; `>= 1` = `ExtraCameraProfiles` (tag `50933`) |
| `profile_name` | Optional string | Optional string | Identity metadata |
| `unique_camera_model` | Optional string | Optional string | Target model identifier |
| `hue_sat_map` | Optional bool (default `true`) | Optional bool (default `true`) | Toggle `HueSatMap` |
| `look_table` | Optional bool (default `true`) | Optional bool (default `true`) | Toggle `LookTable` |
| `tone_curve` | Optional bool (default `false`) | Optional bool (default `false`) | Toggle `ToneCurve` |

### 3.2 Binary Params TLV (`RFB1` v1)

Defined in [`lutools/src/domain/recipe/params_binary_tlv.h`](../src/domain/recipe/params_binary_tlv.h) and encoded/decoded via `sony2fuji_apply_params_binary`:

| Tag | Field | Wire Type | Notes |
| :--- | :--- | :--- | :--- |
| `0x000E` | `input_profile.source` | `uint8` | `0 = none`, `1 = dcp_file`, `2 = dng_embedded` |
| `0x000F` | `input_profile.path` | UTF-8 string | File path for `dcp_file` |
| `0x0010` | `input_profile.sha256` | UTF-8 string | 64-char lowercase hex SHA-256 |
| `0x0011` | `InputProfileName` (`profile_name`) | UTF-8 string | Optional metadata |
| `0x0012` | `InputProfileCameraModel` (`unique_camera_model`) | UTF-8 string | Optional metadata |
| `0x0013` | `InputProfileDngIndex` (`dng_profile_index`) | `int32` | `-1` if unset; `0..1024` for `dng_embedded` |
| `0x0014` | `input_profile` flags | `uint8` bitmask | Bit 0: `hue_sat_map`, Bit 1: `look_table`, Bit 2: `tone_curve` |

## 4. C ABI & CLI Reference

### 4.1 Read-Only C ABI (`sony2fuji_c.h`)

| Symbol | Purpose |
| :--- | :--- |
| `sony2fuji_camera_input_profile_error` | Enum `SONY2FUJI_INPUT_PROFILE_OK` (`0`) .. `SONY2FUJI_INPUT_PROFILE_DNG_VERSION_TOO_NEW` (`13`) |
| `sony2fuji_camera_input_profile_info` | Versioned (`SONY2FUJI_CAMERA_INPUT_PROFILE_INFO_VERSION == 1u`) metadata, illuminants, `SONY2FUJI_INPUT_PROFILE_FLAG_*` bitmask (`FORWARD_MATRIX`, `HUE_SAT_MAP`, `LOOK_TABLE`, `TONE_CURVE`), `matches_raw`, `raw_error_code`, `sha256_hex[65]` |
| `sony2fuji_probe_camera_input_profile(dcp_path, raw_path, out_info)` | Probes standalone `.dcp` and optionally checks compatibility against `raw_path` |
| `sony2fuji_list_dng_embedded_profiles(dng_path, out_json_blob)` | Lists embedded IFD0 + `ExtraCameraProfiles` entries as UTF-8 JSON (free with `sony2fuji_release_blob`) |

### 4.2 CLI Diagnostics (`sony2fuji`)

```bash
sony2fuji --probe-input-profile <file.dcp> [--input <raw>] [--json]
sony2fuji --list-dng-profiles <file.dng> [--json]
```
