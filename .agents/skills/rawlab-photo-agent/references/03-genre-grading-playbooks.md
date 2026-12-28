# 03 · Scene Grading Playbooks (`v25` · 8 Playbooks)

> The slider values here were set with processing version 4. With a newer version, compare the strength tables of both versions first and adapt them.

> **Only for a requested style, after the correction in [SKILL.md](../SKILL.md) is done.** Exposure and white balance values below are style offsets on top of a corrected photo, not a replacement for correcting it. The slider ranges come from general grading practice; RawLab's strengths differ (see the measured table), so start at the low end and look.

Choose one primary playbook based on scene intent and baseline B→S→H diagnostics. Always adapt deltas to measured histogram values — never paste numbers blindly.

## Playbook 1: Portrait Clean Film (清透人像 · 胶片质感)
- **Base Look**: `PRO-Neg.Std` or `ASTIA` (strength `60–80%`), or native master recipe `luizclas_portrait` (scaled `55–75%`).
- **Bone (Tone)**: `exposure_ev` so cheek `B ≈ 62–72%`; `highlights -25..-45`, `shadows +15..+30`, `black_point -2..+2`, `white_point +4..+10`; gentle master curve (`apply_to_luminosity: true` when protecting lip/cheek chroma).
- **Skin & Color (`v25`)**:
  - `hsl`: `red` (`h:+4..+8, s:-8..-14, l:+2..+6`), `orange` (`h:-2..+2, s:-4..-10, l:+6..+12`), `yellow` (`h:-6..+4, s:-10..-18`), `green` (`h:-8..-18, s:-16..-28, l:-4`).
  - `point_color`: sample cheek, `variance -15..-30` (negative evens out, positive separates), `lum_shift +4..+8` to unify skin tone.
  - `color_grading`: `shadows` (`hue:205, sat:2..4, lum:0`), `highlights` (`hue:42, sat:2..4, lum:2`), `blending: 60`, `balance: +10`.
  - `sharpen_v2`: `luminance_v2: true, radius: 1.0, detail: 20, masking: 65..80` (masks smooth skin & sky!).
  - Optional soft highlight kiss: `bloom: {amount: 6..12, threshold: 76, radius: 42}` instead of heavy negative `clarity`.

## Playbook 2: Japanese Airy Daylight (日系青空 · 高调清透)
- **Base Look**: `hamada_daylight_v2` (native v5) or `takahiro_sakai_blue` (strength `65–85%`), or `REALA-ACE` / `PRO-Neg.Std`.
- **Bone (Tone)**: `exposure_ev +0.20..+0.55`; `contrast -6..-14`; `highlights -20..-38`; `shadows +22..+40`; `black_point +2..+6` (slight matte toe, keep `[0.0, 0.015]` gentle lift — never wash out midtones!); `white_point -4..0`.
- **Color (`v25`)**:
  - `calibration`: `green_hue +8..+16`, `green_saturation -6..-12`, `blue_hue -12..-22`, `blue_saturation -4..+4`.
  - `hsl`: `blue` (`h:-16..-24, s:-4..-10, l:+4..+10`), `aqua` (`s:+6..+12, l:+2..+6`), `yellow` (`h:+2..+8, s:-6..-12`).
  - `selective_color` (`relative`): `blues {cyan:-6, magenta:-10, yellow:-2, black:-4}`, `greens {cyan:+4, magenta:-4, yellow:+6, black:-6}`, `whites {yellow:+2..+4}`.
  - `curve`: subtle toe lift `[0.10, 0.12]`, soft highlight shoulder `[0.88, 0.865]`, `apply_to_luminosity: true`, slight blue channel toe lift for airy cyan shadow whisper.
  - `grain`: `{amount: 5..10, size: 32, roughness: 24, tone_curve: "negative_asymmetric", format_preset: "120"}`.

