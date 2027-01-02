# Edit JSON Recipe & Wire Params Reference (`schema_version` `1..30`)

Canonical reference for RawLab JSON edit recipes, schema files (`lutools/docs/edit-json-v<N>.schema.json`), session state JSON (`CanonicalEditState`), binary TLV params (`RFB1`), and `sony2fuji` CLI agent interfaces.

- Recipe parser & validator: [`lutools/src/domain/recipe/edit_recipe_json.cpp`](../src/domain/recipe/edit_recipe_json.cpp), [`edit_recipe_validate.cpp`](../src/domain/recipe/edit_recipe_validate.cpp), [`edit_recipe_params.h`](../src/domain/recipe/edit_recipe_params.h)
- Binary TLV wire format (`RFB1`): [`lutools/src/domain/recipe/params_binary_tlv.h`](../src/domain/recipe/params_binary_tlv.h), [`params_binary_tlv.cpp`](../src/domain/recipe/params_binary_tlv.cpp)
- FFI & CLI: [`lutools/src/ffi/edit_recipe.cpp`](../src/ffi/edit_recipe.cpp), [`lutools/src/cli/main.cpp`](../src/cli/main.cpp), [`lutools/src/cli/agent_commands.cpp`](../src/cli/agent_commands.cpp)

---

## 1. Parser Invariants

`parseCanonicalEditState()` enforces strict structural limits before any pipeline allocation:

| Constraint | Limit / Behavior |
| :--- | :--- |
| Max document size | `8 MiB` (`8 * 1024 * 1024` bytes); holds a photo with all local mask and spot heal limits used up, also when written with indentation, unless its brush points are spread over more than about 10,000 strokes |
| NUL bytes | Rejected anywhere in document or string fields |
| Max JSON nesting depth | `16` levels |
| Duplicate object keys | Rejected |
| Unknown object keys | Rejected (`strict` per-version field allowlists) |
| Required `schema_version` | Mandatory for `FileRecipe`; optional in `SessionState` (defaults to `16` if HDR inferred, else `17`) |

---

## 2. Schema Version Matrix (`1..30`)

### 2.1 SDR Schemas

