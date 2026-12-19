# Bundled RawLab Looks

Status on 2026-12-10: all 24 bundled SDR looks in
[Shared/BundledLooks](../../Shared/BundledLooks/) (`EKTAR 100 RawLab edition`
plus the 23 `RawLab_look_*_sRGB_v1` stocks) and `HDR Silver` / `HDR Silver Master`
are independently authored RawLab resources distributed under `GPL-3.0-only`.
The 23 `RawLab_look_*_sRGB_v1` tables are clean-room synthesized at 33³ by
[generate-cleanroom-kodak-luts.py](../../scripts/luts/generate-cleanroom-kodak-luts.py),
and all previously unconfirmed third-party LUT tables have been removed.

## Inventory and Identity

The shared source is [Shared/BundledLooks](../../Shared/BundledLooks/).
[catalog.json](../../Shared/BundledLooks/catalog.json) owns display names,
filenames, artwork mappings, SHA-256 hashes, licenses and color contracts for
all 24 `GPL-3.0-only` project-authored entries. Existing Fujifilm F-Log2 looks
and master recipes are unchanged.

| Picker Name | Catalog ID / Filename Stem | License |
| --- | --- | --- |
| EKTAR 100 RawLab edition | `EKTAR_100_Phuket_v2_Strong_FLog2_FGamut_65` | `GPL-3.0-only` |
| Kodak 2383 RGB | `RawLab_look_2383_sRGB_v1` | `GPL-3.0-only` |
| Kodak 2393 RGB | `RawLab_look_2393_sRGB_v1` | `GPL-3.0-only` |
| Kodak BW 400 CN | `RawLab_look_bw_400_cn_sRGB_v1` | `GPL-3.0-only` |
| Kodak E100 GX | `RawLab_look_e100_gx_sRGB_v1` | `GPL-3.0-only` |
| Kodak Ektachrome 100 VS | `RawLab_look_ektachrome_100_vs_sRGB_v1` | `GPL-3.0-only` |
| Kodak Ektar 100 | `RawLab_look_ektar_100_sRGB_v1` | `GPL-3.0-only` |
| Kodak Elite 100 XPRO | `RawLab_look_elite_100_xpro_sRGB_v1` | `GPL-3.0-only` |
| Kodak Elite Chrome 200 | `RawLab_look_elite_chrome_200_sRGB_v1` | `GPL-3.0-only` |
| Kodak Elite Chrome 400 | `RawLab_look_elite_chrome_400_sRGB_v1` | `GPL-3.0-only` |
| Kodak Elite Color 200 | `RawLab_look_elite_color_200_sRGB_v1` | `GPL-3.0-only` |
| Kodak Elite Color 400 | `RawLab_look_elite_color_400_sRGB_v1` | `GPL-3.0-only` |
| Kodak Elite Extra 100 | `RawLab_look_elite_extracolor_100_sRGB_v1` | `GPL-3.0-only` |
| Kodak HIE Infrared | `RawLab_look_hie_sRGB_v1` | `GPL-3.0-only` |
| Kodak Kodachrome 200 | `RawLab_look_kodachrome_200_sRGB_v1` | `GPL-3.0-only` |
| Kodak Kodachrome 25 | `RawLab_look_kodachrome_25_sRGB_v1` | `GPL-3.0-only` |
| Kodak Kodachrome 64 | `RawLab_look_kodachrome_64_sRGB_v1` | `GPL-3.0-only` |
| Kodak Portra 160 | `RawLab_look_portra_160_sRGB_v1` | `GPL-3.0-only` |
| Kodak Portra 400 | `RawLab_look_portra_400_sRGB_v1` | `GPL-3.0-only` |
| Kodak Portra 800 | `RawLab_look_portra_800_sRGB_v1` | `GPL-3.0-only` |
| Kodak T-MAX 100 | `RawLab_look_tmax_100_sRGB_v1` | `GPL-3.0-only` |
| Kodak T-MAX 400 | `RawLab_look_tmax_400_sRGB_v1` | `GPL-3.0-only` |
| Kodak T-MAX 3200 | `RawLab_look_tmax_3200_sRGB_v1` | `GPL-3.0-only` |
| Kodak TRI-X 400 | `RawLab_look_trix_400_sRGB_v1` | `GPL-3.0-only` |

Names are film stock identifiers, not translatable UI sentences, and remain
identical across all six supported languages. `Kodak Ektar 100`
(`RawLab_look_ektar_100_sRGB_v1`, display-sRGB 33³ C-41 negative-to-paper model)
and `EKTAR 100 RawLab edition` (`EKTAR_100_Phuket_v2_Strong_FLog2_FGamut_65`,
65³ F-Log2/F-Gamut scan-inspired model) remain distinct tables with distinct
contracts, IDs and artwork.

Catalog IDs equal filename stems (`RawLab_look_*_sRGB_v1`), preserving
backward-compatible edit store and preset references across iOS, Android, macOS
(`builtin:<filename>`) and Windows.

## Color Contracts and Modeling

Every display-sRGB creative look (`RawLab_look_*_sRGB_v1`) explicitly declares:

```text
#Gamma:sRGB to sRGB
#Gamut:ITU-R BT.709 to ITU-R BT.709
```

