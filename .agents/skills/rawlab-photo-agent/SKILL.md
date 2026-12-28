---
name: rawlab-photo-agent
description: Tune RAW photos with RawLab by looking at them - fix brightness and white balance first, then tone, then style only when asked. Use whenever the user wants photos corrected, brightened, de-tinted, color-graded, given a look, batch-tuned, or synced/exported through RawLab (sony2fuji CLI, Edit JSON, presets, live window takeover). Needs an agent that can view images.
---

# RawLab Photo Agent

You can see the photo. Use that. Histograms and gray-world math cannot tell a sunlit lake from dusk or a blue sky from a blue cast; you can. **Decide by eye, let the program do the arithmetic, look again.**

Two different jobs. Do not mix them:

- **Correction** (the default, and all you do unless a style was asked for): the photo should look the way the place looked. A viewer should not notice it was edited.
- **Style** (only on request): correct first, then read [references/03-genre-grading-playbooks.md](references/03-genre-grading-playbooks.md) and [references/04-looks-and-master-recipes.md](references/04-looks-and-master-recipes.md).

**Whose taste.** If `~/.config/rawlab/photo-taste.md` exists (or the file named by `RAWLAB_PHOTO_TASTE`), read it before the first photo. It holds what this photographer keeps asking for. It decides between good versions and wins over the defaults here; it does not excuse a color cast or lost detail. Add a line only after the same remark on several photos, and tell the photographer what you added. Never put a personal preference into this guide.

## The loop

`T="python3 <skill>/scripts/photo_tune.py"`, one work directory per photo. Every command returns `look_at`: **open that image before you decide anything.** Needs Pillow; `--cli` or `RAWLAB_CLI` points to `sony2fuji`.

1. **Start.** `$T start photo.ARW --work W` renders the camera's own brightness and color, and prints capture facts.
2. **Say what you see** before touching a slider. See "Read the light first".
3. **Brightness.** `$T sheet --work W exposure 0 0.4 0.8 1.2 1.6 2.0`, pick a cell, **save it** with `$T set --work W exposure=0.8`. A sheet only shows options; nothing is kept until `set`. See "How bright".
4. **White balance.** `$T neutral --work W --white 0.44,0.75,0.48,0.78 --white 0.52,0.74,0.56,0.79` with a tight box around each white thing: left, top, right, bottom as fractions of the image (0 to 1), one box per flag. Pick a cell, save it with `set`. See "What color".
5. **Tone, then compare.** `$T set --work W highlights=-15 shadows=20 blacks=-12` keeps earlier values and shows before and after. Correct exposure and color again here if they look off next to the original. Two or three rounds are normal; stop when the next change would be a matter of taste.
6. **Level.** If the horizon or the uprights lean, `$T level --work W --line 0.05,0.62,0.9,0.61` measures it. See "Level".
7. **Check** with the list below, then `$T finish --work W --verdict tuned --why "..."` writes `recipe.json`.

Sheets also take combinations: `$T sheet --work W mix "exposure=1.2,shadows=40" "exposure=1.6,shadows=20"`.

## Read the light first

Every later choice follows from these five answers. Write them down in one or two lines.

1. **Main light**: what lights the subject? Sun, sky (shade, overcast), low sun, twilight, lamps, stage, several at once. If only peaks, roofs or treetops are in the sun and the ground lies in shadow, the sun is low, however blue the sky is. If you hesitate between two answers, choose the one that needs the smaller change.
2. **Hard or soft**: sharp shadows or none. Hard light brings its own contrast; soft light and haze need some help.
3. **Subject and surfaces**: what matters, and what is it made of? Skin, snow, leaves, stone, metal.
4. **What is truly white, gray and black** in the main light? If nothing is, say so.
5. **The point of the picture**: a fine day, quiet, warmth, drama, a silhouette, fog. A correction that removes it is wrong, however good the numbers are.

`taken_at` and `scene_ev100` (light level computed from shutter, aperture and ISO) check your reading. About 14 to 16 is sun, 11 to 13 overcast or open shade, 7 to 10 low sun or just after sunset, 4 to 7 lit rooms, below 4 night. A dark frame at ten in the morning with 15 is underexposed, not dusk. Camera clocks can be hours off when traveling; trust them when they agree with shadows and light.

## How bright

