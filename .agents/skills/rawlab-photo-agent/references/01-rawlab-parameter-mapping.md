# 01 · RawLab `v25` Parameter Mapping (Rosetta Stone)

Exact unit and sign mapping across **UI / Spec JSON** ↔ **Edit JSON `v25` (`v5`/`v7` fallback)** ↔ **`presets.json` (`AdjustmentTransferPayload`)** ↔ **`--sync-photo-edit` (`gui_store_validation.cpp`)**.

> **Critical Sign Inversion (`highlights`)**:
> - In UI / Spec / `sync_photo_edit`: **negative** `highlights` (`-30`) **darkens/recovers** bright highlights.
> - In Edit JSON (`edits.tone.highlights`) and `presets.json` (`light.highlights`): **positive** (`+0.30`) compresses/recovers highlights. `rawlab_agent.py` flips the sign automatically when compiling `--spec`.

## 1. Core Tone, Exposure & White Balance

**Leaving out `processing_version`, `exposure_mode` or `denoise.wavelet`**:
- `sync-edit` does not send them. A photo with a saved edit keeps its own values; a photo without one gets the editors' new-photo start.
- `diagnose`, `render` and `sync-preset` use the new-photo start: version 5, `preview_display` for RAW, and color noise reduction `0/10/0` for RAW other than X3F.
- To turn noise reduction off, write `"denoise": {"wavelet": {"enabled": false}}`.
- Every other basic slider that is left out is written as its neutral value, so `sync-edit` replaces the sliders of a saved photo.

| Parameter | UI / Spec Unit | Edit JSON `v25` Path & Unit | `presets.json` ID & Unit | `sync_photo_edit` Key |
| :--- | :--- | :--- | :--- | :--- |
| Processing Version | `processing_version`: `1..5`; leave it out unless the user asks for one | `processing.version` | `source.processing_version` | `processing_version` |
| Exposure Mode | `preview_display` \| `preview` \| `scene` \| `sensor`; leave it out for the default | `edits.exposure.mode` | `light.exposure_mode` | `exposure_mode` (raster forces `sensor`) |
| Exposure EV | `-20..+20` EV | `edits.exposure.ev` | `light.exposure` | `exposure` |
| Contrast | `-100..+100` | `edits.tone.contrast` = `1 + v/100` | `light.contrast` = `1 + v/100` | `contrast` (`-100..100`) |
| Highlights | `-100..+100` (neg=recover) | `edits.tone.highlights` = `-v/100` | `light.highlights` = `-v/100` | `highlights` (`-100..100`) |
| Shadows | `-100..+100` (pos=lift) | `edits.tone.shadows` = `v/100` | `light.shadows` = `v/100` | `shadows` (`-100..100`) |
| Black Point | `-100..+100` | `edits.tone.black_point` = `v/100` | `tone.black_point` (`-100..100`) | `black_point` (`-100..100`) |
| White Point | `-100..+100` | `edits.tone.white_point` = `v/100` | `tone.white_point` (`-100..100`) | `white_point` (`-100..100`) |
| S-Curve | `-100..+100` | `edits.tone.s_curve` = `v/100` (0 if custom curve) | `light.s_curve` = `v/100` | `s_curve` (`-100..100`) |
| Saturation | `-100..+100` | `edits.tone.saturation` = `1 + v/100` | `color.saturation` = `1 + v/100` | `saturation` (`-100..100`) |
| Vibrance | `-100..+100` | `edits.color.vibrance` = `v/100` | `color.vibrance` (`-100..100`) | `vibrance` (`-100..100`) |
| WB Mode | `camera` \| `auto` \| `temperature` \| `none` | `edits.white_balance.mode` | `color.white_balance.mode` | `white_balance_mode` (raster: `none`/`relative`) |
| Temperature / Tint | `2000..50000` K / `-150..+150` | `edits.white_balance.{temperature_kelvin,tint}` | `color.white_balance.{temperature_kelvin,tint}` | `temperature`, `tint` |

## 2. Tone Curve v2 (`v17+` / `v25`)

- Master & RGB channels: `mode`: `"legacy" | "custom"`, `points`: up to 33 monotone `[x, y]` pairs in `[0,1]`.
- **`apply_to_luminosity`** (`bool`, default `false`): Applies the master curve strictly in luminance space (PS *Luminosity* blend mode equivalent — prevents RGB saturation shift when increasing contrast!).
- **`parametric`**: `{ highlights, lights, darks, shadows }` in `[-100, 100]`, plus `{ split_shadow: 0.05..0.45 (0.25), split_midtone: 0.25..0.75 (0.50), split_highlight: 0.55..0.95 (0.75) }` with minimum gap `>= 0.02`.
- Preset/IPC keys: `light.curve`, `light.curve.apply_to_luminosity`, `light.curve.parametric`.

## 3. Color Grading v2 (`v17+` / `v25`)

> **Correction from v0.10**: RawLab `v17+` / `v25` **DOES** support per-wheel **`luminance`**, plus **`global`**, **`blending`**, and **`balance`**.

| Field | Range | Notes |
| :--- | :--- | :--- |
| `shadows`, `midtones`, `highlights`, `global` | `{ hue: [0,360), saturation: 0..100, luminance: -100..100 }` | `hue=360` wraps to `0`. Use negative shadow `luminance` carefully (crushes dark detail). |
| `blending` | `0..100` (default `50`) | Controls zone transition smoothness. |
| `balance` | `-100..100` (default `0`) | Shifts midpoint toward highlights (`+`) or shadows (`-`). |

Edit JSON path: `edits.color_grading`. Preset/IPC IDs: `color.grading.{shadows,midtones,highlights,global,blending,balance}`.

