# 04 · Built-In Looks & Master Recipes Catalog (`55` Total)

> The slider values here were set with processing version 4. With a newer version, compare the strength tables of both versions first and adapt them.

Synced directly from RawLab's `tools/mcp/src/rawlab_mcp/catalog_data.json` (`catalog_version: 2`).

> **Important Update (`settingsVersion: 5`)**: All 14 **Master Recipes** are now pure **native v25 parameter presets** (`lutFileName: null`; legacy `.cube` filenames kept only for backward reference). When compiled via `rawlab_agent.py`, their full `calibration`, `grading` (v2), `curve` (`apply_to_luminosity`), `selectiveColor`, `grain`, and `filmOptics` fields are expanded automatically!
>
> **Note**: The 5 legacy `RawLab_camera_*` LUTs (`contax_nd`, `lumix_s1r`, `pentax_k5`, `ricoh_gr2_*`) were removed from RawLab and must no longer be referenced.

## 1. Master Recipes (14 Native v5 Parameter Recipes)

| ID | Name | Subtitle | Base Deltas (`EV / Con / Hi / Sh / Sat`) | Legacy LUT Ref |
| :--- | :--- | :--- | :--- | :--- |
| `hamada_daylight_v2` | 滨田英明 | 日系青空 · 高调日光 | `+0.18 / -8 / -38 / +26 / -8` | `hamada_daylight_pro_v2.cube` |
| `takashi_yasui_zen` | 保井崇志 | 极简禅意 · 日系街拍 | `-0.06 / +14 / -26 / -14 / -14` | `takashi_yasui_zen.cube` |
| `takahiro_sakai_blue` | 酒井贵弘 | 空气清透 · 少女淡蓝 | `+0.24 / -10 / -28 / +24 / -10` | `takahiro_sakai_blue.cube` |
| `withluke_epic` | withluke | 史诗自然 · 雾气冷青 | `+0.02 / +8 / -38 / +16 / -12` | `withluke_epic.cube` |
| `daniel_casson_autumn` | Daniel Casson | 乡村秋日 · 古典油画 | `+0.02 / +12 / -32 / +12 / -6` | `daniel_casson_autumn.cube` |
| `billy_dinh_cinema` | Billy Dinh | 纽约电影 · 戏剧光影 | `-0.08 / +18 / -32 / -12 / -10` | `billy_dinh_cinema.cube` |
| `rkrkrk_cyberpunk` | rkrkrk | 赛博朋克 · 极致反差 | `+0.02 / +22 / -42 / +14 / -4` | `rkrkrk_cyberpunk.cube` |
| `samalive_vintage` | Samalive | 油润复古 · 城市胶片 | `+0.04 / +10 / -26 / +6 / -2` | `samalive_vintage.cube` |
| `iwona_fairy_tale` | Iwona | 童话油画 · 梦幻微光 | `-0.02 / -8 / -24 / +10 / -6` | `iwona_fairy_tale.cube` |
| `cinestill_800t` | CineStill 800T | 钨丝电影 · 红灯冷青 | `+0.02 / +12 / -36 / +14 / +2` | `cinestill_800t.cube` |
| `wilson_lee_golden` | Wilson Lee | 暖调日系 · 漫射金光 | `+0.16 / -6 / -28 / +18 / -4` | `wilson_lee_golden.cube` |
| `luizclas_portrait` | Luiz Clas | 暖金光影 · 质感人像 | `+0.04 / +10 / -30 / +12 / -2` | `luizclas_portrait.cube` |
| `ivan_ivanchenko_twilight` | Ivan Ivanchenko | 暮色黄昏 · 相邻色过渡 | `+0.08 / -14 / -36 / +18 / -6` | `ivan_ivanchenko_twilight.cube` |
| `jungraphy_neon` | Jungraphy | 霓虹都市 · 冷青粉紫 | `+0.02 / +18 / -38 / +12 / +2` | `jungraphy_neon.cube` |

## 2. Fujifilm F-Log2 Film Simulation LUTs (16)