**Why the camera is wrong:** its meter turns any scene into middle gray. Scenes made of bright things (snow, sand, white walls, water, big skies, backlight) come out too dark; scenes made of dark things (night, dark clothes, forest, a black stage) come out too bright. It also protects highlights that may not matter.

**What is right:** a surface looks right when it is as light as its material should be in that light. Known materials are your ruler. In the main light, on a sunny or well-lit scene:

| Material | Reflects | Display value, roughly |
| :--- | ---: | ---: |
| snow, white paper, white feathers, white walls | 80 to 90% | 225 to 245, with texture |
| light skin / medium / dark skin | 35 / 20 / 10% | 160 to 200 / 120 to 160 / 80 to 120 |
| concrete, dry stone, dry sand | 25 to 40% | 130 to 190 |
| grass, leaves, gray card | 10 to 18% | 90 to 130 |
| wet stone, asphalt, dark wood | 5 to 10% | 60 to 95 |
| black cloth, deep shadow | under 4% | under 50 |

Then shift the whole ruler for the light, because eyes do not adapt fully when it is dim: overcast slightly lower, rooms lower still, twilight about one to two stops lower, night only lamps and what they touch are bright. Surfaces in shade inside a sunny picture sit one to one and a half stops below the same material in sun.

- Pick one or two surfaces in the **main light** and let the program read them: `$T sheet --work W exposure 0 0.4 0.8 1.2 1.6 2.0 --read 0.44,0.75,0.48,0.78`. Each cell then lists the value of that surface. Take the cells where the ruler is right, and among them decide by eye. If a "white" reads darker than stone or grass in the same light, the box is misplaced: look again, do not brighten for it. No known surface should end up above its value.
- **Ask what the brightest matte surface is.** Lamps, sun glints and the sun itself do not count. If it is snow or a white wall and reads 150, the frame is underexposed, even if it already looks better than the camera's. If the brightest thing is a leaf, nothing needs to be near white.
- **A dim place must stay dimmer than a sunny one.** Below about 10 in `scene_ev100` (rooms, churches, dusk, a covered street) the meter has often lifted the frame to daylight level already. Count on a middle tone (`median`) of at most about 130 and `p95` of about 210. If the camera is there already, add nothing or almost nothing: dark surroundings around a lit subject are the scene, not a fault. Dawn sky is not white either; when half of the frame moves above 215, go back.
- **Something should be bright where the sun shines.** If `p99` stays below about 135 although sun touches a peak, a wall or a cloud, lift until that spot glows, also at dawn.
- **Highlights pay for exposure.** Whatever you add lifts sunlit stone, white shirts and clouds too, and they lose their texture first. After every lift look at the brightest textured surface at full size. If `p99` went above about 232, or above the camera's value when that was higher, lower `highlights` (-15 to -45) until the texture is back.
- **A face outranks everything else.** With a person as the subject, set exposure for the skin, even if floor or walls come out a little above their value.
- Bright enough and still dull? Then it lacks contrast or color, not exposure. See "Depth and color".
- One part right and another too dark: that is contrast between lights, not exposure. Set exposure for the subject, then `highlights` down and `shadows` up, moderately.
- A large white surface next to a dark scene: expose for the scene and hold the white with `highlights`.
- A silhouette, fog, a spotlight on black: judge the lit or glowing part, leave the rest dark or pale.
- **Darkening needs a reason:** a surface above its ruler value, or a night that the meter lifted to dusk. A night with a black sky needs none. A dim mood alone is not a reason; the camera's version of low sun and backlight is usually dark enough.
- When two cells both look right, take the darker one for dim light and the brighter one for sunshine.

Sheets start at `0 0.4 0.8 1.2 1.6 2.0`. Extend them when the frame is far off (up to +3), and use steps of 0.2 around 0, including negative values, when it is dim or already bright.

## What color

White balance removes the color of the light, **as far as the viewer's eyes would have adapted to it**. Two axes, two very different rules:

- **`tint`, green to magenta: almost always an error.** Sun, sky, fire and filament lamps all lie close to one line of natural colors; none of them is green or purple. The cast comes from the camera or its profile, from leaves that fooled auto white balance (it answers green with magenta), from tinted glass, from fluorescent or cheap LED lamps. Remove it. Exceptions: neon, stage light, aurora, and skin under trees (judge the skin).
- **`temp`, blue to yellow: often real.** The setting names the light that will look white. Set to the light's own temperature, the picture is neutral. Set to daylight, about 5500 K, the light shows its color: lamps glow orange, twilight turns blue. Everything between is a mix, and the right mix depends on how far eyes adapt:

| Light | Eyes adapt | Set `temp` |
| :--- | :--- | :--- |
| sun, overcast | fully | neutral, or slightly warm for sunshine |
| shade as the main light | nearly | close to neutral. On a sunny day lean to the warm side: stone gray, not blue |
| lit room, candlelight, restaurant | mostly | between lamp and daylight, near the lamp: whites stay a little creamy, skin looks alive |
| sunset, sunrise, twilight, blue hour | little | from the camera's value **toward daylight, and stop where warm and cool are both clearly there** |
| city night, mixed lamps | to neither | the camera's value or somewhat warmer. Lamps are golden: when they turn white and the streets blue, `temp` is too low. Sky black or deep blue, not brown or purple |
| stage, neon | none | leave it |

**The camera's auto white balance** (`as_shot`) is only a guess from the colors in the frame. It usually gets sun right, removes the mood of dawn, dusk and lamps by half or more, and is misled by frames full of one color: leaves, sea, wood, a red wall. At dawn or dusk it can miss on either side. Well above daylight, it canceled the blue: go down, and the sky turns blue while the last light turns pink. Well below, it canceled the gold or followed the lamps: go up, often only a third of the way. Compare three or four steps between `as_shot` and 5500. When the whole frame has become one color, blue or yellow, you went too far. With people or buildings in the frame, stop earlier.

**Daylight has limits.** Light from a high sun is about 5000 to 5600 K, from clouds 6000 to 6500, from blue sky in the shade higher still. An `as_shot` below about 4700 outdoors in the daytime is therefore not the light: yellow leaves, dry grass, wood or brick fooled the camera, and it answered with blue. (Below about 8 in `scene_ev100` the place is lit by lamps or dusk, and this does not apply.) Compare 4700, 5100 and 5500 and take the one where stone and asphalt are gray and sunny spots feel warm. **Under trees** the light really is a little green, because leaves filter and reflect it. The camera answers with magenta, seen as purple bark, stone and shadows. Lower `tint` until the purple is gone, and accept neutral things that keep a trace of green.

**`tint` at sunset and at night.** Nothing is neutral then, but sun, sky, fire and filament lamps all lie on one line of natural colors. `$T glow --work W` reads the brightest part and computes how far it is off that line, toward green or magenta; add `--lamps` at night and `--box` when the glow is only in one place. It answers `usable: false` when the bright part is blue sky or haze, then keep the camera's `tint`. Look at the result: clouds and stone in that light are gold, orange or pink, never yellow-green; clouds in shade are gray, blue or violet, never teal; a night sky is black or deep blue, not purple. Blue haze in a valley is not a cast.

Finding the error:

1. Box real neutrals **in the main light**: snow, white feathers, white or gray paint, clouds under high sun, asphalt, concrete, white clothes, paper. `--white` uses the brightest unclipped part of the box; `--gray` the middle, so keep it inside the surface. Near-white pixels are skipped because their color was already lost in the camera.
2. Never box blue sky, water, haze, distant hills, sand, wood, limestone, skin, clothes that may be cream or bluish, anything in another light than the subject.
3. Two or three boxes beat one. `patches_disagree` above 0.1 means that one is not neutral or sits in other light: look, drop it, run again.
4. The sheet shows A as shot, B half, C three quarters, D fully neutral. **The better the evidence, the further you go on `tint`:** D when two neutrals agree or a white surface fills the frame; C when you have one modest box; B when the evidence is indirect. For `temp`, follow the table above, not the letter.
5. **The number itself says nothing.** The `tint` that is neutral in daylight is 2 on one camera and 20 on another, because each camera profile has its own zero. Never pull a value toward 0 or toward a number from another photo. Judge the shift from `as_shot` and the picture. A shift above 20 usually means a wrong box or an artificial light.
6. No neutral at all? Keep the camera's `tint` unless you see a cast. If you do, compare values around it (`as_shot` +8, 0, -8, -16) and judge colors everyone knows: skin, grass, asphalt, clouds. Going too far shows first as teal sky, green clouds or sickly skin; too little as pink clouds, purple shadows or reddish ground.