The shared core executes this native display-look contract across CPU (Highway
SIMD), Metal, OpenGL ES, and Direct3D 11: neutral display-sRGB is produced once,
then the 3D LUT is evaluated before strength blending. See the
[color contract](../../lutools/docs/color-contract.md) for backend details.

### Twenty-Three Clean-Room Kodak Sensitometric Looks (33³)

[generate-cleanroom-kodak-luts.py](../../scripts/luts/generate-cleanroom-kodak-luts.py)
synthesizes all 23 `RawLab_look_*_sRGB_v1.cube` tables deterministically from
closed-form photochemical equations (`GPL-3.0-only`) without reading, fitting,
interpolating, or regressing against any third-party LUT payload or external
binary LUT pack:

1. **Bounded scene-exposure recovery**: decodes IEC 61966-2-1 sRGB to display
   linear BT.709 and inverts RawLab's neutral display tone curve (`g = 0.1845`,
   `contrast = 1.5`) with smooth bounded highlight headroom (`0 -> 0`,
   `0.1845 -> 0.1845`).
2. **Two-stage emulsion & print/projection sensitometry** grounded in published
   Kodak Technical Data Sheets (`TI-2383`, `TI-2393`, `E-4051`, `E-4050`,
   `E-4040`, `E-4046`, `E-7018`, `E-27`, `E-163`, `E-141`, `E-7014`, `E-55`,
   `E-88`, `E-24`, `F-4016`, `F-4017`, `F-4043`, `F-13`):
   - Row-normalized 3x3 DIR interlayer coupler matrices (preserving the neutral
     gray axis) for color emulsions, or normalized panchromatic / near-IR
     spectral weights for monochrome stocks (`T-MAX 100/400/3200`, `TRI-X 400`,
     `BW 400 CN`, and `HIE Infrared` with chlorophyll Wood-effect brightening).
   - Asymmetric Richards Hurter-Driffield characteristic curves in physical
     $\log_2$ scene exposure controlling midtone gamma, shadow toe / base+fog
     floor, mid-gray speed anchor, and print/projection highlight shoulder
     roll-off.
   - Perceptual Oklab (Bjorn Ottosson's public-domain transform) 3-zone dye
     balance (`shadow_ab` / `midtone_ab` / `highlight_ab`), 8-band selective
     hue/chroma/lightness shaping, and $C^\infty$ symmetric gray-preserving
     gamut compression.

Per-file hashes and 33³ trilinear discretization errors against the continuous
analytical functions (all 23 stocks have `max <= 0.030`, `p99 <= 0.0065`, and
`mean <= 0.00040` over 14,130 samples, with strictly monotonic grayscale
luminance) are recorded in [cleanroom-kodak-report.json](cleanroom-kodak-report.json).
These metrics measure 33³ grid sampling fidelity to the analytical model, not
physical film equivalence. `Kodak 2383 RGB` and `Kodak 2393 RGB` are direct
display-sRGB print-style looks, not Log-input cinema PFE calibration transforms.

### Existing Ektar v2

The independently authored Ektar v2 (`EKTAR 100 RawLab edition`) is unchanged.
SHA-256: `5ddd5c15d8e3ffcebf17c8203a61701d736bbbf7d8d404b4f986e1872fa8cea4`.
Regenerating [generate.py](../archive/experiments/ektar100-phuket-v2/generate.py)
reproduces its 65³ F-Log2/F-Gamut CUBE byte-for-byte, reusing
`RawLabMac/Resources/FilmIcons/ektar-100-phuket.png`.

## Artwork and Packaging

The 23 256x256 bitmap illustrations live once in `Shared/BundledLooks/Artwork/`
with generation prompts and hashes in `Artwork/generated-*.json` (plus the
existing Ektar icon in `RawLabMac/Resources/FilmIcons/`). Mac packages CUBEs
under `LUTs`, catalog/artwork in app resources; iOS packages explicit runtime
files under `BundledLooks`; Android packages `films`, `artwork` and
`bundled-looks.json`; Windows packages the same catalog and CUBEs via MSBuild
content items. Each client packages [NOTICE.md](../../Shared/BundledLooks/NOTICE.md).
The horizontal picker grouping order remains Fujifilm (10), Kodak (24), then
Other (user-imported custom looks).

## Reproduction

Run from the repository root. Clean-room Kodak LUT generation and Ektar v2
require only Python + NumPy and no external third-party source directory:

```bash
python3 scripts/luts/generate-cleanroom-kodak-luts.py /tmp/rawlab-cleanroom-kodak
python3 scripts/luts/generate-cleanroom-kodak-luts.py Shared/BundledLooks --check
python3 docs/archive/experiments/ektar100-phuket-v2/generate.py --output /tmp/rawlab-ektar-v2.cube
cmp Shared/BundledLooks/EKTAR_100_Phuket_v2_Strong_FLog2_FGamut_65.cube /tmp/rawlab-ektar-v2.cube
python3 -m pytest Shared/tests/test_cleanroom_kodak_luts.py Shared/tests/test_bundled_looks.py Shared/tests/test_lut_source_audit.py -v
```