| `schema_version` | Allowed `processing.version` | Root Fields | Additive Capabilities |
| :--- | :--- | :--- | :--- |
| `1` | Implicit `1` | `schema_version`, `input` (`path`), `edits` (`exposure`, `white_balance`, `look`), `output` | Basic exposure, WB (`camera`/`auto`/`temperature`), `look` (`strength` in `[0, 1]`) |
| `2` | Implicit `1` | + `edits.geometry` | Enables geometry ([Geometry in Recipe v2](#geometry-in-recipe-v2)) |
| `3` | Implicit `1` | Same as `2` | Normalized upright-first geometry coordinates |
| `4` | Implicit `1` | + `input.type` (`raw`\|`raster`), + `tone`, `detail`, `hsl`, `effects`, `denoise`, `lens_correction` | Adds full SDR toolset, `look.strength` `[0, 2]`, `output.size`, raster display-referred inputs |
| `5` | `1..5` | + `processing` (`rawlab`/`1..5`/`standard`) | Multi-version processing selection ([v5 Processing Identity](#v5-processing-identity)) |
| `7` | `1..5` | + `x3f_mode` | X3F RAW only (`input.type == "raw"` and X3F input); `"normal-v1"` \| `"legacy"` |
| `17` | `1..5` | Same root as `7` + `edits.color`, `edits.color_grading` | Adds `color` (`vibrance`, `calibration`, `point_color`, `selective_color`, `bw`), `color_grading` v1, `tone` v2, `tone.curve` (`FreeY` endpoints), `detail.sharpen_v2`/`defringe`, `effects` (`clarity`, `dehaze`, `texture`, `grain_tone_curve`, `grain_format_preset`), `output.output_sharpening`, `raster` `relative` WB |
| `18` | `1..5` | Same as `17` | Relaxes tone & channel curve endpoints to `Free` (both `x` and `y` free) |
| `20` | `1..5` | Same as `18` | Adds `edits.effects.halation` and `edits.effects.bloom` |
| `21` | `1..5` | + `edits.optical_diffusion`, `edits.film_emulsion` | Analog optical diffusion & film emulsion model (`output_mode == print`) |
| `22` | `1..5` | + `edits.local_masks`, `edits.spot_heal` | Layered radial/linear/brush local masks and spot heal strokes |
| `23` | `1..5` | + `raw_detail` (`"on"`\|`"off"`) | Enables `processing.version = 4` (`FrontEndV4`, dual demosaic, capture sharpening, OkLCh gamut compression); also accepts `5` (`BasicV5`) |
| `24` | `1..5` | Same root as `23` | Adds `output.format: "tiff"\|"tif"`, `output.tiff_compression: "deflate"\|"zip"\|"lzw"`, `output.color_space: "srgb"\|"display_p3"\|"adobe_rgb"\|"prophoto_rgb"` |
| `25` | `1..5` | + `edits.input_profile` | Scene-linear DCP / DNG embedded camera profile calibration (`raw` v4+, non-`normal-v1`) |
| `26` | `1..5` | + `film_emulsion.output_mode`, `negative_scan` | Film negative scan inversion controls (`output_mode: "print"\|"negative_scan"`) |
| `27` | `1..5` | + `edits.capture_sharpening` | Capture Sharpening v2 controls (`enabled`, `radius_mode`, `radius`, `threshold_mode`, `threshold`, `iterations`, `anti_ringing`, `corner_boost`; `raw` v4+ only) |
| `28` | `1..5` | + `raster` component in `edits.local_masks` | Frozen 8-bit masks of the photo or of a part of it, stored with the edit ([Raster Masks](#raster-masks)); written only when a raster component is present |
| `29` | `1..5` | Same root as `28` | + `edits.exposure.mode: "preview_display"`, see [Exposure Modes](#exposure-modes); written only when that mode is used |
| `30` | `1..5` | Same root as `29` | + `edits.tone.curve.algorithm` (`"per_channel"\|"hue_preserving"`) and `edits.tone.curve.refine_saturation` (`0..100`), see [Hue-Preserving Tone Curves](#hue-preserving-tone-curves); written only when `algorithm == "hue_preserving"` |

### 2.2 HDR Schemas (`rawlab_hdr`)

| `schema_version` | Mapped `rawlab_hdr` Version | Curve Endpoints | Capabilities |
| :--- | :--- | :--- | :--- |
| `6` | `1` | `Pinned` | `hdr_raster` input, `exposure`, `white_balance` (`relative`), basic `tone`, `geometry`, `hdr_jpeg` output (`srgb`\|`display_p3`) |
| `8` | `2` | `Pinned` | Adds HDR `tone.black_point`, `white_point`, `curve` |
| `9` | `3` | `Pinned` | Adds HDR `color`, `hsl`, `color_grading` v1 |
| `10` | `4` | `Pinned` | Adds `rendition` (`peak_limit_ev`, `sdr_exposure_ev`, `sdr_contrast`, `sdr_saturation`) |
| `11` | `5` | `Pinned` | Adds HDR `effects` |
| `12` | `6` | `Pinned` | Adds HDR `detail` (`sharpening`, `clarity`, `dehaze`, `denoise`) |
| `13` | `7` | `Pinned` | Adds HDR `look` (`path`, lowercase 64-hex `sha256`, `strength`) |
| `14` | `7` | `Pinned` | Adds `input.type` `"raw"`\|`"proraw"`, `input.camera_development`, and `output.format` `"jpeg"`\|`"png"`\|`"dng"` |
| `15` | `8` | `Pinned` | Adds HDR `tone.channels` (`r`, `g`, `b` curves) |
| `16` | `9` | `FreeY` | Adds `tone.curve.parametric`, `color_grading` v2 (`global`, `blending`, `balance`), `output.output_sharpening` |
| `19` | `10` | `Free` | Relaxes HDR tone & channel curve endpoints (`x` and `y` free) |

Machine-readable JSON Schemas are co-located in [`lutools/docs/`](.) as `edit-json-v1.schema.json` through `edit-json-v30.schema.json`.

---

## 3. Core Contracts & Preserved Sections

### Geometry in Recipe v2

Root `edits.geometry` fields:

| Field | Range / Values | Default | Notes |
| :--- | :--- | :--- | :--- |
| `orientation` | `0 \| 90 \| 180 \| 270` | `0` | Clockwise base rotation (degrees) |
| `flip_horizontal` / `flip_vertical` | `bool` | `false` | Mirror toggles applied with base orientation |
| `straighten_degrees` | `[-45, 45]` | `0` | Fine rotation in normalized output space |
| `crop_rect` | `{left, top, right, bottom}` in `[0, 1]` (`right > left`, `bottom > top`) | `{0, 0, 1, 1}` | Upright-normalized rectangle (`schema_version >= 3`; `v2` rejects pre-upright mixed specs if mismatched) |
| `perspective_horizontal` / `perspective_vertical` / `aspect_ratio` / `scale` / `offset_x` / `offset_y` | Bounded numeric | `0` / `1` | Normalized optical geometry transforms |

### v5 Processing Identity

For SDR `schema_version >= 5`:
- Root `processing` is required: `{"family": "rawlab", "version": 1..5, "quality": "standard"}`.
- `processing.version` selects the exact `ProcessingVersion` (`Legacy=1`, `C5V2=2`, `BasicV3=3`, `FrontEndV4=4`, `BasicV5=5`); `raw_detail` is rejected unless `processing.version >= 4` (`usesFrontEndV4`) and `input.type == "raw"`.
- `schema_version >= 23` introduced `processing.version = 4` and root `raw_detail: "on" | "off"` (and accepts `processing.version = 5`, which shares the v4 RAW front-end).

---

## 4. Field Group Summary (SDR `v17..v30`)

| Object Path | Key Fields & Domains |
| :--- | :--- |
| `edits.exposure` | `mode`: `"scene"\|"preview"\|"sensor"`, (`v29+`) `"preview_display"`, see [Exposure Modes](#exposure-modes); `ev`: `[-20, 20]` (HDR `[-4, 4]`); `brightness`: `(0, +inf)`. Required for RAW (`input.type == "raw"` or omitted); optional for raster (`input.type == "raster"`), defaulting to `{"mode": "sensor", "ev": 0, "brightness": 1}`. |
| `edits.white_balance` | RAW: `mode: "camera"\|"auto"\|"temperature"`, `temperature_kelvin` `[2000, 50000]`, `tint` `[-150, 150]`. Raster: `"none"\|"relative"` (`relative_temperature`, `relative_tint`). |
| `edits.look` | `path` (`string\|null`), `strength` (`[0, 2]`, v1–3 `[0, 1]`) |
| `edits.tone` | `contrast`, `highlights`, `shadows`, `whites`, `blacks`, `black_point`, `white_point`, `s_curve`, `curve` (`mode`, `points`, `parametric`, `v30+`: `algorithm`, `refine_saturation`), `channels` (`r`, `g`, `b`), `apply_to_luminosity` |
| `edits.color` | `saturation`, `vibrance`, `calibration`, `point_color`, `selective_color` (`reds..blacks`), `bw` |
| `edits.hsl` | `hue`, `saturation`, `lightness` (each 8-element array in `[-100, 100]` for R/O/Y/G/A/B/P/M) |
| `edits.color_grading` | `shadows`, `midtones`, `highlights` (v9+/v17+: + `global`, `blending` `[0, 100]`, `balance` `[-100, 100]`) |
| `edits.detail` | `sharpening`, `sharpen_v2` (amount, radius, detail, masking), `defringe` |
| `edits.denoise` | `raw_nr`, `chroma`, `wavelet` (enabled, strength, luma/chroma detail) |
| `edits.lens_correction` | `distortion`, `tca`, `vignetting`, `auto_crop`, `profile_id` |
| `edits.effects` | `vignette`, `grain` (+ `grain_tone_curve`, `grain_format_preset`), `clarity`, `dehaze`, `texture`, `halation`, `bloom` |
| `edits.optical_diffusion` | (`v21+`) `enabled`, `family`, `preset`, `intensity` `[0, 3]`, `focal_mm` `[12, 300]`, `edge_mode` (`mirrored\|repeated\|vignette`), `edge_gain`, `highlight_boost_ev`, `highlight_recovery` |
| `edits.film_emulsion` | (`v21+`) `enabled`, `stock`, `print_profile`, `format` (`8mm..4x5`), `strength`, `exposure_ev`, `halation`, `grain`, `lab`, `acutance`; (`v26+`) `output_mode` (`print\|negative_scan`), `negative_scan` |
| `edits.local_masks` | (`v22+`) `layers[]` (radial/linear/brush/luminance/color masks + local adjustments + free `tone_curve`); (`v28+`) `raster` masks, see [Raster Masks](#raster-masks) |
| `edits.spot_heal` | (`v22+`) `items[]` (circle/brush spot heal/clone patches within point budgets) |
| `edits.input_profile` | (`v25+`, v4+ RAW only) `source` (`dcp_file\|dng_embedded`), `path`, `sha256`, `dng_profile_index`, toggles (`hue_sat_map`, `look_table`, `tone_curve`); see [`camera-input-profile.md`](camera-input-profile.md) |
| `edits.capture_sharpening` | (`v27+`, v4+ RAW only) `enabled`, `radius_mode` (`v4_legacy\|auto\|manual`), `radius` `[0.4, 1.5]`, `threshold_mode` (`auto\|manual`), `threshold` `[0, 100]`, `iterations` `1..10`, `anti_ringing`, `corner_boost` `[0.0, 0.5]` |
| `output` | `path`, `format` (`jpeg\|png\|dng\|tiff\|tif`), `jpeg_quality` (`1..100`), `size` (`native`\|`limit_long_edge`+`long_edge`), `output_sharpening` (`off\|low\|standard\|high`), `tiff_compression` (`v24+`: `deflate\|zip\|lzw`), `color_space` (`v24+`: `srgb\|display_p3\|adobe_rgb\|prophoto_rgb`; DNG requires `srgb`) |

### Exposure Modes

| `mode` | C enum | RAW exposure baseline |
| :--- | :--- | :--- |
| `scene` | `SONY2FUJI_EXPOSURE_SCENE` (`0`) | `+0.7 EV` plus DNG `BaselineExposure` |
| `preview` | `SONY2FUJI_EXPOSURE_PREVIEW` (`1`) | Median of the linear RAW equals the median of the embedded preview **before** the neutral display curve. Dark photos come out darker than the camera JPEG. Kept so that saved edits do not change |
| `sensor` | `SONY2FUJI_EXPOSURE_SENSOR` (`2`) | No baseline. The only mode for raster input |
| `preview_display` | `SONY2FUJI_EXPOSURE_PREVIEW_DISPLAY` (`3`) | The tone distribution **after** the neutral display curve is as close as possible to the embedded preview. Default for photos without a saved edit |

Both preview modes use the `scene` baseline when the file has no usable embedded preview. A record without a mode keeps the meaning it had before `v29`. For raster inputs (`input.type == "raster"`), `edits.exposure` (and `edits.exposure.mode`) may be omitted and defaults to `{"mode": "sensor", "ev": 0, "brightness": 1}`; RAW inputs (`input.type == "raw"` or omitted) still require `edits.exposure` with an explicit `mode`.

### Hue-Preserving Tone Curves

`edits.tone.curve` (`v30+`, SDR `processing.version` `1..5` only) adds two optional fields shared across the photo's entire tone curve block (master, R/G/B channels, and parametric curve):

| Field | Values | Default | Serialization Rule |
| :--- | :--- | :--- | :--- |
| `algorithm` | `"per_channel"` \| `"hue_preserving"` | Omitted = `"per_channel"` | Emitted **only** when `"hue_preserving"` and at least one curve in the block is non-default |
| `refine_saturation` | `0..100` (finite number) | `100` | Emitted **only** when `algorithm == "hue_preserving"` and `refine_saturation != 100` |

- **Invariants**:
  - When `algorithm == "hue_preserving"`: `edits.tone.s_curve` must be `0`; `apply_to_luminosity` must be absent or `false`; control points in master and R/G/B custom curves require $2..33$ points in $[0, 1]^2$ with strictly increasing $x$ and **unrestricted (possibly decreasing) $y$** (natural $C^2$ cubic spline).
  - When `algorithm == "per_channel"` (or omitted): `refine_saturation` is rejected; existing monotone-increasing-$y$ PCHIP rules apply unchanged.
  - Returning the entire curve block to default strips both `algorithm` and `refine_saturation`, so records not using `hue_preserving` serialize with the exact pre-`v30` version and bytes.
  - HDR recipes (`rawlab_hdr`) and local mask `tone_curve` adjustments reject `algorithm == "hue_preserving"` and `refine_saturation` with an explicit validation error.

### Raster Masks

A `raster` component (`v28+`, SDR only) stores the finished mask instead of a request to generate one, so every device renders the same result.

```json
{"kind": "raster", "op": "add", "raster": {
  "width": 1536, "height": 1024, "encoding": "zlib-r8", "data": "<base64>", "source": "apple-vision/subject/1;lens=off"}}
```

- `width`, `height`: `1..2048`. `encoding`: only `"zlib-r8"`.
- `data`: canonical padded base64 of a zlib stream that inflates to exactly `width * height` bytes, row-major from the top-left. Wrong length, trailing bytes, or non-canonical base64 rejects the document.
- `source` (optional): printable ASCII, at most `64` bytes. Records where the mask came from; it never affects pixels or cache keys. An empty string is read as absent and is not written back. A `;lens=` suffix marks the distortion settings the mask was made with; the Mac, iPhone, and Android apps use it to suggest a new selection, other clients keep it as is.
- `feather` (optional, `0..100`, default `0`): softens the edge inward and outward when rendering; `data` keeps the original mask. `100` is a Gaussian blur with a sigma of 3% of the long edge of the photo.
- `rect` (optional, `[left, top, right, bottom]` within `0..1`, default `[0, 0, 1, 1]`): the area of the source frame that `data` covers, so a small object needs no pixels for the rest of the photo. Nothing is selected outside it; `inverted` is applied afterwards. It renders the same as a mask of the whole photo when `data` ends in zeros on every side that is not an edge of the photo; `feather` spreads beyond `rect`. Each side must be at least `1/65536` long, otherwise the document is rejected. The whole photo is not written back. Choose `width` and `height` so that `rect` has the same pixel density along both axes of the photo; otherwise `feather` is measured along the denser axis and comes out too wide along the other.
- Limits: `262144` characters per `data`; `655360` characters and `8388608` pixels for all raster components of a recipe.
- Sampling: the mask covers `rect` of the uncropped, oriented source frame `[0, 1]^2` with pixel-centred bilinear interpolation clamped at the edges; the weight outside `rect` is `0`. `op`, `inverted`, and `opacity` work as for other components.
- Encode and decode only through [`sony2fuji_raster_mask.h`](../include/sony2fuji/ffi/sony2fuji_raster_mask.h); clients keep `data` opaque.

---

## 5. Session State JSON & Binary TLV (`RFB1`)

- **Session state JSON** (`sony2fuji_apply_params_json`): Parses with `RecipeParseMode::SessionState`, where `schema_version`, `input`, and `output` are optional, and SDR sessions additionally permit `master_recipe`, `ai_denoise_blend` (`[0, 1]`), and `ai_denoise_mode` (`"fast" | "quality"`) at `edits` or root (never both).
- **Binary TLV wire format** (`sony2fuji_apply_params_binary`): Uses magic `"RFB1"` (version `1`, little-endian `{tag:u16, len:u32, payload}` in [`params_binary_tlv.h`](../src/domain/recipe/params_binary_tlv.h)):
  - `0x0001..0x0019`: Header, IO, and recipe metadata (`SchemaVersion`..`ExportColorSpace`, including `RawDetail` `0x000B`, `TiffCompression` `0x000C`, `ExportColorSpace` `0x000D`, `InputProfile*` `0x000E..0x0014`, and `CaptureSharpening*` `0x0015..0x0019`).
  - `0x0100..0x0107`: Looks (`LookPath` `0x0100`, `LookStrength` `0x0101`) and `MasterRecipe*` (`0x0102..0x0107`).
  - `0x0200..0x0211`: Light, exposure, contrast, highlights/shadows, tone/channel curves, `ParametricCurve`, `ColorVibrance`, and (`v30+`, emitted only when active) `CurveAlgorithm` (`0x0210`) / `CurveRefineSaturation` (`0x0211`).
  - `0x0300..0x033B`: White balance, saturation, Color Grading, HSL, Calibration, `PointColor`, `SelectiveColor`, and B&W mixer.
  - `0x0400..0x0416`: Vignette, film grain, atmosphere (`clarity`/`dehaze`/`texture`), halation, and bloom.
  - `0x0500..0x0509`: Sharpening, `SharpenV2`, denoise (`raw_nr`/`chroma`/`wavelet`), and AI denoise (`AiDenoiseBlend` `0x0508`, `AiDenoiseMode` `0x0509`).
  - `0x0600..0x0618`: Geometry (`Crop*`, orientation, flips, straighten, perspective), lens correction, and defringe.
  - `0x0700..0x070E`: HDR settings (`HdrProcessingVersion`..`HdrBaseColor`, with `0x070D = HdrOutputEnabled`).
  - `0x0800..0x0814`: HDR `camera_development` (`HdrCamDev*`, including `HdrCamDevCaptureSharpening*` `0x0810..0x0814`).
  - `0x0900..0x091F`: Reserved for Analog extension.
  - `0x0A00..0x0A01`: `LocalMasks` (`0x0A00`) and `SpotHeal` (`0x0A01`, SDR `v22+`, SDR-only). A raster component (kind `6`, `v28+`) continues with `width:u32, height:u32, feather:f32, rect:4×f32, source` (length-prefixed), `data` (length-prefixed ASCII); a frame that declares a lower `SchemaVersion` is rejected.

---

## 6. CLI & Verification Commands

```bash
# Validate recipe and print normalized defaults
sony2fuji --recipe edit.json --print-recipe --json

# Render, preview, analyze (B->S->H), transfer inspection, and profile probes
sony2fuji --recipe edit.json --json
sony2fuji --recipe edit.json --preview out.png --long-edge 1600 --json
sony2fuji --recipe edit.json --analyze --sample 0.5,0.5,center --json
sony2fuji --recipe edit.json --ai-denoise quality --ai-strength 0.8 --ai-model-dir /path/to/models --lens-database /path/to/lensfun --json
sony2fuji --recipe edit.json --print-transfer --json
sony2fuji --capabilities --json
sony2fuji --info photo.arw --json

# Contract tests
ctest --test-dir lutools/build-macos --output-on-failure -R "edit_recipe|binary_params_api|schema"
```

### CLI AI Denoise Options (`--recipe` export / `--preview` / `--analyze` / `--worker`)

| Flag | Default / Fallback | Notes |
| :--- | :--- | :--- |
| `--ai-denoise <quality\|fast>` | Off (omitted) | Enables hardware-GPU AI denoising for SDR RAW inputs. Omitting it leaves rendering unchanged. HDR recipes are rejected with `invalid_argument`. |
| `--ai-strength <0..1>` | `1.0` | Blend strength (`[0, 1]`). Passing it without `--ai-denoise` returns `invalid_argument`. |
| `--ai-model-dir <dir>` | `RAWLAB_AI_MODEL_DIR` env var | Model directory; if neither flag nor environment variable is set, returns `ai_unavailable`. |
| `--ai-cache-dir <dir>` | `<system temp>/rawlab-cli-ai-cache` | Disk cache directory reused across re-renders of the same photo with different color/tone/export settings. |

- **Pipeline interaction**: When AI denoise is enabled, traditional denoising (FBDD, wavelet, display chroma) and capture sharpening yield automatically (core disables capture sharpening when AI is active). Pair with `--lens-database <path>` whenever lens correction is needed.
- **JSON output**: Successful AI renders add `"ai_denoise": {"mode", "strength", "backend"}` to `result`; v4/v5 RAW (and AI RAW) renders also report `"capture_sharpening": {"active": true|false}`. Progress is emitted on `stderr` so `stdout` stays pure JSON.
- **Errors (no silent fallback)**: Unsupported usage (HDR recipes, raster inputs, normal X3F, invalid values, or standalone auxiliary flags) returns `error.code = "invalid_argument"`; build/hardware/model-dir absence returns `error.code = "ai_unavailable"`; broken/empty models or inference failures return `error.code = "ai_failed"` with core's AI error detail.
- **Capabilities**: `--capabilities --json` includes `"ai_denoise": {"available", "hardware_available", "modes": ["fast", "quality"], "strength_range": [0.0, 1.0]}`.
