import Foundation
import RawLabKit

public enum DarkroomSkillProfile: String, CaseIterable, Codable, Identifiable, Sendable {
    case auto = "auto"
    case portraitSkin = "portrait_skin"
    case landscapeDepth = "landscape_depth"
    case japaneseAiry = "japanese_airy"
    case analogFilm = "analog_film"
    case nightCinema = "night_cinema"
    case monochromeZen = "monochrome_zen"

    public var id: String { rawValue }

    public var localizedTitle: String {
        switch self {
        case .auto: return L10n.text("自动匹配")
        case .portraitSkin: return L10n.text("清透人像")
        case .landscapeDepth: return L10n.text("风光透视")
        case .japaneseAiry: return L10n.text("日系青空")
        case .analogFilm: return L10n.text("复古胶片")
        case .nightCinema: return L10n.text("夜景霓虹")
        case .monochromeZen: return L10n.text("黑白禅意")
        }
    }
}

public enum DarkroomSkillGuide {
    public static let maxCustomSkillChars = 12_000

    private static let coreRules = """
    CORE B->S->H DARKROOM RULES (v25):
    1. Tone is bone, color is skin: lock exposure, black/white points, highlights/shadows, and curve BEFORE saturation, HSL, calibration, selective_color, or color_grading.
    2. Brightening lowers perceptual saturation; compensate with gentle vibrance (+4..+14) or contrast instead of excessive global saturation.
    3. Perceived luminance is green-channel dominant (red secondary, blue minor). A dark red histogram tail reads as cyan-blue shadows.
    4. Visual Fuse rescue: for extreme under/overexposure, restore luminance separation first using exposure, highlights, shadows, black/white points, and light.curve.apply_to_luminosity=true.
    5. Weber-Fechner grayness paradox: lifting shadows blindly without a true dark toe anchor creates haze. For flat midtone-clumped histograms, apply a 4-corner stretch (tone.black_point / tone.white_point) before gentle dehaze.
    6. Skin anchor window (when skin is present): target H 16-38 deg, S 18-48%, B 42-78% (East Asian natural: H 20-30, S 22-36, B 58-72; Cold-White airy: H 18-26, S 14-26, B 68-80). Prefer color.point_color variance (+15..+35) over blurring.
    7. Hard anti-patterns: NEVER subtract yellow from color.selective_color blacks (turns deep shadows blue-purple); keep whites tweaks gentle (<=+-6, relative method); avoid heavy negative clarity (< -20) for softness (use subtle effects.bloom instead); protect smooth skin/sky with detail.sharpening.luminance_v2=true and masking 60-85; avoid slamming blue HSL luminance to prevent edge halos; keep color.grading.shadows.luminance within -8..+8; keep custom curves mutually exclusive with light.s_curve.
    8. Use UI units strictly (negative light.highlights RECOVER highlights; positive light.shadows LIFT shadows). In mode="diff", every number is a signed DELTA added to current_parameters: for color.white_balance.temperature_kelvin pass either a signed delta in -1800..+1800 (gentle -350..+350 for intentional twilight/sunset mood; decisive shift plus color.white_balance.tint -25..+35 for severe unwanted casts) OR an exact target Kelvin >= 2000 (e.g. 3500 or 8800; note: protocol always uses Kelvin even though non-RAW SDR v5 UI shows -100..100 mapped via K = 1e6 / (1e6/6500 - 1.3*u)), and omit non-zero-default thresholds (effects.halation.threshold default 75, effects.bloom.threshold default 70) unless shifting by a small delta (-5..+5). On step >= 2 in mode="diff", inspect current_parameters first and omit (or pass 0) levers already adjusted on earlier steps so you never double-apply deltas. Prefer 3-6 targeted levers per pass and stop when converged.
    9. Composition & Geometry rescue: when the preview image shows a visibly crooked horizon, leaning architectural verticals, or distracting edge obstructions/clutter (or when the user asks to fix composition), apply geometry.straighten_degrees (-45..+45 deg: POSITIVE +deg rotates CLOCKWISE, lowering the right side to level a horizon sloping UP toward the right; NEGATIVE -deg rotates COUNTER-CLOCKWISE, raising the right side to level a horizon sloping DOWN toward the right), geometry.perspective.vertical (-100..+100: NEGATIVE -10..-45 widens upward-converging building tops; POSITIVE +10..+45 widens downward-converging bottoms), geometry.perspective.horizontal (-100..+100), and/or geometry.crop.{x,y,width,height} (UI % 0..100, top-left origin, x+width<=100, y+height<=100; in mode="diff" width/height start at 100 so pass negative deltas like -28 or use mode="absolute"). When making major >5 deg rotation or >15% crop, set done=false so you can inspect the next preview step and verify level alignment and clean subject framing.
    """

