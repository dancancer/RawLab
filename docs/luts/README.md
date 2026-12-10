# Bundled RawLab Looks

Status on 2026-12-10: 24 of the 29 bundled looks in
[Shared/BundledLooks](../../Shared/BundledLooks/) — all 24 entries in the Kodak
picker group (`EKTAR 100 RawLab edition` plus the 23 `RawLab_look_*_sRGB_v1`
stocks) — are independently authored RawLab resources distributed under
`GPL-3.0-only`. The 23 `RawLab_look_*_sRGB_v1` tables were clean-room rewritten
at 33³ by [generate-cleanroom-kodak-luts.py](../../Shared/generate-cleanroom-kodak-luts.py),
eliminating all third-party G'MIC / Film-Luts 13³ table payloads. The remaining
5 third-party adapted camera looks (`RawLab_camera_*_sRGB_v1`) remain
`UNCONFIRMED` for redistribution under the owner's v0.8.0 formal release
decision, with [NOTICE.md](../../Shared/BundledLooks/NOTICE.md) and
[REDISTRIBUTION_BLOCKED.md](../../Shared/BundledLooks/REDISTRIBUTION_BLOCKED.md)
retained.

## Inventory and Identity

The shared source is [Shared/BundledLooks](../../Shared/BundledLooks/).
[catalog.json](../../Shared/BundledLooks/catalog.json) owns display names,
filenames, artwork mappings, SHA-256 hashes, licenses and color contracts for
all 29 entries (24 `GPL-3.0-only` project-authored looks + 5 `UNCONFIRMED`
adapted camera looks). Existing Fujifilm F-Log2 looks and master recipes are
unchanged.

| Picker Name | Catalog ID / Filename Stem | License |
| --- | --- | --- |
| EKTAR 100 RawLab edition | `EKTAR_100_Phuket_v2_Strong_FLog2_FGamut_65` | `GPL-3.0-only` |
| Contax ND STD | `RawLab_camera_contax_nd_std_sRGB_v1` | `UNCONFIRMED` |
| Lumix S1R Vivid | `RawLab_camera_lumix_s1r_vivid_sRGB_v1` | `UNCONFIRMED` |
| Pentax K-5 Reversal | `RawLab_camera_pentax_k5_reversal_sRGB_v1` | `UNCONFIRMED` |
| Ricoh GR II Hi-BW | `RawLab_camera_ricoh_gr2_hibw_sRGB_v1` | `UNCONFIRMED` |
| Ricoh GR II Vivid | `RawLab_camera_ricoh_gr2_vivid_sRGB_v1` | `UNCONFIRMED` |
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

Names are stock/camera identifiers, not translatable UI sentences, and remain
identical across all six supported languages. `Kodak Ektar 100`
(`RawLab_look_ektar_100_sRGB_v1`, display-sRGB 33³ C-41 negative-to-paper model,
formerly displayed as `Ektar 100 G'MIC`) and `EKTAR 100 RawLab edition`
(`EKTAR_100_Phuket_v2_Strong_FLog2_FGamut_65`, 65³ F-Log2/F-Gamut scan-inspired
model) remain distinct tables with distinct contracts, IDs and artwork.

Catalog IDs equal filename stems (`RawLab_look_*_sRGB_v1`), preserving
backward-compatible edit store and preset references across iOS, Android, macOS
(`builtin:<filename>`) and Windows. Saved edits referencing `RawLab_look_*_sRGB_v1`
automatically render through the clean-room 33³ tables; frozen batch export
copies retain whichever CUBE bytes were frozen at job creation time.

## Color Contracts and Modeling

Every display-sRGB creative look (`RawLab_camera_*` and `RawLab_look_*`)
explicitly declares:

```text
#Gamma:sRGB to sRGB
#Gamut:ITU-R BT.709 to ITU-R BT.709
```

The shared core executes this native display-look contract across CPU (Highway
SIMD), Metal, OpenGL ES, and Direct3D 11: neutral display-sRGB is produced once,
then the 3D LUT is evaluated before strength blending. See the
[color contract](../../lutools/docs/color-contract.md) for backend details.

### Twenty-Three Clean-Room Kodak Sensitometric Looks (33³)