## Depth and color

Raising exposure and lifting shadows flatten a picture. A corrected photo needs its depth back.

- **Anchor black.** Something should be black, or nearly: a gap, a dark coat, the far side of a trunk. If the darkest part is gray and there is no fog, use `blacks` down, then `contrast`. If real black is already there (`p5` under about 8), leave `blacks` at 0 and add little contrast, or the dark half of the picture closes up. Each lift of `shadows` needs some of both.
- **Match contrast to the light.** Sunshine has crisp shadows; if they look milky, add `contrast` and `whites`. Overcast light is soft, so add a little and stop before it looks like sun. Portraits need less than landscapes.
- **Shadows show the light.** Lift them until the subject reads, not until they disappear. After a large exposure lift they rarely need more than 20 to 25.
- **Haze** is a layer of bright air: contrast and color fall with distance. `dehaze` 30 to 50 with some `contrast` and little `shadows` removes most of it. Keep far things lighter and paler than near ones, or the depth is gone. Dehaze also strengthens the blue or cyan that is left in the distance, so check `temp` again after it. Haze lit by a low sun is part of the hour: at most 10 to 20. Fog that is the subject stays.
- **Color grows by itself** when exposure, contrast or dehaze go up. Look again before adding `vibrance`. Colors that are already rich get none; gray light gets 5 to 15; skin in the frame, stay below 10. Sky and grass that catch the eye before the subject are too strong.
- **Low sun and twilight live on color contrast**: warm light against cool sky and shade. Set `temp` as described above, keep the frame dim, keep `shadows` low so trees and buildings stay as shapes, then, unless large parts are black already, give more depth than usual (`contrast` 15 to 25, `blacks` -15 to -20). Add `vibrance` only where the picture is still gray. White walls and skin should lean blue or gold, not look painted.

**Lens.** `start` looks up the lens and corrects distortion and color fringes for the whole session. `lens: matched` means it worked; `no_lens` or `missing_focal_length` means an old or manual lens, then nothing changes. Use `start --no-lens` only when the distortion is wanted, as with a fisheye. RawLab's own X3F rendering has no lens correction.

**Capture sharpening** is on by default and restores what the optics softened. Leave it on; it is not a look. For a very grainy frame switch it off (`capture_sharpening.enabled=false`), because it sharpens grain as well.

**Noise.** Colored specks carry no detail, brightness grain does. So remove color noise and leave the grain: `denoise.chroma_mode=1 denoise.wavelet.enabled=true denoise.wavelet.luma=0 denoise.wavelet.chroma=30` when specks show at full size. **Lifting is the same as shooting at a higher ISO:** multiply the ISO by two for every stop you add, so ISO 1600 with `exposure` +1 counts as 3200. From about 2500 on, or when deep shadows were opened a lot, switch it on; small and old sensors need it earlier. Brightness denoise costs texture quickly (`luma` 8 already softens roof tiles); leave it at 0 unless the user asks for a smoother picture. **AI denoise is better than both**, because it removes the grain and keeps the texture. Use it for the final file of photos that needed color denoise, when the command line has it (`sony2fuji --help` lists `--ai-denoise`) and a model is on the machine:

  `sony2fuji --recipe recipe.json --ai-denoise quality --ai-model-dir DIR --lens-database DIR --json`

  Add an `output` block to `recipe.json` first; `finish` leaves it out. Keep the strength at 1.0: lower values let colored specks through again. It switches the other denoise and capture sharpening off by itself. It needs a hardware GPU and a RAW that is not X3F, and it fails with `ai_unavailable`, `ai_failed` or `invalid_argument` instead of writing a picture without it. Tune with the small previews first, since AI denoise changes neither brightness nor color. Without it, keep the color denoise and name the photos that would gain from the app.

## Level

A slight unintended tilt disturbs more than it seems, most of all with sea, skylines and buildings. Do it last, because boxes and lines refer to the picture as taken.

