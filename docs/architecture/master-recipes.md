# Master Recipe Settings

`Shared/master-recipes.json` is the shared catalog for macOS, iOS, Android, and Windows. A master recipe is an editable starting point: applying it writes its visible controls once. Rendering, reopening a photo, restoring a preset, and resuming a batch never re-read or reapply catalog defaults.

## Settings Versions

The recipe `settingsVersion` is independent of adjustment payload versions, preset registry versions, processing versions, batch journal versions, and Edit JSON schema versions.

| Version | Controls Scaled by Recipe Strength |
| --- | --- |
| `2` | LUT, exposure, shadows, highlights, contrast, saturation, and relative tint (saved HSL remains independent) |
| `3` | Version 2 controls plus visible HSL values |
| `4` | Version 3 controls plus black/white point, vibrance, tone curve, 3-way grading wheels, clarity, and dehaze |
| `5` | Version 4 controls (parametric white-box, `lutFileName: null`) plus texture, camera calibration, curve luminance flag & RGB channel curves, selective color, grading luminance/blending/balance, film optics (halation/bloom amounts), and film grain amount |
| `6` | Version 5 controls plus base-preserving `settings.recipeOverlay` (`id`, `exposure`, `highlights`, `shadows`, `tint`) stacked additively in `lutools`, unlocked raster relative white balance, and optional physical `opticalDiffusion` / `filmEmulsion` stages |

Legacy behavior and compatibility:
- Legacy macOS records without a settings marker default to version `2` and fold the six additive `legacyDefaults` into saved controls once (`legacyDefaults` must remain frozen).
- Legacy iOS, Android, and Windows records without a marker retain version `3` behavior; explicit version `2` transfer payloads retain version `2` HSL semantics across all clients. Unsupported versions are rejected.
- Legacy records without `settings.recipeOverlay` (or where `recipeOverlay.id != masterRecipeID`) render identically to pre-v6 behavior (pixel-exact). Switching a legacy recipe record to a v6 recipe starts from a clean base (preserving custom RAW temperature when present) in one undoable step.
- Version `4` and `5` fixtures and legacy edits (`Shared/fixtures/master-recipe-v4.json`, `Shared/fixtures/master-recipe-v5.json`) remain supported.
- The catalog contains 14 entries in total: 13 active selectable `v6` entries (`settingsVersion: 6`, `lutFileName: null`, with `legacyLutFileName` retained solely for legacy `v2`–`v4` edits and independent `"recipe-lut:<id>"` looks) plus 1 retired legacy entry (`cinestill_800t`, `"retired": true`, `settingsVersion: 5`) retained strictly so existing legacy edits continue to open, render, reset, copy, and export identically while pickers, live thumbnails, MCP listing, and the photo agent expose only the 13 active recipes and reject newly applying retired entries. Explicitly applying a `v6` recipe preserves the photo's 5 base adjustments (`exposure`, `whiteBalanceMode`/`temperature`, `tint`, `highlights`, `shadows`) in primary fields, records the recipe's 4 deltas in `settings.recipeOverlay` (`exposure` EV `[-5,5]`, canonical internal `highlights`/`shadows` `[-1,1]` with positive `highlights` darkening highlights, `tint` `[-150,150]`), and replaces style-owned parametric/analog groups (`contrast`, `saturation`, `hsl`, `tone`, `atmosphere`, `calibration`, `curve`, `selectiveColor`, `grading`, `filmOptics`, `grain`, optional `opticalDiffusion`, optional `filmEmulsion`). Strength (`0–200%`) scales only the overlay deltas and style-owned groups, so `0%` renders pure base adjustments. "Apply from Original" clears the 5 base fields back to photo defaults while keeping the active recipe (disabled when the active recipe is retired or the 5 base fields are already at photo defaults).

### Optional v6 Physical Stages (`opticalDiffusion` & `filmEmulsion`)
- `opticalDiffusion` (optional object, validated against `Shared/AnalogAssets/diffusion_manifest.json` & Edit JSON v21+ bounds): `{enabled, family, preset, intensity [0,3], focal_mm [12,300], edge_mode (mirrored|repeated|vignette), edge_gain [0,3], highlight_boost_ev [0,4], highlight_recovery {enabled, radius, saturation, clip_start}}`. Strength scales `intensity` linearly (clamped to `[0, 3]`, disabled at `0%`).
- `filmEmulsion` (optional object, validated against `Shared/AnalogAssets/pack_manifest.json` & Edit JSON v21+/v26+ bounds): `{enabled, stock, print_profile, format, strength [0,1], exposure_ev [-4,4], output_mode (print|negative_scan), halation {enabled, amount, threshold_ev, radius_scale, amber_ratio}, grain {enabled, amount, seed}, lab, acutance, negative_scan}`. Strength scales only `filmEmulsion.strength` linearly (clamped to `[0, 1]`, disabled at `0%`); `exposure_ev`, `halation`, and `grain` remain unscaled.

## Strength Scaling & Visible Controls