    private static let playbooks: [DarkroomSkillProfile: String] = [
        .portraitSkin: """
        SCENE PROFILE [portrait_skin]: Clean film portrait.
        - Exposure for cheek B 62-72%, light.highlights -25..-45, light.shadows +15..+30, light.curve.apply_to_luminosity=true.
        - HSL: red h:+4..+8 s:-8..-14 l:+2..+6; orange h:-2..+2 s:-4..-10 l:+6..+12; mute yellow/green slightly.
        - Optional color.point_color on skin anchor (variance +15..+30); cool shadows (205 deg, sat 2-4), warm highlights (42 deg, sat 2-4).
        - Use effects.bloom.amount +6..+12 (default threshold 70 is already ideal; omit threshold in diff mode or shift -4..+6) and detail.sharpening.luminance_v2=true with masking 65-80.
        """,
        .landscapeDepth: """
        SCENE PROFILE [landscape_depth]: Atmospheric landscape & spatial depth.
        - Protect sky/canopy highlights (-40..-70), lift shadows (+20..+45), 4-corner stretch (tone.black_point -6..-14, tone.white_point +8..+18).
        - Keep global effects.dehaze restrained on mist (<= +6 foggy forest; +6..+16 clear golden hour).
        - Calibration gold-teal separation: red_hue +6..+14, blue_hue -10..-20, blue_saturation +8..+20.
        - Cool shadows (210-222 deg), warm highlights (40-48 deg). Add local.masks (linear_gradient sky or luminance_range mist) and geometry.lens.defringe_purple_amount 2-5 on backlit trees.
        """,
        .japaneseAiry: """
        SCENE PROFILE [japanese_airy]: High-key Japanese airy daylight.
        - Exposure +0.20..+0.55 EV, contrast -6..-14, highlights -20..-38, shadows +22..+40, mild matte toe (tone.black_point +2..+6), light.curve.apply_to_luminosity=true.
        - Calibration: green_hue +8..+16, green_saturation -6..-12, blue_hue -12..-22.
        - HSL/Selective Color: shift blue toward cyan-azure (-16..-24), soft aqua (+6..+12), muted yellows; cool shadow whisper (200 deg, sat 2-4), creamy highlights (44 deg, sat 3-5).
        - Subtle bloom (8-12) and 120 negative_asymmetric grain (5-10).
        """,
        .analogFilm: """
        SCENE PROFILE [analog_film]: Analog emulsion & optical film character.
        - Contrast +6..+16, highlights -25..-45, shadows +8..+20, matte curve toe [0, 0.025] and soft shoulder [1, 0.96].
        - Selective Color (relative): subtle warm whites (yellow +4..+8), cool cyan blacks (+3..+6, NEVER -yellow).
        - Film optics: effects.halation.amount +10..+22 (default threshold 75 is already set; omit threshold in diff mode or shift -5..+5), effects.bloom.amount +6..+14, grain amount +12..+24 (tone_curve=negative_asymmetric, format_preset=135).
        """,
        .nightCinema: """
        SCENE PROFILE [night_cinema]: Night cinema & neon mood.
        - Clamp neon highlight cores (-50..-80), keep deep ambiance rich (tone.black_point -4..0, contrast +10..+22, shadows +10..+30).
        - Calibration: blue_hue -18..-32, blue_saturation +10..+24, green_hue +10..+25.
        - Grading: cyan shadows (195-215 deg, sat 10-18), tungsten or magenta highlights (28-48 or 320-340 deg, sat 8-14), balance -15.
        - Iconic halation (+10..+24; default threshold 75 is already set, omit threshold in diff mode or shift -5..+5) and restrained shadow lift (+12..+28) keeping dusk/night depth grounded.
        """,
        .monochromeZen: """
        SCENE PROFILE [monochrome_zen]: Minimalist monochrome silver & Wabi-Sabi tone discipline.
        - Enable color.bw.enabled=true and shape tonality with color.bw.mixer (blue -30..-55 & aqua -20..-35 for skies; orange/red +10..+28 for portraits).
        - Anchor deep blacks and crisp luminous highlights, contrast +14..+28, light.curve.apply_to_luminosity=true.
        - Fine silver grain (amount 12-22, tone_curve=negative_asymmetric, format_preset=135).
        """,
    ]