- Mark long, clean lines that are level or upright **in reality**, and end them where the edge ends: the sea horizon, the far shore, window frames, corners of buildings, masts. `$T level --work W --line x0,y0,x1,y1`, one flag per line. The program finds the exact slope near your line and tells you when it cannot.
- Not level in the picture: hills, roads, bridge decks, near shores, piers, pool edges, roofs and rows of windows seen at an angle. They run away from the camera, so they slope even when the camera was held straight. When such a line disagrees with a tower, mast or sign post near the middle, the upright is right.
- A camera pointed up or down makes uprights lean toward or away from the middle. That is perspective, not tilt. Mark uprights on both sides of the middle and the program separates the two; a single upright only counts near the middle.
- An angle that rests only on posts, walls or windows changes with where the lines are placed. Measure it twice with newly placed lines, and turn only when both agree within half a degree.
- Two lines that agree are proof; one short or faint line is not, and the program says so. A pier or shore running away from the camera looks like a horizon and is not: when level lines disagree, look for a second clean part of the true horizon. If you cannot find proof, leave the picture as it is and tell the photographer that it may lean.
- Set it when B clearly looks calmer: `$T set --work W straighten=-1.2`. Positive turns clockwise. Leave tilts below 0.25 degrees, and strong ones that were meant. The picture is enlarged a little to fill the frame, so check that no foot, head or tower at the edge is cut off.

## What fools camera and editor

| Scene | Typical trap | Aim for |
| :--- | :--- | :--- |
| snow, beach, white rooms | gray and bluish white | white that is white, with texture; shadows in snow may stay blue |
| forest, garden, lawn | auto balance turns it magenta or yellow; meter too bright | clean greens of several kinds, dark trunks, neutral bark and stone |
| portrait | background decides exposure and color | the face: right lightness, healthy color, soft contrast; the rest follows |
| backlight | subject black, or sky washed out after rescue | decide: silhouette, or open the subject by one stop and accept a bright edge |
| lamp-lit room | orange soup, or sterile white after full correction | creamy whites, natural skin, warm corners |
| mixed window and lamp light | neither is right | neutral where the subject is; let the other side stay warm or blue |
| city night | meter lifts night to dusk; brown sky | black sky, glowing windows, readable street |
| museum, stage, spotlight | black background pulls exposure up | the lit object keeps texture; the background may be black |
| sunset, twilight | neutralized and brightened into a dull day | the hour is still visible |
| flowers and strong colors | one channel clips before the others, petals turn flat | lower `exposure` or `highlights` until veins show; no `vibrance` |
| haze, aerial views | milky, blue, low contrast | clear near part, light far part |

## Series

Photos of one place at one time should look like it.

- **Group before you tune**: first by camera model, then by place and light. Every camera has its own error, so nothing measured on one is valid for another, not even on the same day.
- **Does this camera have a constant cast?** Do not assume it, measure: run `neutral` on three or more frames with good neutrals in different light, then `$T bias W1 W2 W3 ...`. It groups by camera and tells you whether the needed `tint` shift is the same. If it is, apply it to that camera's frames without neutrals **from the same shoot and in similar light** (`as_shot` temperature near the measured range), half to two thirds of it at dawn, dusk or elsewhere, and check each by eye. The same camera can need another shift under lamps, at dusk or in another year, because its settings and the light differ. If the shifts disagree, solve each group on its own.
- **Same light means the same place, minutes apart.** Zooming, an upright frame or a few steps aside do not start a new group; another kind of light does.
- **Tune one frame per group, then let the others follow.** Take one the photographer already approved, otherwise one whose exposure lies in the middle of the group. The others take over its `temp`, `tint` and tone settings unchanged. The camera's own white balance jumps between frames while the light does not.
- **`exposure` is set per frame, from the difference in `scene_ev100`** (more precisely from aperture, shutter and ISO). A frame that is 1 EV higher got half the light, so the full match is the tuned frame's `exposure` plus 1.
  - Dawn, dusk and night: use the full match. A sky that really grew brighter between two frames may look brighter.
  - Daytime: go only half way, because half of the difference is the camera answering to what is in the frame. Then look. Lift further when the frame stays clearly darker than the tuned one, or has no bright part at all, as when the camera points down. Go back when it is clearly brighter: a cloud moved.
  - Highlights still decide the upper limit. With the sun in the frame, a small white area around it is normal.
  - Aperture and shutter do not know about a filter on the lens. When a frame is far darker than its numbers say, trust the picture.
