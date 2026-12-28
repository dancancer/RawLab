# 05 · Traps

Names in *italics* are rows in the strength table of your processing version.

Seen on real RawLab output, or carried over from general practice where marked *(general)*.

## Judging

1. **Trusting the camera's brightness.** Snow, water, birds and big skies can be one or two stops too dark in camera, dark scenes too bright. Matching the camera JPEG only reproduces the error.
2. **Trusting the average color.** A frame full of one color (sky, leaves, wood) has no gray average, so gray-world correction finds nothing or adds the opposite color.
3. **Chasing a target histogram.** Fog, snow, night and silhouettes have no "balanced" histogram.
4. **Judging a frame alone when it has neighbors.** Ten good-looking frames of one place with ten different blues is a failed batch.
5. **Judging from memory after strong colors** *(general)*. Eyes adapt. Use the side-by-side sheet.
6. **Finishing blind.** Never write, sync or export a recipe whose result you have not looked at.

## White balance

7. **Carrying a correction from one camera to another.** A tint shift that is right for one body turns a second one green. Measure per camera (`bias`), and never write a number from an earlier job into a new one.
8. **Boxing something that is not neutral.** Gravel, limestone, dry grass, wood and haze look gray and are not. They pull the picture cold. Check `patches_disagree`.
9. **Treating dawn and dusk like daytime.** Neutral white, lifted shadows and soft contrast make them gray. The camera's auto white balance often did half of that damage already. Move `temp` from its value toward daylight until warm and cool both show, and add contrast. Going all the way can paint the whole frame one color.
10. **Going past neutral on `tint`.** A clear sky that turns teal is the first sign.
11. **Kelvin on JPEG or other raster files.** They have no Kelvin white balance; RawLab uses a relative shift there.

## Tone

12. **`highlights` pushed too far.** Snow and white cloth go gray. Stay below the strong *highlight recovery* unless a sky needs it.
13. **`shadows` without an anchor.** After a strong *shadow lift* the darkest parts turn milky. Add a *black anchor*.
14. **Stopping at "brighter than the camera".** On sunny frames the camera can be 2 stops off. Check that the result looks sunny, not that it improved.
15. **More `exposure` when only the foreground is dark.** The sky goes pale and the foreground is still dark. Use `shadows`.
16. **`dehaze` too timid or too strong.** Small values do nothing visible, very large ones turn bright parts dirty. Hazy views need the whole *haze removal* range. A flat photo without haze needs `contrast` and `blacks` instead.
17. **`s_curve` and a custom curve together.** The custom curve wins and `s_curve` becomes 0.
18. **Heavy `clarity` along skylines or `clarity` below -25 on faces** *(general)*. Halos, and smeared eyes and hair.

## Color

19. **`vibrance` above the strong *color lift* in a correction.** Water and grass turn neon first.
20. **`saturation` to fix paleness after brightening.** Pale usually means too bright or no blacks.
21. **Positive `variance` on skin.** It spreads the colors apart. Negative evens them out.
22. **Darkening `blue` a lot in HSL to get a richer sky** *(general)*. Jagged dark edges along trees and hair. Use a gradient mask.
23. **Taking yellow out of `blacks` in selective color** *(general)*. Shadows turn blue-purple.

## Files

24. **`highlights` sign.** UI, spec and `sync_photo_edit` use negative to recover; Edit JSON and `presets.json` use positive. Let the scripts convert.
25. **Overwriting hand-made edits.** Automatic results are a suggestion. If the user has edited a photo, leave it alone or save a snapshot first and say so.
