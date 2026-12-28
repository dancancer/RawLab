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
8. **Treating dawn and dusk like daytime.** Neutral white, lifted shadows and soft contrast make them gray. The camera's auto white balance often did half of that damage already (6000 to 7500 K); go back to about 5400 K and add contrast.
9. **Going past neutral on `tint`.** A clear sky that turns teal is the first sign.
10. **Kelvin on JPEG or other raster files.** They have no Kelvin white balance; RawLab uses a relative shift there.

## Tone

11. **`highlights` pushed like in Lightroom.** RawLab's is strong: -50 takes 31 levels off near-white. Snow and white birds go gray. Stay within -40 unless the sky needs it.
12. **`shadows` without an anchor.** After +30 or more, the darkest parts turn milky. Add `blacks` -10 to -25.
13. **Stopping at "brighter than the camera".** On sunny frames the camera can be 2 stops off. Check that the result looks sunny, not that it improved.
14. **More `exposure` when only the foreground is dark.** The sky goes pale and the foreground is still dark. Use `shadows`.
15. **`dehaze` too timid or too strong.** +10 does nothing visible; hazy views need 30 to 50. +80 turns bright parts dirty. A flat photo without haze needs `contrast` and `blacks` instead.
16. **`s_curve` and a custom curve together.** The custom curve wins and `s_curve` becomes 0.
17. **Heavy `clarity` along skylines or `clarity` below -25 on faces** *(general)*. Halos, and smeared eyes and hair.

## Color

18. **`vibrance` above +15 in a correction.** +30 already means a third more color. Water and grass turn neon first.
19. **`saturation` to fix paleness after brightening.** Pale usually means too bright or no blacks.
20. **Positive `variance` on skin.** It spreads the colors apart. Negative evens them out.
21. **Darkening `blue` a lot in HSL to get a richer sky** *(general)*. Jagged dark edges along trees and hair. Use a gradient mask.
22. **Taking yellow out of `blacks` in selective color** *(general)*. Shadows turn blue-purple.

## Files

23. **`highlights` sign.** UI, spec and `sync_photo_edit` use negative to recover; Edit JSON and `presets.json` use positive. Let the scripts convert.
24. **Overwriting hand-made edits.** Automatic results are a suggestion. If the user has edited a photo, leave it alone or save a snapshot first and say so.
