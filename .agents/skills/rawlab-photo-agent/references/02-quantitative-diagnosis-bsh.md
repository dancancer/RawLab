# 02 · Quantitative Diagnosis (`B -> S -> H`) & Color Science Rules

Distilled from KB Volumes `01`–`04` & `07`. Measure with `sony2fuji --analyze` (or IPC `get_scopes`) before moving any slider.

## 1. Fundamental Color Physics (KB Vol 01)

- **Additive RGB ↔ Subtractive CMY**:
  - `Red + Green = Yellow`, `Green + Blue = Cyan`, `Blue + Red = Magenta`.
  - Complementary opposites neutralize toward gray (causes "muddy" color if mixed carelessly): `R↔C`, `G↔M`, `B↔Y`.
  - Neutral gray occurs when `R = G = B`; perceived luminance is strongly **green-channel dominant**, with red secondary and blue minor (`Y ≈ 0.2126R + 0.7152G + 0.0722B` in Rec.709 / sRGB linear).
- **HSB vs HSL (Why Brightening Desaturates)**:
  - `B = max(R, G, B)`, `S_hsb = (max - min) / max`. Raising brightness `B` directly lowers perceptual saturation unless midtone contrast or subtle vibrance compensates.
  - **Weber-Fechner Grayness Paradox (`< 30%` luminance)**: Dark areas naturally lose perceived chroma contrast; lifting shadows blindly without anchor black makes images look "milky/gray". Maintain a true dark anchor (`black_point` slightly negative or curve toe `0..0.08`) whenever lifting shadows!
- **Perceptual Color Spaces & Gamut Discipline**:
  - Work wide (`ProPhoto RGB` / linear working space inside `lutools`), inspect/deliver `sRGB` (web) or `Display P3` (modern Apple/HDR displays).
  - Beware **complementary afterimage fatigue** (补色残像): staring at strongly cyan-tinted frames makes neutral skin appear overly warm/magenta. Reset eyes via neutral gray or A/B toggle before final WB approval.

## 2. Histogram Reverse Diagnosis (KB Vol 02)

- **Dark-Red Histogram Tail = Cyan-Blue Shadows**: If the Red channel ends earlier on the left while Green/Blue extend into `0..15`, shadows lack red → perceived **cyan/blue cast**. Fix with slight warm shadow wheel (`hue ~35..45`, low sat) or `calibration.shadow_tint` / WB before pushing global warmth.
- **Right-Edge Blue Clip = Yellowish Clouds / Cyan-Clipped Sky**: Recover highlights **first** (`highlights -25..-60`), check per-channel clipping, then tune `blue` HSL luminance/saturation.
- **Midtone Clump ("Gray Haze")**: Histogram piled strictly in `25%..75%` with empty toes (`<5%`) and empty shoulders (`>95%`):
  - **4-Corner Stretch first**: adjust `black_point` (negative until blacks anchor `1..3%` in `0..10%`) and `white_point` (positive until whites reach `90..100%` without clipping >`0.5%`).
  - Only add mild **`dehaze`** (`+5..+18`) if atmospheric scatter remains — prefer 4-corner stretch + parametric darks/lights over heavy `dehaze` (which explodes saturation & crushes shadows).
- **Visual Fuse Rescue (视觉熔断 · Lightness-First)**: When extreme under/overexposure causes mud or glare, do NOT push saturation/clarity to "make it pop". First restore readable separation: **Exposure → Highlights/Shadows → Black/White Points → Tone Curve (`apply_to_luminosity: true`)**.

## 3. Target B→S→H Diagnostic Windows

| Metric | Balanced Daylight | High-Key Japanese Airy | Moody / Film | Action When Out of Range |
| :--- | :---: | :---: | :---: | :--- |
| `blacks_0_10_pct` | `3–12%` | `0.5–5%` | `10–28%` | `<1%` = washed/hazy → `black_point -4..-15`; `>25%` unintentional → `shadows +15..+35` |
| `whites_90_100_pct` | `2–10%` | `8–24%` | `0.5–5%` | `clip_white_pct > 1.5%` → `highlights -30..-65` before EV drop |
| `midtones_25_75_pct` | `45–70%` | `35–60%` | `35–60%` | `>80%` = flat hump → 4-corner stretch + gentle S-curve |
| `oversat_pct` | `< 1.0%` | `< 0.5%` | `< 1.5%` | Pull `saturation` or offending HSL/Point Color band |

## 4. Skin Anchor & Portrait HSB Windows (KB Vol 07 & IPC Contract)

Sample cheek/forehead midtone (avoid specular glare, blush, or deep shadow):

- **RawLab IPC `skin_anchor` Guardrail Window**:
  - **Hue `H`**: **`16° – 38°`** (healthy peach-amber; `< 16°` = too magenta/ruddy, `> 38°` = jaundiced/olive-yellow).
  - **Saturation `S`**: **`18% – 48%`** (`> 50%` = sunburned/plastic; `< 15%` = corpse-gray).
  - **Brightness `B`**: **`42% – 78%`** (clean exposed skin without blowing cheekbones).
- **East Asian Healthy Natural Skin**: `H ≈ 20°–30°`, `S ≈ 22%–36%`, `B ≈ 58%–72%` (prefer luminous clarity with gentle peach warmth rather than orange tan).
- **Cold-White Airy Skin (冷白皮)**: `H ≈ 18°–26°`, `S ≈ 14%–26%`, `B ≈ 68%–80%` — reduce `orange` sat slightly (`-4..-12`), lift `orange` luminance (`+6..+14`), shift `red` hue slightly `+3..+8`, add subtle cool shadow bias (`205°–220°`, sat `2–5`) and protect highlights with **`low_sat_protect`**. Never globally drag WB below `4800K` (makes lips/scenery cyan).
- **Skin Unevenness Fix**: Use `point_color` sampled on the cheek with **`variance: +15..+35`**, small `range: 35..50`, and light `hue_shift`/`luminance_shift` — preserves skin texture while unifying blotches!

## 5. Iterative Convergence Protocol

- Start with **<= 4–6 targeted levers** on pass 1 (Exposure, Highlights/Shadows, Black/White, WB, base Curve/Look).
- Re-analyze scopes (`diagnose` or `get_scopes`). Stop when:
  - Clipping (`black`/`white`) is within scene budget,
  - `cast_hint` matches intended mood (`balanced` for clean daylight, intentional bias only for golden/night/cinema),
  - All `skin_anchor` samples land cleanly inside target HSB windows,
  - Delta changes on pass N+1 would be `< 0.05 EV` / `< 3` slider units.
