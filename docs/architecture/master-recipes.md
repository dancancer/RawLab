# Master recipe settings

`Shared/master-recipes.json` is the catalog used by macOS, iOS, Android and
Windows. A recipe is an editable starting point: applying it writes its visible
controls once. Rendering, reopening a photo, restoring a preset and resuming a
batch must not look up and reapply catalog defaults.

## Settings versions

The recipe settings version is independent of the adjustment payload version,
preset registry version, processing version, batch journal version and Agent
JSON schema version.

| Version | Recipe strength applies to |
| --- | --- |
| 2 | LUT, exposure, shadows, highlights, contrast, saturation and relative tint; saved HSL remains independent |
| 3 | Version 2 controls plus the current visible HSL values |
| 4 | Version 3 controls plus black/white point, vibrance, curve, three grading wheels, clarity and dehaze |
| 5 | Version 4 controls (parametric white-box, no 3D LUT when `lutFileName` is `null`) plus texture, camera calibration, curve luminance flag & RGB channel curves, selective color, grading luminance/blending/balance, film optics (halation/bloom amounts) and film grain amount |

Old macOS records without a marker use version 2 and fold the six additive
defaults into their saved controls once. `legacyDefaults` freezes those original
catalog values; subsequent tuning must never change them. Old iOS, Android and
Windows records without a marker use their already-released version 3 behavior.
Explicit version 2 transfer payloads retain version 2 HSL behavior on every
client. Unsupported versions are rejected.

New catalog entries specify version 5 (`lutFileName: null`, with `legacyLutFileName` retained for v2/v3/v4 legacy photo edits and independent `"recipe-lut:<id>"` looks) and complete `tone`, `atmosphere`, `calibration`, `curve`, `selectiveColor`, `grading`, `filmOptics` and `grain` objects, including identity values. Explicitly applying a v5 recipe replaces these groups, the old six controls and HSL, resets the legacy S-curve amount to zero, and sets strength to 100%. Independent temperature, denoise, sharpening, lens, geometry, point color, B&W mixer and vignette settings are preserved. Reapplying a recipe is the deliberate opt-in to new defaults; merely reopening an older edit does not upgrade it.

Version 4 entries remain supported for legacy edits and fixtures (`Shared/fixtures/master-recipe-v4.json`). When a v5 recipe has `lutFileName: null`, detaching the recipe or partially transferring only `looks.reference` materializes all owned controls and resets the look reference to neutral instead of binding a legacy `.cube` LUT.

## Strength and visible controls

All formulas use the current stored controls, including subsequent manual edits.
Changing strength never rewrites the controls stored in the photo.

- Signed new scalar controls scale around zero and clamp to `[-100, 100]`.
- Grading scales saturation only, clamped to `[0, 100]`; the selected hue stays
  available at zero saturation.
- A custom curve scales interior points at fixed `x` around the identity line:
  `y' = x + strength * (y - x)`. Endpoints scale their displacement from
  `(0, 0)` and `(1, 1)` respectively (`x0' = x0 * strength`,
  `y0' = y0 * strength`; `xLast' = 1 + (xLast - 1) * strength`,
  `yLast' = 1 + (yLast - 1) * strength`), so unmoved endpoints remain at `(0, 0)`
  and `(1, 1)` while lifted or shifted endpoints follow strength. Zero strength
  is identity `[(0, 0), (1, 1)]`; 100% retains the original points. Other
  strengths clamp endpoint `x` to `[0, 1]` with strict ascending order
  (separating colliding endpoints by ULP via `nextafter`/`nextUp`/`nextDown`),
  and clamp `y` to `[0, 1]` with a left-to-right nondecreasing envelope. See
  `lutools/src/core/adjustment_transfer.cpp` (`scaleCurveShape`) and
  `Shared/RawLabKit/ToneCurveSettings.swift` (`ToneCurveShape.scaled(by:)`).
- The legacy S-curve amount also follows strength for v4. Custom mode suppresses
  that amount, as it does outside a recipe.

At zero strength, all recipe-owned contributions are neutral (including v5
`filmOptics` amounts and film `grain.amount`). Independent effects and input
processing remain active: a zero-strength recipe is therefore not a request to
disable denoise, geometry, lens correction, point color, B&W mixer, vignette, or
(for legacy v2–v4 records) grain.

