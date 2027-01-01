using System.IO;
using System.Text;

namespace RawLab.Windows.Agent;

public static class DarkroomSkillProfile
{
    public const string Auto = "auto";
    public const string PortraitSkin = "portrait_skin";
    public const string LandscapeDepth = "landscape_depth";
    public const string JapaneseAiry = "japanese_airy";
    public const string AnalogFilm = "analog_film";
    public const string NightCinema = "night_cinema";
    public const string MonochromeZen = "monochrome_zen";

    public static readonly IReadOnlyList<string> All =
    [
        Auto,
        PortraitSkin,
        LandscapeDepth,
        JapaneseAiry,
        AnalogFilm,
        NightCinema,
        MonochromeZen
    ];

    public static string Normalize(string? value)
    {
        var norm = (value ?? Auto).Trim().ToLowerInvariant();
        return All.Contains(norm, StringComparer.Ordinal) ? norm : Auto;
    }

    public static string GetLocalizedTitle(string? profile) => Normalize(profile) switch
    {
        PortraitSkin => Loc.Text("清透人像"),
        LandscapeDepth => Loc.Text("风光透视"),
        JapaneseAiry => Loc.Text("日系青空"),
        AnalogFilm => Loc.Text("复古胶片"),
        NightCinema => Loc.Text("夜景霓虹"),
        MonochromeZen => Loc.Text("黑白禅意"),
        _ => Loc.Text("自动匹配")
    };
}

public static class DarkroomSkillGuide
{
    public const int MaxCustomSkillChars = 12000;

    private const string CoreRules =
        "CORE B->S->H DARKROOM RULES (v25):\n" +
        "1. Tone is bone, color is skin: lock exposure, black/white points, highlights/shadows, and curve BEFORE saturation, HSL, calibration, selective_color, or color_grading.\n" +
        "2. Brightening lowers perceptual saturation; compensate with gentle vibrance (+4..+14) or contrast instead of excessive global saturation.\n" +
        "3. Perceived luminance is green-channel dominant (red secondary, blue minor). A dark red histogram tail reads as cyan-blue shadows.\n" +
        "4. Visual Fuse rescue: for extreme under/overexposure, restore luminance separation first using exposure, highlights, shadows, black/white points, and light.curve.apply_to_luminosity=true.\n" +
        "5. Weber-Fechner grayness paradox: lifting shadows blindly without a true dark toe anchor creates haze. For flat midtone-clumped histograms, apply a 4-corner stretch (tone.black_point / tone.white_point) before gentle dehaze.\n" +
        "6. Skin anchor window (when skin is present): target H 16-38 deg, S 18-48%, B 42-78% (East Asian natural: H 20-30, S 22-36, B 58-72; Cold-White airy: H 18-26, S 14-26, B 68-80). Prefer color.point_color variance (+15..+35) over blurring.\n" +
        "7. Hard anti-patterns: NEVER subtract yellow from color.selective_color blacks (turns deep shadows blue-purple); keep whites tweaks gentle (<=+-6, relative method); avoid heavy negative clarity (< -20) for softness (use subtle effects.bloom instead); protect smooth skin/sky with detail.sharpening.luminance_v2=true and masking 60-85; avoid slamming blue HSL luminance to prevent edge halos; keep color.grading.shadows.luminance within -8..+8; keep custom curves mutually exclusive with light.s_curve.\n" +
        "8. Use UI units strictly (negative light.highlights RECOVER highlights; positive light.shadows LIFT shadows). In mode=\"diff\", every number is a signed DELTA added to current_ui_params: for color.white_balance.temperature_kelvin pass either a signed delta in -1800..+1800 (gentle -350..+350 for intentional twilight/sunset mood; decisive shift plus color.white_balance.tint -25..+35 for severe unwanted casts) OR an exact target Kelvin >= 2000 (e.g. 3500 or 8800) — note the protocol field always stays in Kelvin (6500 neutral) even though non-RAW SDR v5 UI displays -100..+100 via u=(1e6/6500-1e6/K)/1.3 — and omit non-zero-default thresholds (effects.halation.threshold default 75, effects.bloom.threshold default 70) unless shifting by a small delta (-5..+5). On step >= 2 in mode=\"diff\", inspect current_ui_params first and omit (or pass 0) levers already adjusted on earlier steps so you never double-apply deltas. Prefer 3-6 targeted levers per pass and stop when converged.\n" +
        "9. Composition & Geometry rescue: when the preview image shows a visibly crooked horizon, leaning architectural verticals, or distracting edge obstructions/clutter (or when the user asks to fix composition), apply geometry.straighten_degrees (-45..+45 deg: POSITIVE +deg rotates CLOCKWISE, lowering the right side to level a horizon sloping UP toward the right; NEGATIVE -deg rotates COUNTER-CLOCKWISE, raising the right side to level a horizon sloping DOWN toward the right), geometry.perspective.vertical (-100..+100: NEGATIVE -10..-45 widens upward-converging building tops; POSITIVE +10..+45 widens downward-converging bottoms), geometry.perspective.horizontal (-100..+100), and/or geometry.crop.{x,y,width,height} (UI % 0..100, top-left origin, x+width<=100, y+height<=100; in mode=\"diff\" width/height start at 100 so pass negative deltas like -28 or use mode=\"absolute\"). When making major >5 deg rotation or >15% crop, set done=false so you can inspect the next preview step and verify level alignment and clean subject framing.";