## Playbook 3: Landscape Golden Hour (风光透视 · 黄金时段)
- **Base Look**: `WDR` / `CLASSIC-CHROME` / `Velvia` (subtle `35–55%`) or `wilson_lee_golden` / `withluke_epic`.
- **Bone (Tone)**: `exposure_ev -0.15..+0.15`; `highlights -25..-45`; `shadows +20..+45`; 4-corner stretch (`black_point -6..-14`, `white_point +8..+18`); `dehaze +6..+16` (only if hazy).
- **Color (`v25`)**:
  - `calibration`: `red_hue +6..+14`, `blue_hue -10..-20`, `blue_saturation +8..+20` (cinematic gold-teal separation!).
  - `color_grading`: `shadows` (`hue:212..222, sat:5..10, lum:-4..0`), `midtones` (`hue:36..42, sat:2..5, lum:0`), `highlights` (`hue:40..48, sat:6..12, lum:2..4`), `blending: 55`, `balance: +10`.
  - `local_masks`: add `linear_gradient` on sky (`exposure_ev: -0.35..-0.7, highlights: -0.3, dehaze: 0.12`) + optional `luminance_range` (`low: 0.65, high: 1.0`) to keep golden glow clean without clipping.
  - `defringe`: enable `defringe_purple_amount: 2..5` on backlit tree canopies/ridgelines!

## Playbook 4: Vintage Analog Film (复古胶片 · 物理光学)
- **Base Look**: `RawLab_look_portra_400_sRGB_v1`, `RawLab_look_kodachrome_64_sRGB_v1`, `RawLab_look_ektar_100_sRGB_v1`, or `samalive_vintage`.
- **Bone (Tone)**: Moderate contrast (`+6..+16`), soft matte black toe (`[0.0, 0.025]`), rolled highlights (`[1.0, 0.96]`), `shadows +8..+20`, `highlights -25..-45`.
- **Color & Optics (`v25`)**:
  - `selective_color` (`relative`): warm `whites` (`yellow +4..+8`), subtle cyan-green `blacks` (`cyan +3..+6, black -2..+2`; **NEVER `-yellow` in `blacks`**!).
  - `grain`: `{amount: 14..28, size: 36..52, roughness: 40..55, tone_curve: "negative_asymmetric", format_preset: "135"}`.
  - `halation`: `{amount: 10..24, threshold: 72..82, radius: 32..48, hue: -10..+10}` on sunlit edges/chrome/neon.
  - `bloom`: `{amount: 8..16, threshold: 74..82, radius: 40..50}`.

## Playbook 5: Night Cinema & Neon (夜景霓虹 · 电影感)
- **Base Look**: `cinestill_800t`, `rkrkrk_cyberpunk`, `jungraphy_neon`, or `billy_dinh_cinema`.
- **Bone (Tone)**: Protect neon cores (`highlights -30..-45`), keep dark ambiance rich (`black_point -4..0`, `shadows +10..+30`, `contrast +10..+22`).
- **Color & Optics (`v25`)**:
  - `calibration`: `blue_hue -18..-32`, `blue_saturation +10..+24`, `green_hue +10..+25`.
  - `color_grading`: `shadows` (`hue:195..215, sat:10..18, lum:-4`), `highlights` (`hue:28..48` tungsten or `320..340` magenta neon, `sat:8..14`), `balance: -15`.
  - `halation`: `{amount: 18..36, threshold: 66..76, radius: 38..55, hue: -12..0}` (iconic CineStill red halation around streetlights!).
  - `denoise`: color noise only, `chroma_mode: 1`, `wavelet: {enabled: true, luma: 0, chroma: 30..50}`. Brightness grain stays unless the user asks for a smoother picture.

## Playbook 6: Minimalist Monochrome Zen (黑白禅意 · 银盐影调)
- **Base Look**: `fuji:ACROS`, `RawLab_look_trix_400_sRGB_v1`, `RawLab_look_tmax_400_sRGB_v1`, or `bw.enabled: true`.
- **Bone (Tone)**: Classic zone-system anchor (`blacks_0_10_pct: 12..25%`, `whites_90_100_pct: 2..8%`), `highlights -25..-45`, `shadows -15..+15`, `contrast +14..+28`, `curve.apply_to_luminosity: true`.
- **BW Mixer (`v25`)**:
  - Dramatic architecture/landscape sky: `blue -30..-55`, `aqua -20..-35`, `yellow +10..+25`, `orange +8..+20`.
  - Portrait monochrome: `red +12..+24`, `orange +18..+30`, `blue -10..-20` (clean glowing skin, separated backdrop).