- **65-grid (`fuji:*`, 12)**:
  - `fuji:PROVIA` (`FLog2_to_PROVIA_65grid_V.1.00.cube`) — faithful balanced baseline
  - `fuji:ASTIA` (`FLog2_to_ASTIA_65grid_V.1.00.cube`) — soft skin, flattering portrait
  - `fuji:Velvia` (`FLog2_to_Velvia_65grid_V.1.00.cube`) — rich landscape saturation (use 35–55%)
  - `fuji:CLASSIC-CHROME` (`FLog2_to_CLASSIC-CHROME_65grid_V.1.00.cube`) — documentary muted sky/greens
  - `fuji:CLASSIC-Neg.` (`FLog2_to_CLASSIC-Neg._65grid_V.1.00.cube`) — punchy nostalgic street film
  - `fuji:REALA-ACE` (`FLog2_to_REALA-ACE_65grid_V.1.00.cube`) — crisp modern true-to-life film
  - `fuji:PRO-Neg.Std` (`FLog2_to_PRO-Neg.Std_65grid_V.1.00.cube`) — studio portrait low-contrast skin
  - `fuji:ETERNA` (`FLog2_to_ETERNA_65grid_V.1.00.cube`) — cinematic flat low-sat movie grade
  - `fuji:ETERNA-BB` (`FLog2_to_ETERNA-BB_65grid_V.1.00.cube`) — silver bleach-bypass high-contrast mood
  - `fuji:ACROS` (`FLog2_to_ACROS_65grid_V.1.00.cube`) — fine-grain monochrome film
  - `fuji:WDR` (`FLog2_to_WDR_65grid_V.1.00.cube`) — wide dynamic range landscape base
  - `fuji:FLog2-709` (`FLog2_to_FLog2-709_65grid_V.1.00.cube`) — neutral Rec.709 technical transform
- **33-grid X100VI (`fuji33:*`, 4)**:
  - `fuji33:ETERNA`, `fuji33:ETERNA-BB`, `fuji33:FLog2`, `fuji33:WDR`

## 3. Bundled Film & Creative LUTs (24)

- **Cinema Print**: `RawLab_look_2383_sRGB_v1` (Kodak 2383 RGB), `RawLab_look_2393_sRGB_v1` (Kodak 2393 RGB)
- **Color Negative**: `EKTAR_100_Phuket_v2_Strong_FLog2_FGamut_65` (EKTAR 100 RawLab edition), `RawLab_look_ektar_100_sRGB_v1`, `RawLab_look_portra_160_sRGB_v1`, `RawLab_look_portra_400_sRGB_v1`, `RawLab_look_portra_800_sRGB_v1`, `RawLab_look_elite_color_200_sRGB_v1`, `RawLab_look_elite_color_400_sRGB_v1`
- **Slide / Reversal**: `RawLab_look_e100_gx_sRGB_v1`, `RawLab_look_ektachrome_100_vs_sRGB_v1`, `RawLab_look_elite_100_xpro_sRGB_v1`, `RawLab_look_elite_chrome_200_sRGB_v1`, `RawLab_look_elite_chrome_400_sRGB_v1`, `RawLab_look_elite_extracolor_100_sRGB_v1`, `RawLab_look_kodachrome_25_sRGB_v1`, `RawLab_look_kodachrome_64_sRGB_v1`, `RawLab_look_kodachrome_200_sRGB_v1`
- **Black & White / Infrared**: `RawLab_look_bw_400_cn_sRGB_v1`, `RawLab_look_hie_sRGB_v1` (HIE Infrared), `RawLab_look_tmax_100_sRGB_v1`, `RawLab_look_tmax_400_sRGB_v1`, `RawLab_look_tmax_3200_sRGB_v1`, `RawLab_look_trix_400_sRGB_v1`

## 4. HDR Looks (1)

- `hdr:HDR Silver` (`HDR Silver.cube`, paired with `HDR Silver Master.json`, for HDR rendition pipelines).
