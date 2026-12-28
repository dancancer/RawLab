# 05 · Traps

Seen on real RawLab output, or carried over from general practice where marked *(general)*.

## Judging

1. **Trusting the camera's brightness.** On a sunny trip most lake, snow and gull frames were 0.5 to 1.8 stops too dark in camera. Matching the camera JPEG reproduces the mistake.
2. **Trusting the average color.** On frames full of blue sky and water, gray-world correction moved `tint` by 1 where the white birds asked for 20.
3. **Chasing a target histogram.** Fog, snow, night and silhouettes have no "balanced" histogram.
4. **Judging a frame alone when it has neighbors.** Ten good-looking frames of one lake with ten different blues is a failed batch.
5. **Judging from memory after strong colors** *(general)*. Eyes adapt. Use the side-by-side sheet.
6. **Finishing blind.** Never write, sync or export a recipe whose result you have not looked at.

## White balance

7. **Boxing something that is not neutral.** Gravel, limestone, dry grass, wood and haze look gray and are not. They pull the picture cold. Check `patches_disagree`.
8. **Neutralizing sunset, dawn, blue hour or stage light.** Correct the purple or green, keep the warmth or the blue.
9. **Going past neutral on `tint`.** A clear sky that turns teal is the first sign.
10. **Kelvin on JPEG or other raster files.** They have no Kelvin white balance; RawLab uses a relative shift there.

## Tone

11. **`highlights` pushed like in Lightroom.** RawLab's is strong: -50 takes 31 levels off near-white. Snow and white birds go gray. Stay within -40 unless the sky needs it.
12. **`shadows` without an anchor.** After +30 or more, the darkest parts turn milky. Add `blacks` -10 to -25.
13. **More `exposure` when only the foreground is dark.** The sky goes pale and the foreground is still dark. Use `shadows`.
14. **Waiting for `dehaze` to fix a flat photo.** Up to +25 it changes brightness by 1 to 4 levels. Use `blacks` and `contrast`; keep `dehaze` for real haze.
15. **`s_curve` and a custom curve together.** The custom curve wins and `s_curve` becomes 0.
16. **Heavy `clarity` along skylines or `clarity` below -25 on faces** *(general)*. Halos, and smeared eyes and hair.

## Color

17. **`vibrance` above +15 in a correction.** +30 already means a third more color. Water and grass turn neon first.
18. **`saturation` to fix paleness after brightening.** Pale usually means too bright or no blacks.
19. **Positive `variance` on skin.** It spreads the colors apart. Negative evens them out.
20. **Darkening `blue` a lot in HSL to get a richer sky** *(general)*. Jagged dark edges along trees and hair. Use a gradient mask.
21. **Taking yellow out of `blacks` in selective color** *(general)*. Shadows turn blue-purple.

## Files

22. **`highlights` sign.** UI, spec and `sync_photo_edit` use negative to recover; Edit JSON and `presets.json` use positive. Let the scripts convert.
23. **Overwriting hand-made edits.** Automatic results are a suggestion. If the user has edited a photo, leave it alone or save a snapshot first and say so.