- **Grain**: `{amount: 12..22, size: 35, roughness: 45, tone_curve: "negative_asymmetric", format_preset: "135"}`.

## Playbook 7: Song Dynasty / Wabi-Sabi / Morandi Aesthetics (宋韵 · 侘寂 · 莫兰迪)
> KB Vol 06: Munsell low-chroma harmony (Chroma `1–3`), calm matte tonal compression, 631 color budget (60% neutral muted ground, 30% secondary earth/celadon, 10% warm focal accent).
- **Bone (Tone)**: Soft contrast (`-8..-18`), `highlights -25..-40`, `shadows +15..+28`, gentle lifted toe (`[0.0, 0.025..0.045]`), pulled ceiling (`[1.0, 0.94..0.96]`), `exposure_ev -0.10..+0.15`.
- **Color (`v25`)**:
  - Global `saturation -18..-32`, `vibrance +4..+10` (keeps muted wood/jade/ink alive without going dead gray).
  - `selective_color` (`relative`):
    - Celadon / ink-green (`greens`): `cyan +8..+16, magenta -4, yellow -6, black +6..+14`
    - Aged paper / silk (`whites`, `neutrals`): `yellow +4..+10, black +2..+6`
    - Earthy wood/pottery (`reds`, `yellows`): `cyan +6..+12, black +4..+10`
  - `color_grading`: `shadows` (`hue:185..205, sat:3..6`), `midtones` (`hue:40..50, sat:3..5`), `highlights` (`hue:44..52, sat:4..6`), `blending: 70`, `balance: +15`.
  - `texture: -8..+6`, `clarity: -8..-2`, `grain: {amount: 8..14, size: 30, roughness: 30, format_preset: "120"}`.

## Playbook 8: Misty Forest · Spatial Depth 5-Stage Workflow (迷雾森林 · 空间透视五维 SOP 5)
> KB Vol 05 & 08: Near warm/sharp/high-contrast, far cool/soft/low-contrast (近暖远冷、近实远虚、近深远浅、近锐远柔、视觉减法).
1. **Stage 1 — Dehaze Restraint & Base Bone**: Recover canopy highlights (`highlights -30..-45`), lift dark trunks (`shadows +25..+45`), anchor deep foreground moss (`black_point -4..-10`). Keep global `dehaze <= +6` (preserve mist!).
2. **Stage 2 — Subdue Raw Digital Greens**: `hsl.green` (`h:-14..-28, s:-22..-40, l:-8..+2`), `hsl.yellow` (`h:-10..-18, s:-18..-30`), `calibration.green_hue +10..+20, green_saturation -12..-22`.
3. **Stage 3 — Warm-to-Cool Aerial Separation (`color_grading` v2)**: `shadows` cool moss-cyan (`hue:192..210, sat:5..10`), `highlights` misty warm cream/gold (`hue:42..50, sat:6..12`), `blending: 65`, `balance: +20`.
4. **Stage 4 — Luminance-Range Mist Layer (`local_masks`)**:
   - **Far Mist Layer**: `luminance_range` (`low: 0.55, high: 1.0, low_feather: 0.20, high_feather: 0.05`) → `dehaze: -0.18..-0.32`, `clarity: -0.15..-0.25`, `exposure_ev: +0.15..+0.35`, `temperature: -8..-18` (cool soft ethereal glow!).
   - **Foreground Depth Layer**: `linear_gradient` from bottom edge → `contrast: +0.12`, `texture: +0.15`, `exposure_ev: -0.25..-0.45`, `temperature: +6..+12`.
5. **Stage 5 — Soft Light Bloom & Edge Polish**: `bloom: {amount: 10..20, threshold: 68..76, radius: 48..62}`; `sharpen_v2: {luminance_v2: true, radius: 1.1, detail: 22, masking: 70}` (no crisp noise inside mist!).
