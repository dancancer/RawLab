# 02 · Seeing First, Measuring Second

Read this when a photo is hard to judge, or when it contains people. The main loop is in [SKILL.md](../SKILL.md).

## 1. Why numbers alone fail

A histogram describes pixels, not a place. These pairs measure almost the same and need opposite treatment:

| Measured | Can be | Or can be | Tell them apart by |
| :--- | :--- | :--- | :--- |
| dark median, no bright tones | noon scene shot too dark | dusk | shadow edges, sun on surfaces, `scene_ev100` |
| average is blue | blue sky and water, correct | cold cast | something white in the same light |
| average is orange | sunset, wood, desert, correct | tungsten cast | white clothes, paper, road markings |
| no true black | fog, haze, airy style | faded, flat file | nearest dark object: is it gray? |
| large white area | snow, clouds, paper, correct | overexposed | texture inside the white |

So name the place and the light first. Then use numbers to confirm, and to notice small things eyes miss: a slight tint, one clipped channel, a neighbor frame a third of a stop off.

Your own eyes adapt too. After looking at a strongly colored version, a neutral one looks wrong in the opposite direction. Compare side by side on the sheets, whose border is neutral gray, never from memory.

## 2. Reading a scene

- **Direction and hardness of light.** Crisp shadow edges mean sun: contrast is allowed. Soft or no shadows mean overcast or shade: keep it soft; forcing contrast draws halos along hills and roofs.
- **Air.** Distance is lighter, bluer, softer and less saturated than the foreground. Keep that order. `dehaze` and saturation that make far hills as dark and rich as near trees flatten the picture. Clear a milky view with *haze removal* plus `contrast`, and stop while the far part is still lighter than the near part.
- **Warm near, cool far.** In sun, lit surfaces are slightly warm and shadows slightly blue. That is real. Do not neutralize shadows on snow to gray.
- **Where the eye should land.** The subject needs the best separation, by brightness before color. If the correction made the background louder than the subject, step back.

## 3. Brightness problems, in the order to try

Names in *italics* are rows in the strength table of your processing version (`strengths` in the answer of `start`).

1. Everything too dark or too bright: `exposure`.
2. Sky or white subject loses texture after that: *highlight recovery*. If the texture is gone at every setting, it was never recorded; leave it white rather than gray.
3. Foreground or faces still dark: *shadow lift*. Hair and tree trunks turning gray and stringy means too far.
4. Looks washed out now: *black anchor*. Lifting shadows nearly always needs a little of this.
5. Nothing shines: *sparkle*.
6. Still flat: *contrast*.

In a photo whose sky is already near white, pull `highlights` in the same step as you raise `exposure`, not afterwards by eye.

Brightening makes color look paler, darkening makes it look richer. Add a light *color lift* after a large exposure lift only if it really looks pale; never answer paleness with `saturation`.

## 4. White balance details

- `temp` moves blue to yellow, `tint` moves green to magenta (positive is magenta). Higher `temp` makes the picture warmer.
- Common causes: some cameras or profiles show the same `tint` error in every frame (measure it with `bias`, never assume it); open shade is blue; forest light is green; LED lamps are green or magenta; window plus lamp is two colors at once.
- A cast in dark areas only is not a white balance problem. Fix the main light and leave the rest, or use the *mild shadow wheel*.
- Kelvin values describe the setting, not the result. Two cameras at 5300 K differ. Trust the white object.

## 5. People

Judge skin before the background. Sample evenly lit cheek or forehead with `rawlab_agent.py diagnose --sample x,y,skin`; avoid shine, blush, make-up and deep shadow.

| HSB of lit skin | Usual range | Outside it |
| :--- | :--- | :--- |
| Hue | 14 to 34 degrees | lower: too pink or red; higher: yellow or olive |
| Saturation | 15 to 48 % | higher: sunburned, plastic; lower: gray |
| Brightness | 55 to 90 % for light skin, less for darker skin | much lower: face underexposed |

These are checks, not targets. Skin tones differ; match the person and the light, not a table. Never lighten or whiten someone's skin as part of a correction. From lit side to shadow side, hue stays put, saturation rises and brightness falls; keep that gradient, it is what makes a face round.

For uneven or blotchy skin colors use `point_color` on the cheek with **negative** `variance` (pulls neighbors toward the sampled color), and only when retouching was asked for.