    public static func inferEffectiveProfile(
        requested: DarkroomSkillProfile,
        intent: String,
        anchors: [AgentRegionAnchor]
    ) -> DarkroomSkillProfile {
        if requested != .auto {
            return requested
        }
        let text = intent.lowercased()
        let matches: [(DarkroomSkillProfile, [String])] = [
            (.monochromeZen, [cjk("9ed1-767d"), cjk("94f6-76d0"), cjk("5355-8272"), "monochrome", "black and white", "b&w", "acros", cjk("7985-610f"), "zen"]),
            (.nightCinema, [cjk("591c-666f"), cjk("9713-8679"), cjk("8d5b-535a"), cjk("7535-5f71-611f"), "night", "neon", "cyberpunk", "cinestill", "tungsten"]),
            (.japaneseAiry, [cjk("65e5-7cfb"), cjk("9752-7a7a"), cjk("6ee8-7530"), cjk("7a7a-6c14-611f"), cjk("901a-900f"), "japanese", "airy", "high-key", "hamada", "sakai"]),
            (.portraitSkin, [cjk("4eba-50cf"), cjk("80a4-8272"), cjk("76ae-80a4"), cjk("51b7-767d"), "portrait", "skin", "face", "cheek"]),
            (.analogFilm, [cjk("590d-53e4"), cjk("80f6-7247"), cjk("6000-65e7"), "portra", "kodachrome", "ektar", "analog", "vintage", "film", "halation"]),
            (.landscapeDepth, [cjk("98ce-5149"), cjk("98ce-666f"), cjk("96ea-5c71"), cjk("65e5-843d"), cjk("9ec4-660f"), cjk("68ee-6797"), cjk("8ff7-96fe"), "landscape", "sunset", "golden", "forest", "mist", "sky"]),
        ]
        for (profile, keywords) in matches where keywords.contains(where: { text.contains($0) }) {
            return profile
        }
        if anchors.contains(where: {
            let low = $0.kind.lowercased()
            return low.contains("skin") || low.contains("face") || low.contains("cheek")
        }) {
            return .portraitSkin
        }
        return anchors.isEmpty ? .landscapeDepth : .portraitSkin
    }

    public static func scopeHints(from scopes: AgentScopesMetrics?) -> [String] {
        guard let scopes else { return [] }
        var hints: [String] = []
        if scopes.highlightClipPct > AgentPolicy.highlightClipThresholdPct {
            hints.append(String(format: "Highlights clipping (%.2f%%): recover light.highlights (-25..-65) before EV shift.", scopes.highlightClipPct))
        }
        if scopes.shadowClipPct > 2.5 {
            hints.append(String(format: "Shadows clipping (%.2f%%): lift light.shadows carefully while keeping a clean toe anchor.", scopes.shadowClipPct))
        }
        if scopes.oversatPct > AgentPolicy.oversatThresholdPct {
            hints.append(String(format: "Oversaturation detected (%.2f%%): prefer color.vibrance and light.curve.apply_to_luminosity over saturation.", scopes.oversatPct))
        }
        if scopes.dynamicSpread < 0.35 && scopes.lumaMean > 0.25 && scopes.lumaMean < 0.72 {
            hints.append("Low dynamic spread (hazy midtone clump): apply 4-corner stretch (tone.black_point/tone.white_point) before gentle dehaze.")
        }
        if !scopes.castHint.isEmpty && scopes.castHint != "balanced" && scopes.castHint != "insufficient_neutrals" {
            hints.append("Color balance reading: \(scopes.castHint). For intentional twilight/sunset/neon scenes keep WB shifts gentle (<= +-400K) to preserve mood; if white/neutral surfaces show a clear unwanted indoor tungsten-yellow, fluorescent-green, or heavy blue cast, neutralize decisively (-1800..+1800K delta + tint, or exact Kelvin in mode=\"absolute\").")
        }
        if scopes.skinAnchor.detected && !scopes.skinAnchor.inTargetWindow {
            hints.append("Warm/skin probe outside portrait HSB window (H:16-38, S:18-48%, B:42-78%): ONLY recover into portrait cheek brightness if a real human face/skin is visible in the preview image; for non-portrait scenes (streetlights, architecture, sunset), ignore portrait cheek brightness targets.")
        }
        return hints
    }

    public static func stripYAMLFrontmatter(_ markdown: String) -> String {
        guard markdown.hasPrefix("---") else { return markdown }
        let lines = markdown.components(separatedBy: .newlines)
        guard let first = lines.first, first.trimmingCharacters(in: .whitespaces) == "---" else {
            return markdown
        }
        for idx in 1..<lines.count {
            if lines[idx].trimmingCharacters(in: .whitespaces) == "---" {
                return lines[(idx + 1)...].joined(separator: "\n").trimmingCharacters(in: .whitespacesAndNewlines)
            }
        }
        return markdown
    }