## 4. Camera Calibration (`v25`)

`edits.color.calibration` / `color.calibration.*` (all `-100..+100`):
- `shadow_tint`, `red_hue`, `red_saturation`, `green_hue`, `green_saturation`, `blue_hue`, `blue_saturation`.
- Acts **before** creative HSL/Grading — ideal for global skin-orange/green-cyan separation (`red_hue +5..+15`, `blue_hue -10..-30`, `blue_saturation +10..+25`) without clipping local masks.

## 5. Point Color & Selective Color (`v25`)

- **Point Color** (`edits.color.point_color` / `color.point_color`): up to 8 swatches. Each swatch requires `src_hue` `[0,360)`, `src_saturation` `[0,1]`, `src_luminance` `[0,1]`, plus optional `hue_shift`, `saturation_shift`, `luminance_shift`, `variance` (`-100..100`), `range`, `hue_range`, `sat_range`, `lum_range` (`0..100`, default `50`), `enabled` (`bool`).
  - KB tip: `variance` > 0 pushes hue/sat/lum dispersion uniformly across uneven skin patches (blends redness/yellow blotches without blurring pores!).
- **Selective Color** (`edits.color.selective_color` / `color.selective_color`):
  - `method`: `"relative"` (default; gentler, proportional to existing ink) or `"absolute"` (linear shift; risky in whites/blacks).
  - `bands`: `reds`, `yellows`, `greens`, `cyans`, `blues`, `magentas`, `whites`, `neutrals`, `blacks`.
  - Each band: `{ cyan, magenta, yellow, black }` in `[-100, 100]` (CMYK subtractive logic: `-yellow = +blue`, `-cyan = +red`, `-magenta = +green`).

## 6. Black & White Mixer (`v25`)

- `edits.color.bw` / `color.bw.enabled` (`bool`) + `color.bw.mixer` (`red`, `orange`, `yellow`, `green`, `aqua`, `blue`, `purple`, `magenta` in `[-100, 100]`).
- Classic darkroom filters: darken `blue`/`aqua` (`-25..-55`) for dramatic skies; lift `orange`/`red` (`+10..+30`) for luminous porcelain skin.

## 7. Effects, Physical Film Optics, Detail & Defringe (`v25`)

| Group | Fields & Ranges |
| :--- | :--- |
| Atmosphere | `effects.texture` (`-100..100` UI / `-1..1` Edit JSON), `effects.clarity`, `effects.dehaze` |
| Grain v2 | `grain.amount` (`0..100`), `size` (`0..100`), `roughness` (`0..100`), `tone_curve`: `"legacy" \| "negative_asymmetric"`, `format_preset`: `"custom" \| "135" \| "120"` |
| Halation | `effects.halation.{amount:0..100, threshold:0..100 (75), radius:0..100 (35), hue:-100..100 (0)}` (red-orange highlight bleed) |
| Bloom | `effects.bloom.{amount:0..100, threshold:0..100 (70), radius:0..100 (40)}` (soft highlight glow; replaces heavy negative clarity!) |
| Sharpen v2 | `detail.sharpening` (`0..200%`), `luminance_v2` (`bool`), `radius` (`0.5..3.0`, default `1.0`), `detail` (`0..100`, default `25`), `masking` (`0..100`, default `0` — protects smooth skin/sky!) |
| Defringe | `geometry.lens.defringe_{purple,green}_amount` (`0..20`), `defringe_{purple,green}_hue` (`0..100`, default `50`) |
| Vignette | `amount` (`-100..100`), `midpoint` (`0..100`), `roundness` (`-100..100`), `feather` (`0..100`), `highlights` (`0..100`) |

## 8. Local Masks (`Mask Stack v1`, `v22+`/`v25`)

`edits.local_masks.layers` (up to 16 layers, each with up to 16 `components`):
- Component kinds: `linear_gradient`, `radial_gradient`, `brush`, `luminance_range` (`low`, `high`, `low_feather`, `high_feather` in `[0,1]`), `color_range` (`src_hue`, `src_saturation`, `src_luminance`, `range`, `hue_range`, `sat_range`, `lum_range`), `low_sat_protect` (`threshold`, `feather`, `strength`), `raster` (`v28` image mask; listed without `data` over agent IPC).
- **Agent IPC / Darkroom Assistant rule (`local.masks` / `mask_stack`)**: A mask edit is a differential list of layer changes — unnamed layers, components, sliders, and curves stay untouched, unknown or omitted `id` adds a new layer at the end, and deleting requires `{"id": "...", "remove": true}`.
  - Change: `[{"id": "mask-1", "adjustments": {"light.exposure": -0.4}}]`
  - Add: `[{"id": "sky", "kind": "linear_gradient", "adjustments": {"light.exposure": -0.5}}]`
  - Remove: `[{"id": "mask-1", "remove": true}]`
- Adjustments per layer (`Edit JSON` units): `exposure_ev` (`-4..4`), `contrast`/`highlights`/`shadows`/`black_point`/`white_point`/`saturation`/`texture`/`clarity`/`dehaze` (`-1..1`), `temperature`/`tint` (`-100..100`), `hue_shift` (`-180..180`), `tone_curve`, `sharpening`, `denoise`. Dotted UI percent keys (`light.contrast`, `light.highlights`, etc.) scale by `/ 100` (`light.highlights` negated; `light.exposure` is EV).

## 9. `v25` Self-Describing Spec Note

RawLab ships `120` total parameters (`117` transferable across presets + `3` local-only AI flags: `local.ai_denoise_enabled`, `local.ai_denoise_strength`, `local.hdr_camera_ai_enabled`). Query `sony2fuji --capabilities --json` for runtime limits.
