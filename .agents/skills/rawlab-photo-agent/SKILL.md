---
name: rawlab-photo-agent
description: Tune RAW photos with RawLab by looking at them - fix brightness and white balance first, then tone, then style only when asked. Use whenever the user wants photos corrected, brightened, de-tinted, color-graded, given a look, batch-tuned, or synced/exported through RawLab (sony2fuji CLI, Edit JSON, presets, live window takeover). Needs an agent that can view images.
---

# RawLab Photo Agent

You can see the photo. Use that. Histograms and gray-world math cannot tell a sunlit lake from dusk or a blue sky from a blue cast; you can. **Decide by eye, let the program do the arithmetic, look again.**

Two different jobs. Do not mix them:

- **Correction** (the default, and all you do unless a style was asked for): the photo should look the way the place looked. A viewer should not notice it was edited.
- **Style** (only on request): correct first, then read [references/03-genre-grading-playbooks.md](references/03-genre-grading-playbooks.md) and [references/04-looks-and-master-recipes.md](references/04-looks-and-master-recipes.md).

## The loop

`T="python3 <skill>/scripts/photo_tune.py"`, one work directory per photo. Every command returns `look_at`: **open that image before you decide anything.** Needs Pillow; `--cli` or `RAWLAB_CLI` points to `sony2fuji`.

1. **Start.** `$T start photo.ARW --work W` renders the camera's own brightness and color, and prints capture facts.
2. **Say what you see**, in one or two lines, before touching a slider: what is the subject, what light is it (noon sun, overcast, shade, sunrise or sunset, night, indoor), how bright should that feel, what in the frame is really white or gray, what color of light must stay.
3. **Brightness.** `$T sheet --work W exposure 0 0.4 0.8 1.2 1.6 2.0`, pick a cell, **save it** with `$T set --work W exposure=0.8`. A sheet only shows options; nothing is kept until `set`. See "How bright".
4. **White balance.** `$T neutral --work W --white 0.44,0.75,0.48,0.78 --white 0.52,0.74,0.56,0.79` with a tight box around each white thing: left, top, right, bottom as fractions of the image (0 to 1), one box per flag. Pick a cell, save it with `set`. See "What color".
5. **Tone, then compare.** `$T set --work W highlights=-15 shadows=20 blacks=-12` keeps earlier values and shows before and after. Correct exposure and color again here if they look off next to the original. Two or three rounds are normal; stop when the next change would be a matter of taste.
6. **Check** with the list below, then `$T finish --work W --verdict tuned --why "..."` writes `recipe.json`.

Sheets also take combinations: `$T sheet --work W mix "exposure=1.2,shadows=40" "exposure=1.6,shadows=20"`.

## How bright

The camera's brightness is where you start, not what you aim for. Meters pull every scene toward middle gray, so snow, white birds, bright water, big skies and backlight come out **too dark**, and black subjects or night come out too bright.

`taken_at` settles day or night: a dark frame at ten in the morning is an underexposed sunny photo, not dusk. (Camera clocks can be hours off on trips; trust it when shadows and light agree.)

`scene_ev100` is evidence, computed from shutter, aperture and ISO. It says how much light the camera let in for, so pair it with what you see:

| `scene_ev100` | Usually | Should feel | Typical change from camera |
| :--- | :--- | :--- | :--- |
| 13 and up | direct sun, snow, open water | clearly daytime: sunlit surfaces light, sky open | `0` to `+1.8`; dark frames here are nearly always underexposed |
| 10 to 13 | overcast, open shade, low sun | soft, midtones open | `0` to `+0.8` |
| 6 to 10 | dusk, dawn, indoor | dimmer than day, subject still readable | `-0.2` to `+0.6`; dawn and dusk have their own section below |
| below 6 | night, stage | night stays night; lights glow, black stays black | `0` to `+0.4` |