Strength scaling operates strictly on the current stored controls (including subsequent manual edits) without mutating stored photo controls:

- **Signed scalar controls**: scale linearly around `0` and clamp to `[-100, 100]`.
- **Color grading**: scales saturation only, clamped to `[0, 100]`; selected hue stays preserved at zero saturation.
- **Custom tone curve**: interior points scale at fixed `x` around the identity line (`y' = x + strength * (y - x)`). Endpoints scale displacement from `(0, 0)` and `(1, 1)` respectively (`x0' = x0 * strength`, `y0' = y0 * strength`; `xLast' = 1 + (xLast - 1) * strength`, `yLast' = 1 + (yLast - 1) * strength`). Zero strength yields identity `[(0, 0), (1, 1)]`; other strengths clamp endpoint `x` to `[0, 1]` with strict ascending order (ULP separation via `nextafter`/`nextUp`/`nextDown`) and clamp `y` to `[0, 1]` monotonically nondecreasing. Implemented in [adjustment_transfer.cpp](../../lutools/src/domain/recipe/adjustment_transfer.cpp) (`scaleCurveShape`) and [ToneCurveSettings.swift](../../Shared/RawLabKit/Models/ToneCurveSettings.swift) (`ToneCurveShape.scaled(by:)`).
- **Zero strength**: all recipe-owned contributions are neutral (including `v5` `filmOptics`/`grain.amount` and `v6` `recipeOverlay`, `opticalDiffusion`, and `filmEmulsion`); independent effects (denoise, geometry, lens correction, point color, B&W mixer, vignette, and legacy `v2`–`v4` grain) and the user's 5 base adjustments remain active.
- **Legacy `v2`–`v4` LUT extrapolation**: strength `> 100%` extrapolates between neutral and `.cube` output, which can amplify local color reversals (such as bright-skin cyan patches). Pure white-box `v5`/`v6` recipes scale parametric (and `v6` overlay/analog) controls only.

## Transfer, Presets, Batch & Agent

- **Complete transfer**: preserves logical values, strength, and `settingsVersion` (`v2`–`v3`: base + 24 HSL fields; `v4`: + tone/atmosphere/curve/grading; `v5`: + texture, calibration, curve luminance flag, selective color, grading blending/balance, film optics, and grain; `v6`: style controls + `recipe_overlay` + optional `opticalDiffusion`/`filmEmulsion`, with the 5 base fields independent on looks-only transfer).
- **Partial transfer & detachment**: for legacy `v2`–`v5`, materializes selected effective values once (and for `v5` downgrades `looks.reference` from `recipe_lut` to `neutral` rather than binding a legacy `.cube` file); for `v6`, cancelling/detaching clears the recipe, `recipeOverlay`, and style fields while preserving the user's 5 base adjustments cleanly without materializing overlay deltas into primary fields. Direct film switching preserves current strength; resetting the look group restores `100%`.
- **Persistence & Agent**: photo edits, user presets, and frozen batch jobs retain the settings marker and manual values. Agent export emits the same effective values as native rendering without extra recipe multiplication.

## Catalog Design & Validation Policy

Reference photography provides visual direction rather than paired ground truth. Keep external reference inventories outside the repository, normalize embedded ICC profiles before visual review, and validate recipe behavior across `0%`, `50%`, `100%`, and `200%` strength, CPU/GPU parity, legacy migration, selective transfer, presets, Agent export, and frozen batch runs.

### Current `v6` Catalog (13 Active + 1 Retired)

The 13 selectable entries in `Shared/master-recipes.json` use `settingsVersion: 6` and `lutFileName: null`, expressing each look through native parametric stages plus optional physical `opticalDiffusion` / `filmEmulsion` stages while preserving the user's 5 base adjustments via `settings.recipeOverlay`. `cinestill_800t` remains in the catalog with `"retired": true` and `settingsVersion: 5` solely for backward compatibility with existing photos.

### Historical `v4` Baseline Summary

Before `v5` replaced `.cube` LUTs with native parametric stages, the `v4` catalog retained original `.cube` tables and separated adjustments previously concentrated in global contrast/saturation/tint:

| Recipe | Historical `v4` Refinement |
| --- | --- |
| Hamada / Sakai | Reduced uniform lifted-black offset; shaped shadows, midtones, and highlight transition separately |
| Yasui / Billy Dinh | Reduced crushed shadows from stacked contrast using restrained curves and cool/warm grading |
| Jungraphy | Replaced global magenta tint/saturation with vibrance and shadow grading |
| withluke | Gentle endpoint and curve shaping with cool shadows and warm highlights |
| rkrkrk | Moderated global saturation/contrast using vibrance and a bounded curve |
| Samalive / Iwona | Reduced flat shadow offset while retaining warm highlights via curves and grading |
| CineStill 800T | Moderated saturation and highlight roll-off prior to native halation stages |
| Daniel Casson / Wilson Lee / Luiz Clas / Ivan Ivanchenko | Retained existing color parameters with neutral new controls |