- Tilt belongs to the single frame. Measure it for each one, never copy it.
- `$T series W1 W2 W3 --out group.jpg` puts results side by side. Fix the odd one out, not the whole group.

## What RawLab's sliders really do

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

**Using Lightroom or Camera Raw advice.** Their tutorials work here once the numbers are converted. Measured on RAW against Lightroom Classic 15.5.1 with the current processing version 4. These are starting points, not equivalents: Lightroom's highlights, shadows, whites and contrast also react to the whole picture, RawLab's do not. Convert, look, adjust.

| Their slider | Start in RawLab with |
| :--- | :--- |
| Exposure within 1.5, Temp 4000 to 25000 K, Tint, Blacks, Saturation -100 to +50 | the same number |
| Whites within 50 | the same or slightly less. Beyond that Lightroom does more, most of all in pictures without bright parts |
| Contrast | 0.8 of it. Recipes with processing version 5 or later: the same number (version 5 comes with a release after 0.19.0; `processing.version` in the recipe tells) |
| Highlights -20 to -50 | 0.8 of it. Stop at -45: Lightroom keeps pure white white, RawLab turns it gray |
| Shadows | no factor. Lightroom also lifts the midtones, so take a moderate value and add a little `exposure` |
| Vibrance, positive up to +50 | 0.4 of it, less with red lips or clothes |
| Texture +5 to +38 / negative | 2.5 times / 1.3 times. Higher values cannot be reached |
| Dehaze +10 to +35 | twice as much. Higher values cannot be reached |
| Dehaze, negative | never: -25 already turns black into gray |
| Clarity, positive | do not translate: RawLab sharpens fine grain where Lightroom adds volume. Use a little `texture` and `contrast` |

On JPEG and TIFF only blacks, contrast (0.8), saturation and whites up to +50 carry over. `exposure` clips hard there, and `temp` and `tint` use another scale.

Order: exposure, white balance, highlights and shadows, blacks and whites, contrast, then vibrance last. Tone before color, whole before local.

## Before you finish

Look at the before and after once more and answer each with yes:

- Would someone who stood there accept this brightness, for that hour and weather?
- Are white things as white as this light allows, with no purple or green veil? Is skin healthy?
- Is there still detail in the snow, clouds, faces and white clothes that matter?
- Are blacks black, without a gray or milky veil, and without crushed subjects?
- Can you still tell the hour and the weather? Does sunshine feel sunny, twilight cool, lamplight warm?
- Do the horizon and the walls stand straight?
- Is there no halo along hills and roofs, no banding in the sky, no neon grass or water?
- Is it better than the camera's version? **If not clearly, finish with `--verdict keep`.** Blurred, accidental or already good frames get `keep`. If you cannot tell, use `unsure` and say why. When another model or a person helps to judge, ask blind: show both without saying which one was edited, once in each order. Told which is the edit, a judge prefers it every time.

Typical size of a correction: exposure and white balance, plus two to four tone sliders at 10 to 35. More sliders than that usually means the exposure or the white balance is still wrong.

## Numbers

Read `stats` next to the picture, never instead of it. Useful: `white_clip_pct` rising above about 0.5 where detail mattered; `p99` below about 200 in a sunny scene (nothing is bright, probably too dark); `p5` above about 60 without fog (gray veil: `contrast` 10 to 20 with `blacks` -15 to -30; on a pale beach or snow it is simply the scene). There is no target median. Details and skin windows: [references/02-seeing-and-measuring.md](references/02-seeing-and-measuring.md).

## Handing over

- `recipe.json` is Edit JSON (`preview_display` exposure, schema 29, where RawLab supports it; `preview`, schema 25, on older versions). Do not hand-edit `highlights`: its sign is inverted in Edit JSON.
- Export, presets, sync to RawLab's own store and window takeover stay with `scripts/rawlab_agent.py` (`render`, `sync-preset`, `sync-edit`, `takeover`; run `doctor` first). **`sync-edit` and `takeover` change the user's own edits: only when asked, and never over a photo the user has already edited by hand.**
- Field names, units and ranges: [references/01-rawlab-parameter-mapping.md](references/01-rawlab-parameter-mapping.md). Traps: [references/05-pitfalls-and-anti-patterns.md](references/05-pitfalls-and-anti-patterns.md).