[generate-cleanroom-kodak-luts.py](../../Shared/generate-cleanroom-kodak-luts.py)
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
   - 3-point rational H&D characteristic curves controlling midtone gamma,
     shadow toe / base+fog floor, mid-gray speed anchor, highlight shoulder
     roll-off, and print/projection D-min ceiling.
   - Perceptual Oklab (Bjorn Ottosson's public-domain transform) selective dye
     hue/chroma/lightness shaping, split-tone print / cross-process (`XPRO`)
     balance, and $C^\infty$ symmetric gray-preserving gamut compression.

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
Regenerating [generate.py](../../experiments/ektar100-phuket-v2/generate.py)
reproduces its 65³ F-Log2/F-Gamut CUBE byte-for-byte, reusing
`RawLabMac/Resources/FilmIcons/ektar-100-phuket.png`.

### Five Adapted Camera Looks (`UNCONFIRMED`)

The [historical source audit](source-audit-2026-10-16.json) records the 5
third-party camera originals from the
[author's public share](https://www.reddit.com/r/Lumix/comments/1tgii1i/reverseengineering_camera_color_pipelines_instead/)
and [Drive folder](https://drive.google.com/drive/folders/1P6xJW2-x8pFAm6hP8vNdlDe11Pb06DId).
RawLab interprets the author's "sRGB / Rec709, gamma 2.4" note as black-zero
display BT.709/D65 gamma 2.4 in and out:

```text
RawLab neutral display-sRGB
 -> sRGB decode -> gamma 2.4 encode
 -> original CUBE (OCIO linear interpolation)
 -> gamma 2.4 decode -> sRGB encode
 -> display-sRGB
```

| Look | Output Grid | Sampled Max | Sampled P99 |
| --- | ---: | ---: | ---: |
| Contax ND STD | 65 | 0.002502 | 0.000831 |
| Lumix S1R Vivid | 33 | 0.007332 | 0.001761 |
| Pentax K-5 Reversal | 33 | 0.017153 | 0.001889 |
| Ricoh GR II Hi-BW | 65 | 0.021021 | 0.000838 |
| Ricoh GR II Vivid | 65 | 0.013879 | 0.001968 |

## Artwork and Packaging

The 28 256x256 bitmap illustrations live once in `Shared/BundledLooks/Artwork/`
with generation prompts and hashes in `Artwork/generated-*.json` (plus the
existing Ektar icon in `RawLabMac/Resources/FilmIcons/`). Mac packages CUBEs
under `LUTs`, catalog/artwork in app resources; iOS packages explicit runtime
files under `BundledLooks`; Android packages `films`, `artwork` and
`bundled-looks.json`; Windows packages the same catalog and CUBEs via MSBuild
content items. Each client packages [NOTICE.md](../../Shared/BundledLooks/NOTICE.md).
The horizontal picker grouping order remains Fujifilm (10), Kodak (24), then
Other (5 camera looks + user imports).

## Reproduction

Run from the repository root. Clean-room Kodak LUT generation and Ektar v2
require only Python + NumPy and no external third-party source directory:

```bash
python3 Shared/generate-cleanroom-kodak-luts.py /tmp/rawlab-cleanroom-kodak
python3 Shared/generate-cleanroom-kodak-luts.py Shared/BundledLooks --check
python3 experiments/ektar100-phuket-v2/generate.py --output /tmp/rawlab-ektar-v2.cube
cmp Shared/BundledLooks/EKTAR_100_Phuket_v2_Strong_FLog2_FGamut_65.cube /tmp/rawlab-ektar-v2.cube
python3 -m pytest Shared/tests/test_cleanroom_kodak_luts.py Shared/tests/test_bundled_looks.py Shared/tests/test_lut_source_audit.py Shared/tests/test_prepare_bundled_looks.py -v
```

To re-run the separate OCIO camera-look adapter on the 5 external camera CUBEs:

```bash
python3 -m venv /tmp/rawlab-lutprep-env
/tmp/rawlab-lutprep-env/bin/python -m pip install -r lutools/requirements-lutprep.txt
/tmp/rawlab-lutprep-env/bin/python Shared/prepare-bundled-looks.py /absolute/path/to/camera/luts /tmp/rawlab-adapted-camera-looks
```

## Redistribution Gate (Remaining 5 Camera Looks)

All 24 Kodak-grouped looks are project-authored `GPL-3.0-only` assets with clear
redistribution rights. Only the 5 adapted camera looks remain `UNCONFIRMED`,
tracked in [REDISTRIBUTION_BLOCKED.md](../../Shared/BundledLooks/REDISTRIBUTION_BLOCKED.md)
and `Shared/BundledLooks/adaptation-report.json`. Before removing
`REDISTRIBUTION_BLOCKED.md`, obtain explicit redistribution permission for those
5 camera sources (or replace/retire them) and update `catalog.json`,
`adaptation-report.json` and `NOTICE.md` together.