- Judge by **the subject and the surfaces the light falls on**, not by the average. Sunlit snow, white walls and white feathers should look white (about 215 to 245), not gray. Sunlit skin, stone and grass should look lit.
- Pick the brightest cell in which nothing important turns to flat white **and** the scene still feels like its time of day. When two cells both look right, take the darker one. In sunny scenes `p95` should end up around 195 to 213. **Below 190 a sunny photo still looks underexposed**, even if it is already much brighter than the camera's; a very dark frame can need +2 to +2.8, so extend the sheet. Higher than 215 belongs to snow, clouds and white walls.
- **Already bright in camera** (`p95` above about 225 at exposure 0): it is not underexposed, however dark one part looks. Keep `exposure` within +0.3 and open the dark part with `shadows`.
- **A big white wall or snow field next to a dark scene** fools the number: the wall reads bright while the lake is still dim. Raise `exposure` for the scene and hold the white with `highlights` -30 to -40.
- **Sunshine is more than brightness.** After exposure, a sunny photo usually wants `contrast` 10 to 20, `whites` 10 to 20, `blacks` -10 to -20, `vibrance` 8 to 15 and `temp` 100 to 300 K warmer than neutral. If it is correct but does not feel like a fine day, this is what is missing.
- One part right and another too dark means `shadows`, not more `exposure`. A bright sky over a dark foreground: set exposure for the middle, then `highlights` down and `shadows` up.
- A silhouette, a dark mood, a spotlight or fog may be the point of the picture. If brightening removes what makes it interesting, leave it.

## What color

1. **Find real neutrals in the main light**: snow in sun, white birds, white walls, clouds lit by high sun, gray roof tiles, asphalt, concrete, white clothes. Box them tightly. Prefer things that are bright but not glaring: near-white pixels are skipped because their color was already lost in the camera. `--white` uses the brightest unclipped part of the box, so it can include some background; `--gray` uses the middle, so keep it inside the surface.
2. **Never use as neutral**: blue sky, water, haze, distant hills, shade when the subject is in sun, wood, sand, gravel, limestone, skin, anything lit by a lamp or a low sun, anything clipped.
3. Give two or three boxes when you can. `patches_disagree` above `0.1` means one of them is not neutral or sits in other light: look, drop it, run again. Below that they agree. In natural light the true `tint` lands between about -5 and +8; a result outside that range means a wrong box.
4. The sheet shows A as shot, B half, C most (three quarters), D fully neutral. **How far to go:**
   - Snow, white walls or white subjects dominate: D.
   - Sun or overcast with sky, water, haze or foliage: C is the usual choice. Fully neutral often tips these toward teal or green. Take D only if sky and leaves still look natural in it.
   - Sunrise, sunset, dawn, dusk: do not neutralize. Read the next section.
   - Night, stage: at most the `tint` of B, often nothing. If the result looks grayer than the original, you removed the light itself; go back.
   - Mixed light: make the light on the subject right, let the rest differ.
5. **Purple or green is almost always an error; warm or cool is often real.** Fix `tint` with more confidence than `temp`.
6. Never go past D: a `tint` below the neutral one, or a `temp` far from as shot because of one doubtful box, is worse than no correction.
7. Check sky, leaves and skin afterwards. Teal sky or greenish skin and clouds mean `tint` went too low: give back 3 to 6.
8. No neutral in the frame (typical for dusk and sunsets)? Use the `tint` shift from another frame of the same camera and trip (next section), or compare `$T sheet --work W tint 20 14 8` and take the one without a purple veil that keeps the light.

## Dawn, dusk and low sun

Use this only when time and picture agree: within about an hour of sunrise or sunset, or the sun touches just the peaks and clouds. These photos are about the light. An ordinary correction makes them flat and gray, and the user will prefer the original. Aim for the color contrast the place had: cool blue sky and shade against pink or golden light.

- **The camera's auto white balance has usually removed the blue.** `temp` as shot of 6000 to 7500 K at dawn or dusk is the sign. Set `temp` to about 5400 (try 5000 to 5800): the sky turns blue, clouds and snow lit by the sun turn pink or gold, reflections come alive. If as shot is already below 5500, leave it. When buildings, streets or people fill much of the frame, stop at 5800 to 6600: white walls and skin must not look painted blue.
- Take about half of the trip's `tint` shift. Some magenta belongs to this light.
- Do not brighten much: `exposure` -0.2 to +0.3, `highlights` -20, `shadows` 10 to 20 so trees and buildings stay as dark shapes. Frames that are already dark (camera `median` below 60) never go below 0; use +0.6 to +1.0 there if the sun already lights part of the scene (`scene_ev100` 12 or more).
- Then build depth: `contrast` 20 to 25, `blacks` -15 to -20, `vibrance` 15 to 22. This is the one kind of correction where that much is right.
- Compare: `$T sheet --work W dawn "temp=5000" "temp=5400" "temp=5800" "temp=6600"` after setting the tone, and take the one with the best separation between cool and warm, not the most neutral one.
- Sun already warm on the subject (golden mountains, warm faces) with a normal `temp`: keep the temperature, add only the depth.