    private static readonly IReadOnlyDictionary<string, string> Playbooks = new Dictionary<string, string>(StringComparer.Ordinal)
    {
        [DarkroomSkillProfile.PortraitSkin] =
            "SCENE PROFILE [portrait_skin]: Clean film portrait.\n" +
            "- Exposure for cheek B 62-72%, light.highlights -25..-45, light.shadows +15..+30, light.curve.apply_to_luminosity=true.\n" +
            "- HSL: red h:+4..+8 s:-8..-14 l:+2..+6; orange h:-2..+2 s:-4..-10 l:+6..+12; mute yellow/green slightly.\n" +
            "- Optional color.point_color on skin anchor (variance +15..+30); cool shadows (205 deg, sat 2-4), warm highlights (42 deg, sat 2-4).\n" +
            "- Use effects.bloom.amount +6..+12 (default threshold 70 is already ideal; omit threshold in diff mode or shift -4..+6) and detail.sharpening.luminance_v2=true with masking 65-80.",
        [DarkroomSkillProfile.LandscapeDepth] =
            "SCENE PROFILE [landscape_depth]: Atmospheric landscape & spatial depth.\n" +
            "- Protect sky/canopy highlights (-40..-70), lift shadows (+20..+45), 4-corner stretch (tone.black_point -6..-14, tone.white_point +8..+18).\n" +
            "- Keep global effects.dehaze restrained on mist (<= +6 foggy forest; +6..+16 clear golden hour).\n" +
            "- Calibration gold-teal separation: red_hue +6..+14, blue_hue -10..-20, blue_saturation +8..+20.\n" +
            "- Cool shadows (210-222 deg), warm highlights (40-48 deg). Add local.masks (linear_gradient sky or luminance_range mist) and geometry.lens.defringe_purple_amount 2-5 on backlit trees.",
        [DarkroomSkillProfile.JapaneseAiry] =
            "SCENE PROFILE [japanese_airy]: High-key Japanese airy daylight.\n" +
            "- Exposure +0.20..+0.55 EV, contrast -6..-14, highlights -20..-38, shadows +22..+40, mild matte toe (tone.black_point +2..+6), light.curve.apply_to_luminosity=true.\n" +
            "- Calibration: green_hue +8..+16, green_saturation -6..-12, blue_hue -12..-22.\n" +
            "- HSL/Selective Color: shift blue toward cyan-azure (-16..-24), soft aqua (+6..+12), muted yellows; cool shadow whisper (200 deg, sat 2-4), creamy highlights (44 deg, sat 3-5).\n" +
            "- Subtle bloom (8-12) and 120 negative_asymmetric grain (5-10).",
        [DarkroomSkillProfile.AnalogFilm] =
            "SCENE PROFILE [analog_film]: Analog emulsion & optical film character.\n" +
            "- Contrast +6..+16, highlights -25..-45, shadows +8..+20, matte curve toe [0, 0.025] and soft shoulder [1, 0.96].\n" +
            "- Selective Color (relative): subtle warm whites (yellow +4..+8), cool cyan blacks (+3..+6, NEVER -yellow).\n" +
            "- Film optics: effects.halation.amount +10..+22 (default threshold 75 is already set; omit threshold in diff mode or shift -5..+5), effects.bloom.amount +6..+14, grain amount +12..+24 (tone_curve=negative_asymmetric, format_preset=135).",
        [DarkroomSkillProfile.NightCinema] =
            "SCENE PROFILE [night_cinema]: Night cinema & neon mood.\n" +
            "- Clamp neon highlight cores (-50..-80), keep deep ambiance rich (tone.black_point -4..0, contrast +10..+22, shadows +10..+30).\n" +
            "- Calibration: blue_hue -18..-32, blue_saturation +10..+24, green_hue +10..+25.\n" +
            "- Grading: cyan shadows (195-215 deg, sat 10-18), tungsten or magenta highlights (28-48 or 320-340 deg, sat 8-14), balance -15.\n" +
            "- Iconic halation (+10..+24; default threshold 75 is already set, omit threshold in diff mode or shift -5..+5) and restrained shadow lift (+12..+28) keeping dusk/night depth grounded.",
        [DarkroomSkillProfile.MonochromeZen] =
            "SCENE PROFILE [monochrome_zen]: Minimalist monochrome silver & Wabi-Sabi tone discipline.\n" +
            "- Enable color.bw.enabled=true and shape tonality with color.bw.mixer (blue -30..-55 & aqua -20..-35 for skies; orange/red +10..+28 for portraits).\n" +
            "- Anchor deep blacks and crisp luminous highlights, contrast +14..+28, light.curve.apply_to_luminosity=true.\n" +
            "- Fine silver grain (amount 12-22, tone_curve=negative_asymmetric, format_preset=135)."
    };