For legacy v2–v4 records with a `.cube` LUT, strength above 100% retains the
existing extrapolation between the neutral and LUT outputs. It can amplify local
color reversals in a LUT, including cyan patches in bright skin tones. A
monotone adjustment curve and CPU/GPU parity do not guarantee acceptable color
at these strengths. Inspect high-strength output visually. Pure white-box v5
recipes (`lutFileName: null`) scale only their parametric controls without 3D
LUT extrapolation.

## Transfer, presets, batch and Agent

A complete recipe transfer preserves logical values, strength and settings
version. Completeness is version-dependent: v2–v3 require base controls and all
24 HSL fields; v4 additionally requires tone/atmosphere/curve/grading controls;
v5 additionally requires texture, camera calibration, curve luminance flag,
selective color, grading blending/balance, film optics, and grain controls.
Partial transfer materializes the selected effective values once (and for v5
downgrades the look reference to `neutral` instead of `recipe_lut`). When
the destination retains a recipe context, the adapter solves for representable
logical values and verifies the result; a context change preserves unselected
effective values. Unrepresentable values are rejected instead of silently
changing the image. Removing a recipe materializes every owned field.
This includes direct selection of another film, “no recipe”, and imported looks,
as well as the reset workflow. A failed conversion leaves the existing edit and
selection intact. Direct selection retains the current LUT strength for the next
film; resetting the look group restores that control to 100%.

Photo edits, user presets and frozen batch settings retain the marker and saved
manual values. Agent export uses the same effective values as native rendering,
without an additional recipe multiplier in the exported document.

## Catalog refinement policy

Reference images provide visual direction, not paired color ground truth.
Scene, light, camera and earlier edits differ, and author metadata alone does
not establish attribution. Exclude conflicting author metadata, duplicates,
nonphotographic content and scenes outside a recipe's stated target. Handle
embedded ICC profiles before comparing reference appearance. Keep originals
read-only and reference inventories outside the repository.

### Current v5 white-box catalog

All 14 bundled catalog entries use `settingsVersion: 5` and `lutFileName: null`
(enforced by catalog validation), with `legacyLutFileName` retained exclusively
for legacy v2–v4 photo edits and independent `"recipe-lut:<id>"` looks. Each
recipe expresses its look purely through RawLab's native parametric stages:
basic tone, RGB & luminance tone curves, camera calibration, HSL, selective
color, 3-way color grading (with luminance, blending, and balance), subtle
atmosphere/texture, optional halation/bloom for film and night looks, and mild
strength-scaled film grain for film-inspired recipes.

### Historical v4 baseline (for reference)

The earlier v4 catalog retained all original `.cube` LUTs and HSL values while
using curves, endpoint controls and weak grading to separate adjustments
formerly concentrated in global contrast, saturation and tint, keeping default
clarity/dehaze at zero and omitting film optics/halation before those stages
existed:

| Recipe | Historical v4 refinement |
| --- | --- |
| Hamada / Sakai | Reduce the uniform lifted-black offset; shape the shadows, midtones and highlight transition separately |
| Yasui / Billy Dinh | Reduce crushed shadows from stacked contrast; retain dark structure with a restrained curve and cool/warm grading |
| Jungraphy | Reduce global magenta tint and saturation; use vibrance and shadow grading for more selective color |
| withluke | Gentle endpoint and curve control, with weak cool shadows and warm highlights |
| rkrkrk | Moderate global saturation and contrast; use vibrance and a bounded curve |
| Samalive / Iwona | Reduce flat shadow offset; retain warm highlights with curve and grading controls |
| CineStill 800T | Moderate saturation and highlight transition without attempting halation |
| Daniel Casson / Wilson Lee / Luiz Clas / Ivan Ivanchenko | Retain the existing color parameters; new controls remain neutral pending a stronger reference basis |

Validation should compare actual native output with explicit manual parameters
at 0%, 50%, 100% and 200%, include CPU/available hardware-GPU parity, legacy
restoration, selective transfer, presets, Agent and frozen batch output. Visual
review needs both whole frames and full-resolution regions across varied scenes.
Per-run measurements and platform limitations belong in the PR evidence.