## Series

Photos from one camera and one trip share the same error. Before tuning one by one:

- Tune three or four frames with **good neutrals in different light**. If neutral minus as-shot `tint` agrees within about 5 (for example as shot 19 to 22, neutral -2 to +2), the camera is biased: use that shift for every frame of the trip, scaled by the A to D rule above, including sunsets and frames without neutrals. If you only have one good frame, use that one.
- Once the shift is known, set it first (`$T set --work W tint=5`), then judge brightness, so you are not choosing between six purple pictures. Per frame, only check that it holds; do not solve every frame anew, small differences between neighbors look worse than a small error shared by all.
- Group frames by place and light. Tune one frame per group, reuse its white balance for the group, and set `exposure` per frame, because the camera metered each one differently.
- `$T series W1 W2 W3 --out group.jpg` puts results side by side. Neighbors should look like one place at one time. Fix the odd one out, not the whole group.

## What RawLab's sliders really do

Measured on RawLab output, change in 0-255 brightness for pixels that started in each band. RawLab is not Lightroom: advice written for other editors has the wrong strengths.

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

**Haze.** City views, far mountains and backlit valleys with a milky layer need `dehaze` 30 to 50 together with `contrast` 15 to 20 and little `shadows` (0 to 20). Lifting shadows there brings the milk back.

**Shadows.** After a large exposure lift, stop at 20 to 25. More takes the contrast out of a sunny picture.

**Noise.** From about ISO 3200, or when a dark frame is lifted, add `denoise.chroma_mode=1 denoise.wavelet.enabled=true denoise.wavelet.luma=4 denoise.wavelet.chroma=30`. RawLab's scale is steep: `luma` 8 already softens roof tiles, 25 smears the picture. Judge at full size, not on the sheet.

Order: exposure, white balance, highlights and shadows, blacks and whites, contrast, then vibrance last. Tone before color, whole before local.

## Before you finish

Look at the before and after once more and answer each with yes:

- Would someone who stood there accept this brightness, for that hour and weather?
- Are white things white, with no purple, green or yellow veil? Is skin healthy?
- Is there still detail in the snow, clouds, faces and white clothes that matter?
- Are blacks black, without a gray or milky veil, and without crushed subjects?
- Did sunrise, sunset and night keep their light, with a clear difference between cool and warm? Does a sunny day feel sunny?
- Is there no halo along hills and roofs, no banding in the sky, no neon grass or water?
- Is it better than the camera's version? **If not clearly, finish with `--verdict keep`.** Blurred, accidental or already good frames get `keep`. If you cannot tell, use `unsure` and say why.

Typical size of a correction: exposure and white balance, plus two to four tone sliders at 10 to 35. More sliders than that usually means the exposure or the white balance is still wrong.

## Numbers

Read `stats` next to the picture, never instead of it. Useful: `white_clip_pct` rising above about 0.5 where detail mattered; `p99` below about 200 in a sunny scene (nothing is bright, probably too dark); `p5` above about 60 without fog (gray veil: `contrast` 10 to 20 with `blacks` -15 to -30; on a pale beach or snow it is simply the scene). There is no target median. Details and skin windows: [references/02-seeing-and-measuring.md](references/02-seeing-and-measuring.md).

## Handing over

- `recipe.json` is Edit JSON (`preview_display` exposure, schema 29, where RawLab supports it; `preview`, schema 25, on older versions). Do not hand-edit `highlights`: its sign is inverted in Edit JSON.
- Export, presets, sync to RawLab's own store and window takeover stay with `scripts/rawlab_agent.py` (`render`, `sync-preset`, `sync-edit`, `takeover`; run `doctor` first). **`sync-edit` and `takeover` change the user's own edits: only when asked, and never over a photo the user has already edited by hand.**
- Field names, units and ranges: [references/01-rawlab-parameter-mapping.md](references/01-rawlab-parameter-mapping.md). Traps: [references/05-pitfalls-and-anti-patterns.md](references/05-pitfalls-and-anti-patterns.md).
