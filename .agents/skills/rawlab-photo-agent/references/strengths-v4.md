# Strengths for processing version 4

Numbers for the names in *italics* in [SKILL.md](../SKILL.md). They belong to `processing.version` 4 in the recipe, up to and including RawLab 0.19.0. Slider values are in the units of the RawLab window.

## Strengths

Start light or medium. Strong is where harm begins.

| Name | Slider | Light | Medium | Strong | Notes |
| :--- | :--- | ---: | ---: | ---: | :--- |
| highlight recovery | `highlights` | -15 | -30 | -45 | below -45 near-white snow and cloud turn gray |
| shadow lift | `shadows` | 15 | 25 | 40 | from 30 on the darkest parts turn milky: add a *black anchor* |
| ground against the sun | `shadows` | 35 | 45 | 55 | with `blacks` 0 and `highlights` -45, after `exposure` has gone as far as the sky allows |
| black anchor | `blacks` | -10 | -20 | -30 | gentle, does not clear a gray veil alone |
| sparkle | `whites` | 10 | 15 | 25 | |
| contrast | `contrast` | 5 | 10 | 15 | |
| low-sun contrast | `contrast` | 15 | 20 | 25 | |
| gray veil | `contrast` | 10 | 15 | 20 | together with *black anchor*, medium to strong |
| haze removal | `dehaze` | 30 | 45 | 50 | 10 shows nothing; 80 turns bright parts dirty |
| haze at low sun | `dehaze` | 12 | 18 | 20 | the haze belongs to the hour, keep most of it |
| color lift | `vibrance` | 5 | 10 | 15 | above 15 water and grass turn neon first |

- **Color denoise**: `denoise.chroma_mode=1 denoise.wavelet.enabled=true denoise.wavelet.luma=0 denoise.wavelet.chroma=30`. For brightness, `luma` 8 already softens roof tiles.
- **Mild shadow wheel** for a cast in dark areas only: `color_grading.shadows` with saturation 2 to 6.

## Starting tone for each light

A first step to look at, not a result. If real black is already there, set `blacks` to 0 and keep `contrast` at 8 or less.

| Light | contrast | blacks | whites | highlights | shadows | vibrance |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: |
| sun | 12 | -12 | 8 | 0 | 0 | 8 |
| overcast | 8 | -8 | 0 | 0 | 0 | 8 |
| shade | 8 | -8 | 0 | 0 | 0 | 5 |
| low_sun | 20 | -16 | 0 | -20 | 12 | 6 |
| twilight | 22 | -18 | 0 | -20 | 15 | 16 |
| lamps | 5 | -6 | 0 | -12 | 0 | 0 |
| night | 8 | -6 | 0 | -20 | 0 | 0 |
| stage | 0 | 0 | 0 | -10 | 0 | 0 |
| mixed | 6 | -6 | 0 | -15 | 0 | 0 |

## What each slider does

Measured on RawLab output, change in 0-255 brightness for pixels that started in each band; approximate, it varies with the picture.

| Slider (UI units) | 5-25 | 25-60 | 60-110 | 110-160 | 160-205 | 205-250 | Color | Use it for |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :--- |
| `exposure +0.5` | +8 | +14 | +21 | +25 | +22 | +11 | 1.0x | overall brightness; highlights roll off, so +1.5 rarely clips |
| `shadows +50` | +18 | +18 | +11 | +3 | 0 | 0 | 1.05x | dark foreground; +20 to +40 is plenty |
| `highlights -50` | 0 | 0 | -1 | -9 | -21 | -31 | 1.0x | bright sky and cloud; strong, above -40 turns white into gray |
| `whites +30` | 0 | +1 | +3 | +6 | +8 | +8 | 1.04x | a little sparkle; gentle, safe to +30 |
| `blacks -30` | -5 | -5 | -4 | -3 | -2 | -1 | 1.02x | anchors lifted shadows; gentle, cannot clear a gray veil alone |
| `contrast +30` | -7 | -9 | -6 | +1 | +7 | +7 | 1.1x | flat light; also deepens color |
| `s_curve +40` | -6 | -12 | -10 | +5 | +14 | +8 | 1.2x | stronger than contrast; rarely needed in correction |
| `dehaze +50` | -1 | -2 | -5 | -7 | -11 | -7 | 1.16x | real haze: +30 light, +40 to +50 strong; +80 turns dirty |
| `vibrance +30` | 0 | 0 | 0 | 0 | 0 | 0 | 1.3x | strong here; +5 to +15 is the useful range |
| `saturation +20` | 0 | 0 | 0 | 0 | 0 | 0 | 1.2x | blunt; avoid in correction |

## Lightroom and Camera Raw advice

**Using Lightroom or Camera Raw advice.** Their tutorials work here once the numbers are converted. Measured on RAW against Lightroom Classic 15.5.1 with processing version 4. These are starting points, not equivalents: Lightroom's highlights, shadows, whites and contrast also react to the whole picture, RawLab's do not. Convert, look, adjust.

| Their slider | Start in RawLab with |
| :--- | :--- |
| Exposure within 1.5, Temp 4000 to 25000 K, Tint, Blacks, Saturation -100 to +50 | the same number |
| Whites within 50 | the same or slightly less. Beyond that Lightroom does more, most of all in pictures without bright parts |
| Contrast | 0.8 of it |
| Highlights -20 to -50 | 0.8 of it. Stop at -45: Lightroom keeps pure white white, RawLab turns it gray |
| Shadows | no factor. Lightroom also lifts the midtones, so take a moderate value and add a little `exposure` |
| Vibrance, positive up to +50 | 0.4 of it, less with red lips or clothes |
| Texture +5 to +38 / negative | 2.5 times / 1.3 times. Higher values cannot be reached |
| Dehaze +10 to +35 | twice as much. Higher values cannot be reached |
| Dehaze, negative | never: -25 already turns black into gray |
| Clarity, positive | do not translate: RawLab sharpens fine grain where Lightroom adds volume. Use a little `texture` and `contrast` |

On JPEG and TIFF only blacks, contrast (0.8), saturation and whites up to +50 carry over. `exposure` clips hard there, and `temp` and `tint` use another scale.
