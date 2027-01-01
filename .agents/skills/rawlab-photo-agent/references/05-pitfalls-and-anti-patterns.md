# 05 · Top 20 KB Pitfalls & Anti-Patterns

Audit every candidate `v25` recipe against these 20 hard-won traps from KB Vol `01`–`08`.

1. **Ignoring `highlights` Sign Inversion**: RawLab UI & `sync_photo_edit` use `-30` to darken/recover highlights; Edit JSON & `presets.json` use `+0.30`. Never hand-flip blindly — compile via `rawlab_agent.py`.
2. **Grading Before Tone ("Skin Before Bone")**: Pushing saturation, HSL, or Split Toning on an underexposed or midtone-clumped photo produces muddy oiliness. Always lock Exposure, Black/White points, Highlights/Shadows, and Curve first.
3. **Selective Color `blacks` With `-yellow` (忌黑色减黄)**: Subtracting yellow from `blacks` floods deep shadows with dirty blue-purple ink. Use cool `shadows` grading wheel (low sat `2–6`) or subtle `+cyan` in `blacks` instead.
4. **Selective Color `+100% black` vs `+30%` Drift**: Extreme `black` shifts in `absolute` mode crush tonal gradations and clip textures immediately. Prefer `method: "relative"` and keep shifts inside `[-25, +25]`.
5. **Relative `whites` Oil-Shine (相对白色加色泛油)**: Aggressive CMY changes in `whites` (`relative`) leave greasy tint bands around skin specular highlights and clouds. Keep `whites` tweaks subtle (`<= ±6`).
6. **Non-Proportional Two-Primary Desaturation**: Desaturating only `red` in mixed skin/brick leaves sickly green-cyan residue; desaturating both `orange` and `yellow` without checking `skin_anchor` kills warmth. Adjust primaries proportionally.
7. **Blue-Sky HSL Trap**: Slamming `hsl.blue` luminance to `-60` creates jagged dark halos along trees, mountains, and hair! Use `blue_hue -10..-20`, mild `lum -8..-18`, or a feathered `linear_gradient` / `color_range` mask with `defringe`.
8. **Overcast Halo Ban (阴天拉清晰度起白边)**: Heavy `clarity > +25` or `dehaze > +25` on foggy/overcast skies creates ugly dark-light halos around edges. Use 4-corner stretch + `texture` or subtle `luminance_range` local contrast instead.
9. **Heavy Negative Clarity for "Dreamy" Skin**: Negative `clarity < -25` smears eyes, hair, and eyelashes into blurry mush. Use subtle **`bloom`** (`amount 8..16, threshold 75`) + `clarity -4..-10` max!
10. **Unprotected RGB Tone Curve Oversaturation**: Steep RGB S-curves boost saturation automatically and turn East Asian skin radioactive orange. Turn on **`curve.apply_to_luminosity: true`** when building high-contrast curves!
11. **Negative Shadow Grading Luminance Crushing Detail**: Setting `color_grading.shadows.luminance < -15` hides shadow noise at the cost of crushed mud. Anchor toe cleanly first and limit grading wheel luminance tweaks to `[-8, +8]`.
12. **Fighting Brightening Desaturation**: Lifting exposure `+0.6 EV` makes images look pale. Don't crank global `saturation +40` — use **`vibrance +8..+16`**, modest contrast, or Calibration `blue_saturation`.
13. **Complementary Afterimage Blindness (补色残像)**: Never trust subjective eye judgment right after extreme cyan/magenta shifts. Re-read `cast_hint`, neutral gray patch RGB equality, and `skin_anchor` HSB numbers!
14. **Mixing `s_curve` and Custom Curve**: Active `curve.mode == "custom"` forces `s_curve = 0`. Put all tonal bending directly into the custom curve points or `parametric` sliders.
15. **Sharpness Amplification on Smooth Skin / Mist**: Setting `sharpening > 50` with `masking = 0` grinds pores and sky noise into sandpaper. Always set **`sharpen_v2: {luminance_v2: true, masking: 60..85}`** for portraits, skies, and misty scenes!
16. **Ignoring Weber-Fechner Grayness (`< 30%`)**: Lifting shadows `+60` with `black_point +20` destroys depth and looks washed-out. Leave a deliberate dark toe anchor (`blacks_0_10_pct >= 1..3%` even for airy Japanese frames!).
17. **Confusing Raster vs RAW WB Semantics**: Raster inputs (`JPEG/PNG/TIFF`) have no Kelvin WB (`white_balance.mode = "none"` or relative shift). Do not expect `temperature_kelvin` to apply to raster files.
18. **Chroma Clipping From Extreme `dehaze` in Fog/Mist**: `dehaze > +20` wipes out atmospheric depth and turns blue shadows toxic cyan. In misty scenes, cap global `dehaze <= +6` and place negative dehaze inside a far-field `luminance_range` mask.
19. **Ignoring Unmanaged Master Recipe LUT References**: Do NOT pass deleted legacy LUT names (`RawLab_camera_contax_nd_*`, `ricoh_gr2_*`, etc.) or assume `master_recipes` still require `.cube` files. All 13 selectable master recipes are pure native v6 parameter presets (and `cinestill_800t` is retired).
20. **Single-Shot Blind Persistence**: Never call `sync-edit` or `export` without verifying rendered **after** pixels (`diagnose` / `render --diagnose`) against **before** metrics and confirming `warnings` is clean.