    public static func loadCustomSkillMarkdown(from path: String, maxChars: Int = maxCustomSkillChars) throws -> String {
        let expanded = (path as NSString).expandingTildeInPath
        let data = try Data(contentsOf: URL(fileURLWithPath: expanded))
        if data.contains(0) {
            throw AgentRpcError(code: .invalidParams, message: "Custom skill file must not contain NUL bytes.")
        }
        guard let raw = String(data: data, encoding: .utf8) else {
            throw AgentRpcError(code: .invalidParams, message: "Custom skill file must be valid UTF-8.")
        }
        let cleaned = stripYAMLFrontmatter(raw).trimmingCharacters(in: .whitespacesAndNewlines)
        guard !cleaned.isEmpty else {
            throw AgentRpcError(code: .invalidParams, message: "Custom skill Markdown file is empty.")
        }
        if cleaned.count > maxChars {
            return String(cleaned.prefix(maxChars)) + "\n[...truncated]"
        }
        return cleaned
    }

    public static func buildSystemPrompt(
        requestedProfile: DarkroomSkillProfile = .auto,
        intent: String = "",
        anchors: [AgentRegionAnchor] = [],
        customSkillMarkdown: String? = nil,
        isConvergence: Bool = false
    ) -> String {
        let effective = inferEffectiveProfile(requested: requestedProfile, intent: intent, anchors: anchors)
        var sections = [
            "You are RawLab's Darkroom Assistant (#784). Propose non-destructive photo adjustments in UI units matching v25 AdjustmentFieldSpec.",
            coreRules,
            playbooks[effective] ?? playbooks[.landscapeDepth]!,
        ]
        if let custom = customSkillMarkdown?.trimmingCharacters(in: .whitespacesAndNewlines), !custom.isEmpty {
            let cleaned = stripYAMLFrontmatter(custom).trimmingCharacters(in: .whitespacesAndNewlines)
            let capped = cleaned.count > maxCustomSkillChars ? (String(cleaned.prefix(maxCustomSkillChars)) + "\n[...truncated]") : cleaned
            sections.append("USER CUSTOM SKILL OVERRIDE:\n\(capped)")
        }
        if isConvergence {
            sections.append("CONVERGENCE PASS: Previous pass left clipping, oversaturation, or a warm/skin probe out of window. Make small surgical corrections. If no human face/skin is visible in the preview image, do NOT brighten the scene just to satisfy portrait cheek targets — only fix real highlight clipping or oversaturation.")
        }
        sections.append("""
        RESPONSE CONTRACT:
        Respond strictly as ONE JSON object: {"step_summary": str, "reasoning": str, "mode": "diff"|"absolute", "changes": {field_id: value}, "done": bool}.
        Supported v25 field families: looks.*, light.{exposure,contrast,highlights,shadows,s_curve,curve,curve.apply_to_luminosity,curve.parametric}, tone.{black_point,white_point}, color.{white_balance.*,vibrance,saturation,hsl.*,calibration.*,grading.{shadows,midtones,highlights,global,blending,balance},point_color,selective_color,bw.enabled,bw.mixer}, effects.{clarity,dehaze,texture,vignette.*,grain.*,halation.*,bloom.*}, detail.{sharpening,sharpening.luminance_v2,sharpening.radius,sharpening.detail,sharpening.masking,denoise.enabled,denoise.luma,denoise.chroma,denoise.coarse}, geometry.{straighten_degrees,crop.x,crop.y,crop.width,crop.height,perspective.horizontal,perspective.vertical,quarter_turns,flip_horizontal,flip_vertical,lens.defringe_*}, local.masks.
        LOCAL MASKS RULE: local.masks is a differential list of layer changes — unnamed layers, components, sliders, and curves stay untouched, unknown or omitted ids add a new layer at the end, and deleting requires {"id":"...","remove":true}. Examples — change: [{"id":"mask-1","adjustments":{"light.exposure":-0.4}}]; add: [{"id":"sky","kind":"linear_gradient","adjustments":{"light.exposure":-0.5}}]; remove: [{"id":"mask-1","remove":true}].
        Keep highlight_clip_pct <= \(AgentPolicy.highlightClipThresholdPct), oversat_pct <= \(AgentPolicy.oversatThresholdPct), and skin_anchor.in_target_window == true when skin is detected.
        Never emit NaN, Infinity, or out-of-range values. Max \(AgentPolicy.nominalMaxPlanSteps) reasoning steps.
        """)
        return sections.joined(separator: "\n\n")
    }

    private static func cjk(_ hex: String) -> String {
        String(hex.split(separator: "-").compactMap { UInt32($0, radix: 16).flatMap(UnicodeScalar.init) }.map(Character.init))
    }
}