    public static string InferEffectiveProfile(
        string? requested,
        string? intent = null,
        IReadOnlyList<AgentRegionAnchor>? anchors = null)
    {
        var norm = DarkroomSkillProfile.Normalize(requested);
        if (norm != DarkroomSkillProfile.Auto)
            return norm;

        var text = (intent ?? "").ToLowerInvariant();
        if (HasAny(text, Cjk("9ed1-767d"), Cjk("94f6-76d0"), Cjk("5355-8272"), "monochrome", "black and white", "b&w", "acros", Cjk("7985-610f"), "zen"))
            return DarkroomSkillProfile.MonochromeZen;
        if (HasAny(text, Cjk("591c-666f"), Cjk("9713-8679"), Cjk("8d5b-535a"), Cjk("7535-5f71-611f"), "night", "neon", "cyberpunk", "cinestill", "tungsten"))
            return DarkroomSkillProfile.NightCinema;
        if (HasAny(text, Cjk("65e5-7cfb"), Cjk("9752-7a7a"), Cjk("6ee8-7530"), Cjk("7a7a-6c14-611f"), Cjk("901a-900f"), "japanese", "airy", "high-key", "hamada", "sakai"))
            return DarkroomSkillProfile.JapaneseAiry;
        if (HasAny(text, Cjk("4eba-50cf"), Cjk("80a4-8272"), Cjk("76ae-80a4"), Cjk("51b7-767d"), "portrait", "skin", "face", "cheek"))
            return DarkroomSkillProfile.PortraitSkin;
        if (HasAny(text, Cjk("590d-53e4"), Cjk("80f6-7247"), Cjk("6000-65e7"), "portra", "kodachrome", "ektar", "analog", "vintage", "film", "halation"))
            return DarkroomSkillProfile.AnalogFilm;
        if (HasAny(text, Cjk("98ce-5149"), Cjk("98ce-666f"), Cjk("96ea-5c71"), Cjk("65e5-843d"), Cjk("9ec4-660f"), Cjk("68ee-6797"), Cjk("8ff7-96fe"), "landscape", "sunset", "golden", "forest", "mist", "sky"))
            return DarkroomSkillProfile.LandscapeDepth;

        if (anchors != null)
        {
            foreach (var a in anchors)
            {
                var k = (a.Kind ?? "").ToLowerInvariant();
                if (k.Contains("skin", StringComparison.Ordinal) || k.Contains("face", StringComparison.Ordinal) || k.Contains("cheek", StringComparison.Ordinal))
                    return DarkroomSkillProfile.PortraitSkin;
            }
            if (anchors.Count > 0)
                return DarkroomSkillProfile.PortraitSkin;
        }
        return DarkroomSkillProfile.LandscapeDepth;
    }

    public static IReadOnlyList<string> ComputeScopeHints(AgentScopesMetrics? scopes)
    {
        if (scopes == null) return [];
        var hints = new List<string>();
        if (scopes.HighlightClipPct > AgentPolicy.HighlightClipThresholdPct)
            hints.Add($"Highlights clipping ({scopes.HighlightClipPct:0.00}%): recover light.highlights (-25..-65) before EV shift.");
        if (scopes.ShadowCrushPct > 2.5)
            hints.Add($"Shadows clipping ({scopes.ShadowCrushPct:0.00}%): lift light.shadows carefully while keeping a clean toe anchor.");
        if (scopes.OversatPct > AgentPolicy.OversatThresholdPct)
            hints.Add($"Oversaturation detected ({scopes.OversatPct:0.00}%): prefer color.vibrance and light.curve.apply_to_luminosity over saturation.");
        if (scopes.DynamicSpread < 0.35 && scopes.MeanLuma01 > 0.25 && scopes.MeanLuma01 < 0.72)
            hints.Add("Low dynamic spread (hazy midtone clump): apply 4-corner stretch (tone.black_point/tone.white_point) before gentle dehaze.");
        if (!string.IsNullOrWhiteSpace(scopes.CastHint) && scopes.CastHint != "balanced" && scopes.CastHint != "insufficient_neutrals")
            hints.Add($"Color balance reading: {scopes.CastHint}. For intentional twilight/sunset/neon scenes keep WB shifts gentle (<= +-400K) to preserve mood; if white/neutral surfaces show a clear unwanted indoor tungsten-yellow, fluorescent-green, or heavy blue cast, neutralize decisively (-1800..+1800K delta + tint, or exact Kelvin in mode=\"absolute\").");
        if (scopes.SkinAnchor.Detected && !scopes.SkinAnchor.InTargetWindow)
            hints.Add("Warm/skin probe outside portrait HSB window (H:16-38, S:18-48%, B:42-78%): ONLY recover into portrait cheek brightness if a real human face/skin is visible in the preview image; for non-portrait scenes (streetlights, architecture, sunset), ignore portrait cheek brightness targets.");
        return hints;
    }

    public static string StripYamlFrontmatter(string markdown)
    {
        if (!markdown.StartsWith("---", StringComparison.Ordinal))
            return markdown;
        var lines = markdown.Split(["\r\n", "\n"], StringSplitOptions.None);
        if (lines.Length == 0 || lines[0].Trim() != "---")
            return markdown;
        for (var i = 1; i < lines.Length; i++)
        {
            if (lines[i].Trim() == "---")
                return string.Join("\n", lines.Skip(i + 1)).Trim();
        }
        return markdown;
    }

    public static string LoadCustomSkillMarkdown(string path, int maxChars = MaxCustomSkillChars)
    {
        var bytes = File.ReadAllBytes(path);
        if (Array.IndexOf(bytes, (byte)0) >= 0)
            throw new InvalidDataException("Custom skill file must not contain NUL bytes.");
        var raw = Encoding.UTF8.GetString(bytes);
        var clean = StripYamlFrontmatter(raw).Trim();
        if (string.IsNullOrWhiteSpace(clean))
            throw new InvalidDataException("Custom skill Markdown file is empty.");
        return clean.Length > maxChars ? clean[..maxChars] + "\n[...truncated]" : clean;
    }

    public static string BuildSystemPrompt(
        string? requestedProfile = null,
        string? intent = null,
        IReadOnlyList<AgentRegionAnchor>? anchors = null,
        string? customSkillMarkdown = null,
        bool isConvergence = false)
    {
        var effective = InferEffectiveProfile(requestedProfile, intent, anchors);
        var parts = new List<string>
        {
            "You are RawLab's Darkroom Assistant (#784). Propose non-destructive photo adjustments in UI units matching v25 AdjustmentFieldSpec.",
            CoreRules,
            Playbooks.TryGetValue(effective, out var pb) ? pb : Playbooks[DarkroomSkillProfile.LandscapeDepth]
        };
        if (!string.IsNullOrWhiteSpace(customSkillMarkdown))
        {
            var clean = StripYamlFrontmatter(customSkillMarkdown).Trim();
            if (clean.Length > MaxCustomSkillChars)
                clean = clean[..MaxCustomSkillChars] + "\n[...truncated]";
            parts.Add("USER CUSTOM SKILL OVERRIDE:\n" + clean);
        }
        if (isConvergence)
            parts.Add("CONVERGENCE PASS: Previous pass left clipping, oversaturation, or a warm/skin probe out of window. Make small surgical corrections. If no human face/skin is visible in the preview image, do NOT brighten the scene just to satisfy portrait cheek targets - only fix real highlight clipping or oversaturation.");
        parts.Add(
            "RESPONSE CONTRACT:\n" +
            "Respond ONLY with ONE JSON object matching {\"reasoning\": string, \"mode\": \"diff\"|\"absolute\", \"done\": bool, \"changes\": { <v25_field>: number|bool|object }}.\n" +
            "Supported v25 field families: looks.*, light.{exposure,contrast,highlights,shadows,s_curve,curve,curve.apply_to_luminosity,curve.parametric}, tone.{black_point,white_point}, color.{white_balance.*,vibrance,saturation,hsl.*,calibration.*,grading.{shadows,midtones,highlights,global,blending,balance},point_color,selective_color,bw.enabled,bw.mixer}, effects.{clarity,dehaze,texture,vignette.*,grain.*,halation.*,bloom.*}, detail.{sharpening,sharpening.luminance_v2,sharpening.radius,sharpening.detail,sharpening.masking,denoise.enabled,denoise.luma,denoise.chroma,denoise.coarse}, geometry.{straighten_degrees,crop.x,crop.y,crop.width,crop.height,perspective.horizontal,perspective.vertical,quarter_turns,flip_horizontal,flip_vertical,lens.defringe_*}, local.masks.\n" +
            "LOCAL MASKS RULE: local.masks is a differential list of layer changes — unnamed layers, components, sliders, and curves stay untouched, unknown or omitted ids add a new layer at the end, and deleting requires {\"id\":\"...\",\"remove\":true}. Examples — change: [{\"id\":\"mask-1\",\"adjustments\":{\"light.exposure\":-0.4}}]; add: [{\"id\":\"sky\",\"kind\":\"linear_gradient\",\"adjustments\":{\"light.exposure\":-0.5}}]; remove: [{\"id\":\"mask-1\",\"remove\":true}].");
        return string.Join("\n\n", parts);
    }

    private static bool HasAny(string text, params string[] keywords) =>
        keywords.Any(k => text.Contains(k, StringComparison.Ordinal));

    private static string Cjk(string hex) =>
        string.Concat(hex.Split('-').Select(part => (char)Convert.ToUInt16(part, 16)));
}
