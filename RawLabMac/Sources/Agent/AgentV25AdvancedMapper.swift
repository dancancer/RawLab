import Foundation
import RawLabKit

public enum AgentV25AdvancedMapper {
    private static let fieldAliases: [String: String] = [
        "exposure": "light.exposure",
        "exposure_ev": "light.exposure",
        "contrast": "light.contrast",
        "highlights": "light.highlights",
        "shadows": "light.shadows",
        "s_curve": "light.s_curve",
        "curve": "light.curve",
        "black_point": "tone.black_point",
        "white_point": "tone.white_point",
        "saturation": "color.saturation",
        "vibrance": "color.vibrance",
        "temperature": "color.white_balance.temperature_kelvin",
        "temperature_kelvin": "color.white_balance.temperature_kelvin",
        "tint": "color.white_balance.tint",
        "wb_mode": "color.white_balance.mode",
        "clarity": "effects.clarity",
        "dehaze": "effects.dehaze",
        "texture": "effects.texture",
        "sharpening": "detail.sharpening",
        "calibration": "color.calibration",
        "point_color": "color.point_color",
        "selective_color": "color.selective_color",
        "local_masks": "local.masks",
        "masks": "local.masks",
        "mask_stack": "local.masks",
        "straighten": "geometry.straighten_degrees",
        "crop_x": "geometry.crop.x",
        "crop_y": "geometry.crop.y",
        "crop_width": "geometry.crop.width",
        "crop_height": "geometry.crop.height",
        "perspective_horizontal": "geometry.perspective.horizontal",
        "perspective_vertical": "geometry.perspective.vertical",
    ]

    public static func resolveCanonicalFieldID(_ rawKey: String) -> String {
        fieldAliases[rawKey] ?? rawKey
    }

    private static func wheelJSON(_ wheel: ColorGradingWheel) -> JSONValue {
        .object([
            "hue": .number(wheel.hue),
            "saturation": .number(wheel.saturation),
            "luminance": .number(wheel.luminance),
        ])
    }

    private static func encodeJSONValue<T: Encodable>(_ value: T) -> JSONValue? {
        guard let data = try? JSONEncoder().encode(value),
              let obj = try? JSONSerialization.jsonObject(with: data) else {
            return nil
        }
        return JSONValue.from(foundation: obj)
    }

    public static func mergeAdvancedSnapshot(
        from settings: Adjustments,
        into params: inout [String: JSONValue]
    ) {
        let fx = settings.effectSettings
        params["effects.grain.size"] = .number(fx.grainSize)
        params["effects.grain.roughness"] = .number(fx.grainRoughness)
        params["effects.grain.tone_curve"] = .string(fx.grainToneCurve.rawValue)
        params["effects.grain.format_preset"] = .string(fx.grainFormatPreset.rawValue)

        let optics = settings.filmOpticsSettings
        params["effects.halation.amount"] = .number(optics.halationAmount)
        params["effects.halation.threshold"] = .number(optics.halationThreshold)
        params["effects.halation.radius"] = .number(optics.halationRadius)
        params["effects.halation.hue"] = .number(optics.halationHue)
        params["effects.bloom.amount"] = .number(optics.bloomAmount)
        params["effects.bloom.threshold"] = .number(optics.bloomThreshold)
        params["effects.bloom.radius"] = .number(optics.bloomRadius)

        let grading = settings.gradingSettings
        params["color.grading.shadows"] = wheelJSON(grading.shadows)
        params["color.grading.midtones"] = wheelJSON(grading.midtones)
        params["color.grading.highlights"] = wheelJSON(grading.highlights)
        params["color.grading.global"] = wheelJSON(grading.global)
        params["color.grading.blending"] = .number(grading.blending)
        params["color.grading.balance"] = .number(grading.balance)

        let curve = settings.curveSettings
        if let curveJSON = encodeJSONValue(curve) {
            params["light.curve"] = curveJSON
        }
        params["light.curve.apply_to_luminosity"] = .bool(curve.applyToLuminosity)
        if let paramJSON = encodeJSONValue(curve.parametric) {
            params["light.curve.parametric"] = paramJSON
        }

        if !settings.pointColorSettings.isDefault, let pcJSON = encodeJSONValue(settings.pointColorSettings) {
            params["color.point_color"] = pcJSON
        }
        if !settings.selectiveColorSettings.isDefault, let scJSON = encodeJSONValue(settings.selectiveColorSettings) {
            params["color.selective_color"] = scJSON
        }
        let bwMixer = settings.bwMixerSettings.mixer
        params["color.bw.mixer"] = .object(
            Dictionary(uniqueKeysWithValues: bwMixer.allChannels.map { ($0.0, .number($0.1)) })
        )

        let lens = settings.lensCorrection ?? LensCorrectionSettings()
        params["geometry.lens.defringe_purple_amount"] = .number(lens.defringePurpleAmount)
        params["geometry.lens.defringe_purple_hue"] = .number(lens.defringePurpleHue)
        params["geometry.lens.defringe_green_amount"] = .number(lens.defringeGreenAmount)
        params["geometry.lens.defringe_green_hue"] = .number(lens.defringeGreenHue)

        let denoise = settings.waveletSettings
        params["detail.denoise.enabled"] = .bool(denoise.enabled)
        params["detail.denoise.luma"] = .number(round3(denoise.luma))
        params["detail.denoise.chroma"] = .number(round3(denoise.chroma))
        params["detail.denoise.coarse"] = .number(round3(denoise.coarse))

        let geom = settings.geometrySettings
        params["geometry.crop.x"] = .number(geom.cropX * 100.0)
        params["geometry.crop.y"] = .number(geom.cropY * 100.0)
        params["geometry.crop.width"] = .number(geom.cropWidth * 100.0)
        params["geometry.crop.height"] = .number(geom.cropHeight * 100.0)
        params["geometry.quarter_turns"] = .number(Double(geom.quarterTurns))
        params["geometry.flip_horizontal"] = .bool(geom.flipHorizontal)
        params["geometry.flip_vertical"] = .bool(geom.flipVertical)
        params["geometry.straighten_degrees"] = .number(geom.straightenDegrees)
        params["geometry.perspective.horizontal"] = .number(geom.perspectiveHorizontal * 100.0)
        params["geometry.perspective.vertical"] = .number(geom.perspectiveVertical * 100.0)
    }

    public static func sanitizeAdvancedObjectField(
        _ fieldID: String,
        rawVal: Any
    ) -> (value: JSONValue, clamped: Bool)? {
        switch fieldID {
        case "color.grading.shadows", "color.grading.midtones", "color.grading.highlights", "color.grading.global":
            guard let parsed = parseGradingWheel(rawVal) else { return nil }
            return (wheelJSON(parsed.wheel), parsed.clamped)
        case "light.curve":
            guard let parsed = parseToneCurveSettings(rawVal), let json = encodeJSONValue(parsed) else { return nil }
            return (json, false)
        case "light.curve.parametric":
            guard let parsed = parseParametricCurve(rawVal), let json = encodeJSONValue(parsed.parametric) else { return nil }
            return (json, parsed.clamped)
        case "color.point_color":
            guard let parsed = parsePointColorSettings(rawVal), let json = encodeJSONValue(parsed) else { return nil }
            return (json, false)
        case "color.selective_color":
            guard let parsed = parseSelectiveColorSettings(rawVal), let json = encodeJSONValue(parsed) else { return nil }
            return (json, false)
        case "color.bw.mixer":
            guard let parsed = parseBwMixerWeights(rawVal) else { return nil }
            let dict = Dictionary(uniqueKeysWithValues: parsed.weights.allChannels.map { ($0.0, JSONValue.number($0.1)) })
            return (.object(dict), parsed.clamped)
        default:
            return nil
        }
    }

    public static let denoiseFieldIDs: Set<String> = [
        "detail.denoise.enabled", "detail.denoise.luma", "detail.denoise.chroma", "detail.denoise.coarse",
    ]

    /// 校验并夹紧小波降噪四字段（表外字段，与 Windows 保持一致的 0–100 范围与 HDR 拦截）。
    static func sanitizeDenoiseField(
        _ fieldID: String,
        rawVal: Any,
        mode: String,
        isHDREditing: Bool,
        sanitized: inout [String: JSONValue],
        nextState: inout [String: JSONValue],
        clampedFields: inout [String]
    ) -> Bool {
        guard denoiseFieldIDs.contains(fieldID) else { return false }
        if isHDREditing {
            clampedFields.append(fieldID)
            return true
        }
        if fieldID == "detail.denoise.enabled" {
            if let b = AgentV25ParameterMapper.boolValue(rawVal) {
                sanitized[fieldID] = .bool(b)
                nextState[fieldID] = .bool(b)
            } else {
                clampedFields.append(fieldID)
            }
            return true
        }
        if AgentV25ParameterMapper.isNonFiniteInput(rawVal) {
            clampedFields.append(fieldID)
            return true
        }
        guard let num = AgentV25ParameterMapper.numericValue(rawVal), num.isFinite else {
            clampedFields.append(fieldID)
            return true
        }
        let defaultVal: Double = fieldID == "detail.denoise.luma" ? 0.0 : (fieldID == "detail.denoise.chroma" ? 46.0 : 50.0)
        let cur = nextState[fieldID]?.numberValue ?? defaultVal
        var target = (mode == "diff") ? (cur + num) : num
        if target < 0.0 {
            target = 0.0
            clampedFields.append(fieldID)
        } else if target > 100.0 {
            target = 100.0
            clampedFields.append(fieldID)
        }
        target = (target * 1_000_000).rounded() / 1_000_000
        nextState[fieldID] = .number(target)
        let outNum = (mode == "diff") ? (((target - cur) * 1_000_000).rounded() / 1_000_000) : target
        sanitized[fieldID] = .number(outNum)
        return true
    }

    static func canAdjustWaveletDenoise(
        _ settings: Adjustments,
        waveletAvailable: Bool,
        aiDenoisePreparing: Bool = false
    ) -> Bool {
        !settings.isHDREditing && !settings.aiDenoiseEnabled && !aiDenoisePreparing && waveletAvailable
    }

    static func applyBatchFields(
        from normalizedChanges: [String: Any],
        to settings: inout Adjustments,
        leftOut: inout [String],
        waveletAvailable: Bool?,
        aiDenoisePreparing: Bool
    ) {
        applyGeometryBatch(from: normalizedChanges, to: &settings)
        applyDenoiseBatch(
            from: normalizedChanges,
            to: &settings,
            leftOut: &leftOut,
            waveletAvailable: waveletAvailable ?? RenderEngine.waveletDenoiseAvailable,
            aiDenoisePreparing: aiDenoisePreparing
        )
    }

    /// 统一处理小波降噪：先写数值、再以显式开关为准（未传开关时调数值顺带开启），避免依赖字段顺序。
    static func applyDenoiseBatch(
        from normalizedChanges: [String: Any],
        to settings: inout Adjustments,
        leftOut: inout [String],
        waveletAvailable: Bool,
        aiDenoisePreparing: Bool = false
    ) {
        let present = denoiseFieldIDs.filter { normalizedChanges[$0] != nil }.sorted()
        guard !present.isEmpty else { return }
        guard canAdjustWaveletDenoise(settings, waveletAvailable: waveletAvailable, aiDenoisePreparing: aiDenoisePreparing) else {
            leftOut.append(contentsOf: present)
            return
        }
        var touchedNumeric = false
        let numericFields: [(String, DenoiseParameter)] = [
            ("detail.denoise.luma", .luma),
            ("detail.denoise.chroma", .chroma),
            ("detail.denoise.coarse", .coarse),
        ]
        for (fieldID, param) in numericFields {
            if let raw = normalizedChanges[fieldID], let v = AgentV25ParameterMapper.numericValue(raw) {
                settings.setDenoiseParameter(param, to: clamp(v, 0.0, 100.0))
                touchedNumeric = true
            }
        }
        if touchedNumeric {
            let w = settings.waveletNoiseReduction
            settings.waveletNoiseReduction.preset = WaveletDenoiseSettings.computedPreset(
                luma: w.luma, chroma: w.chroma, coarse: w.coarse
            )
        }
        if let raw = normalizedChanges["detail.denoise.enabled"],
           let explicitEnabled = AgentV25ParameterMapper.boolValue(raw) {
            settings.setDenoiseEnabled(explicitEnabled)
        } else if touchedNumeric {
            settings.setDenoiseEnabled(true)
        }
    }

    private static func round3(_ value: Double) -> Double {
        guard value.isFinite else { return 0.0 }
        let rounded = (value * 1000.0).rounded() / 1000.0
        return rounded == 0.0 ? 0.0 : rounded
    }

    private static let geometryFieldIDs: Set<String> = [
        "geometry.crop.x", "geometry.crop.y", "geometry.crop.width", "geometry.crop.height",
        "geometry.quarter_turns", "geometry.flip_horizontal", "geometry.flip_vertical",
        "geometry.straighten_degrees", "geometry.perspective.horizontal", "geometry.perspective.vertical",
    ]

    public static func applyAdvancedField(_ fieldID: String, value: Any, to settings: inout Adjustments) -> Bool {
        if geometryFieldIDs.contains(fieldID) { return true }
        if applyGradingOrCurveField(fieldID, value: value, to: &settings) { return true }
        if applyColorOrMixerField(fieldID, value: value, to: &settings) { return true }
        return applyOpticsGrainOrDefringeField(fieldID, value: value, to: &settings)
    }

    public static func applyGeometryBatch(from normalizedChanges: [String: Any], to settings: inout Adjustments) {
        guard normalizedChanges.keys.contains(where: { geometryFieldIDs.contains($0) }) else { return }
        var g = settings.geometrySettings
        if let raw = normalizedChanges["geometry.straighten_degrees"], let v = AgentV25ParameterMapper.numericValue(raw) {
            g.straightenDegrees = clamp(v, -45.0, 45.0)
        }
        if let raw = normalizedChanges["geometry.perspective.horizontal"], let v = AgentV25ParameterMapper.numericValue(raw) {
            g.perspectiveHorizontal = clamp(v / 100.0, -1.0, 1.0)
        }
        if let raw = normalizedChanges["geometry.perspective.vertical"], let v = AgentV25ParameterMapper.numericValue(raw) {
            g.perspectiveVertical = clamp(v / 100.0, -1.0, 1.0)
        }
        if let raw = normalizedChanges["geometry.quarter_turns"], let v = AgentV25ParameterMapper.numericValue(raw) {
            let turns = Int(v.rounded().truncatingRemainder(dividingBy: 4.0))
            g.quarterTurns = ((turns % 4) + 4) % 4
        }
        if let raw = normalizedChanges["geometry.flip_horizontal"], let b = AgentV25ParameterMapper.boolValue(raw) {
            g.flipHorizontal = b
        }
        if let raw = normalizedChanges["geometry.flip_vertical"], let b = AgentV25ParameterMapper.boolValue(raw) {
            g.flipVertical = b
        }
        var cx = g.cropX
        var cy = g.cropY
        var cw = g.cropWidth
        var ch = g.cropHeight
        if let raw = normalizedChanges["geometry.crop.x"], let v = AgentV25ParameterMapper.numericValue(raw) {
            cx = clamp(v / 100.0, 0.0, 0.999)
        }
        if let raw = normalizedChanges["geometry.crop.y"], let v = AgentV25ParameterMapper.numericValue(raw) {
            cy = clamp(v / 100.0, 0.0, 0.999)
        }
        if let raw = normalizedChanges["geometry.crop.width"], let v = AgentV25ParameterMapper.numericValue(raw) {
            cw = clamp(v / 100.0, 0.001, 1.0)
        }
        if let raw = normalizedChanges["geometry.crop.height"], let v = AgentV25ParameterMapper.numericValue(raw) {
            ch = clamp(v / 100.0, 0.001, 1.0)
        }
        cw = min(cw, max(0.001, 1.0 - cx))
        ch = min(ch, max(0.001, 1.0 - cy))
        if cx + cw > 1.0 { cx = max(0.0, 1.0 - cw) }
        if cy + ch > 1.0 { cy = max(0.0, 1.0 - ch) }
        g.cropX = cx
        g.cropY = cy
        g.cropWidth = cw
        g.cropHeight = ch
        settings.setGeometrySettings(g)
    }

    private static func applyGradingOrCurveField(_ fieldID: String, value: Any, to settings: inout Adjustments) -> Bool {
        switch fieldID {
        case "color.grading.shadows":
            guard let p = parseGradingWheel(value) else { return true }
            var g = settings.gradingSettings; g.shadows = p.wheel; settings.gradingSettings = g; return true
        case "color.grading.midtones":
            guard let p = parseGradingWheel(value) else { return true }
            var g = settings.gradingSettings; g.midtones = p.wheel; settings.gradingSettings = g; return true
        case "color.grading.highlights":
            guard let p = parseGradingWheel(value) else { return true }
            var g = settings.gradingSettings; g.highlights = p.wheel; settings.gradingSettings = g; return true
        case "color.grading.global":
            guard let p = parseGradingWheel(value) else { return true }
            var g = settings.gradingSettings; g.global = p.wheel; settings.gradingSettings = g; return true
        case "color.grading.blending":
            if let v = AgentV25ParameterMapper.numericValue(value) {
                var g = settings.gradingSettings; g.blending = clamp(v, 0, 100); settings.gradingSettings = g
            }
            return true
        case "color.grading.balance":
            if let v = AgentV25ParameterMapper.numericValue(value) {
                var g = settings.gradingSettings; g.balance = clamp(v, -100, 100); settings.gradingSettings = g
            }
            return true
        case "light.curve":
            if let c = parseToneCurveSettings(value) {
                settings.curveSettings = c
                if c.mode == .custom { settings.toneCurve = 0 }
            }
            return true
        case "light.curve.apply_to_luminosity":
            if let b = AgentV25ParameterMapper.boolValue(value) {
                var c = settings.curveSettings; c.applyToLuminosity = b; settings.curveSettings = c
            }
            return true
        case "light.curve.parametric":
            if let p = parseParametricCurve(value) {
                var c = settings.curveSettings; c.parametric = p.parametric; settings.curveSettings = c
            }
            return true
        default:
            return false
        }
    }

    private static func applyColorOrMixerField(_ fieldID: String, value: Any, to settings: inout Adjustments) -> Bool {
        switch fieldID {
        case "color.point_color":
            if let pc = parsePointColorSettings(value) { settings.pointColorSettings = pc }
            return true
        case "color.selective_color":
            if let sc = parseSelectiveColorSettings(value) { settings.selectiveColorSettings = sc }
            return true
        case "color.bw.mixer":
            if let mx = parseBwMixerWeights(value) {
                var bw = settings.bwMixerSettings; bw.mixer = mx.weights; settings.bwMixerSettings = bw
            }
            return true
        default:
            return false
        }
    }

    private static func applyOpticsGrainOrDefringeField(_ fieldID: String, value: Any, to settings: inout Adjustments) -> Bool {
        switch fieldID {
        case "effects.grain.tone_curve":
            if let s = value as? String, let tc = GrainToneCurve(rawValue: s) {
                var e = settings.effectSettings; e.grainToneCurve = tc; settings.effectSettings = e
            }
            return true
        case "effects.grain.format_preset":
            if let s = value as? String, let fp = GrainFormatPreset(rawValue: s) {
                var e = settings.effectSettings; e.grainFormatPreset = fp; settings.effectSettings = e
            }
            return true
        case "effects.halation.amount":
            if let v = AgentV25ParameterMapper.numericValue(value) {
                var o = settings.filmOpticsSettings; o.halationAmount = clamp(v, 0, 100); settings.filmOpticsSettings = o
            }
            return true
        case "effects.halation.threshold":
            if let v = AgentV25ParameterMapper.numericValue(value) {
                var o = settings.filmOpticsSettings; o.halationThreshold = clamp(v, 0, 100); settings.filmOpticsSettings = o
            }
            return true
        case "effects.halation.radius":
            if let v = AgentV25ParameterMapper.numericValue(value) {
                var o = settings.filmOpticsSettings; o.halationRadius = clamp(v, 0, 100); settings.filmOpticsSettings = o
            }
            return true
        case "effects.halation.hue":
            if let v = AgentV25ParameterMapper.numericValue(value) {
                var o = settings.filmOpticsSettings; o.halationHue = clamp(v, -100, 100); settings.filmOpticsSettings = o
            }
            return true
        case "effects.bloom.amount":
            if let v = AgentV25ParameterMapper.numericValue(value) {
                var o = settings.filmOpticsSettings; o.bloomAmount = clamp(v, 0, 100); settings.filmOpticsSettings = o
            }
            return true
        case "effects.bloom.threshold":
            if let v = AgentV25ParameterMapper.numericValue(value) {
                var o = settings.filmOpticsSettings; o.bloomThreshold = clamp(v, 0, 100); settings.filmOpticsSettings = o
            }
            return true
        case "effects.bloom.radius":
            if let v = AgentV25ParameterMapper.numericValue(value) {
                var o = settings.filmOpticsSettings; o.bloomRadius = clamp(v, 0, 100); settings.filmOpticsSettings = o
            }
            return true
        case "geometry.lens.defringe_purple_amount", "geometry.lens.defringe_purple_hue",
             "geometry.lens.defringe_green_amount", "geometry.lens.defringe_green_hue":
            guard let v = AgentV25ParameterMapper.numericValue(value) else { return true }
            var lc = settings.lensCorrection ?? LensCorrectionSettings()
            switch fieldID {
            case "geometry.lens.defringe_purple_amount": lc.defringePurpleAmount = clamp(v, 0, 20)
            case "geometry.lens.defringe_purple_hue": lc.defringePurpleHue = clamp(v, 0, 100)
            case "geometry.lens.defringe_green_amount": lc.defringeGreenAmount = clamp(v, 0, 20)
            default: lc.defringeGreenHue = clamp(v, 0, 100)
            }
            settings.lensCorrection = (lc.isEnabled || lc.hasDefringeSettings || lc.profileID != nil || !lc.autoCrop) ? lc : nil
            return true
        default:
            return false
        }
    }

    static func parsePoint(_ raw: Any?, fallback: LocalMaskPoint) -> LocalMaskPoint {
        guard let d = raw as? [String: Any],
              let x = AgentV25ParameterMapper.numericValue(d["x"] as Any),
              let y = AgentV25ParameterMapper.numericValue(d["y"] as Any) else {
            return fallback
        }
        return LocalMaskPoint(x: clamp(x, -2, 3), y: clamp(y, -2, 3))
    }

    private static func parseGradingWheel(_ raw: Any) -> (wheel: ColorGradingWheel, clamped: Bool)? {
        guard let d = raw as? [String: Any] else { return nil }
        let rawH = AgentV25ParameterMapper.numericValue(d["hue"] as Any) ?? 0.0
        let rawS = AgentV25ParameterMapper.numericValue(d["saturation"] as Any) ?? 0.0
        let rawL = AgentV25ParameterMapper.numericValue(d["luminance"] as Any) ?? 0.0
        let h = wrapHue(rawH)
        let s = clamp(rawS, 0, 100)
        let l = clamp(rawL, -100, 100)
        let clamped = (h != rawH && rawH != 360) || s != rawS || l != rawL
        return (ColorGradingWheel(hue: h, saturation: s, luminance: l), clamped)
    }

    private static func parseToneCurveSettings(_ raw: Any) -> ToneCurveSettings? {
        guard JSONSerialization.isValidJSONObject(raw),
              let data = try? JSONSerialization.data(withJSONObject: raw),
              let decoded = try? JSONDecoder().decode(ToneCurveSettings.self, from: data) else {
            return nil
        }
        return decoded.isValid ? decoded : nil
    }

    private static func parseParametricCurve(_ raw: Any) -> (parametric: ToneCurveParametric, clamped: Bool)? {
        guard let d = raw as? [String: Any] else { return nil }
        let hi = clamp(AgentV25ParameterMapper.numericValue(d["highlights"] as Any) ?? 0, -100, 100)
        let li = clamp(AgentV25ParameterMapper.numericValue(d["lights"] as Any) ?? 0, -100, 100)
        let dk = clamp(AgentV25ParameterMapper.numericValue(d["darks"] as Any) ?? 0, -100, 100)
        let sh = clamp(AgentV25ParameterMapper.numericValue(d["shadows"] as Any) ?? 0, -100, 100)
        let sSh = clamp(AgentV25ParameterMapper.numericValue(d["split_shadow"] as Any) ?? 0.25, 0.05, 0.45)
        let sMid = max(sSh + 0.02, clamp(AgentV25ParameterMapper.numericValue(d["split_midtone"] as Any) ?? 0.50, 0.25, 0.75))
        let sHi = max(sMid + 0.02, clamp(AgentV25ParameterMapper.numericValue(d["split_highlight"] as Any) ?? 0.75, 0.55, 0.95))
        let p = ToneCurveParametric(highlights: hi, lights: li, darks: dk, shadows: sh, splitShadow: sSh, splitMidtone: min(0.75, sMid), splitHighlight: min(0.95, sHi))
        return p.isValid ? (p, false) : nil
    }

    private static func parsePointColorSettings(_ raw: Any) -> PointColorSettings? {
        guard let d = raw as? [String: Any], let arr = d["swatches"] as? [[String: Any]] else { return nil }
        let swatches: [PointColorSwatch] = arr.prefix(8).compactMap { sw in
            guard let sh = AgentV25ParameterMapper.numericValue(sw["src_hue"] ?? sw["srcHue"] as Any),
                  let ss = AgentV25ParameterMapper.numericValue(sw["src_saturation"] ?? sw["srcSaturation"] as Any),
                  let sl = AgentV25ParameterMapper.numericValue(sw["src_luminance"] ?? sw["srcLuminance"] as Any) else {
                return nil
            }
            return PointColorSwatch(
                srcHue: wrapHue(sh),
                srcSaturation: clamp(ss, 0, 1),
                srcLuminance: clamp(sl, 0, 1),
                hueShift: clamp(AgentV25ParameterMapper.numericValue(sw["hue_shift"] ?? sw["hueShift"] as Any) ?? 0, -100, 100),
                saturationShift: clamp(AgentV25ParameterMapper.numericValue(sw["saturation_shift"] ?? sw["saturationShift"] as Any) ?? 0, -100, 100),
                luminanceShift: clamp(AgentV25ParameterMapper.numericValue(sw["luminance_shift"] ?? sw["luminanceShift"] as Any) ?? 0, -100, 100),
                range: clamp(AgentV25ParameterMapper.numericValue(sw["range"] as Any) ?? 50, 0, 100),
                hueRange: clamp(AgentV25ParameterMapper.numericValue(sw["hue_range"] ?? sw["hueRange"] as Any) ?? 50, 0, 100),
                satRange: clamp(AgentV25ParameterMapper.numericValue(sw["sat_range"] ?? sw["satRange"] as Any) ?? 50, 0, 100),
                lumRange: clamp(AgentV25ParameterMapper.numericValue(sw["lum_range"] ?? sw["lumRange"] as Any) ?? 50, 0, 100),
                variance: clamp(AgentV25ParameterMapper.numericValue(sw["variance"] as Any) ?? 0, -100, 100),
                enabled: AgentV25ParameterMapper.boolValue(sw["enabled"] as Any) ?? true
            )
        }
        let pc = PointColorSettings(swatches: swatches)
        return pc.isValid ? pc : nil
    }

    private static func parseSelectiveColorSettings(_ raw: Any) -> SelectiveColorSettings? {
        guard let d = raw as? [String: Any] else { return nil }
        let method = SelectiveColorMethod(rawValue: (d["method"] as? String) ?? "relative") ?? .relative
        let bDict = (d["bands"] as? [String: Any]) ?? d
        func band(_ key: String) -> SelectiveColorBand {
            guard let b = bDict[key] as? [String: Any] else { return .init() }
            return SelectiveColorBand(
                cyan: clamp(AgentV25ParameterMapper.numericValue(b["cyan"] as Any) ?? 0, -100, 100),
                magenta: clamp(AgentV25ParameterMapper.numericValue(b["magenta"] as Any) ?? 0, -100, 100),
                yellow: clamp(AgentV25ParameterMapper.numericValue(b["yellow"] as Any) ?? 0, -100, 100),
                black: clamp(AgentV25ParameterMapper.numericValue(b["black"] as Any) ?? 0, -100, 100)
            )
        }
        return SelectiveColorSettings(
            method: method,
            bands: SelectiveColorBands(
                reds: band("reds"), yellows: band("yellows"), greens: band("greens"),
                cyans: band("cyans"), blues: band("blues"), magentas: band("magentas"),
                whites: band("whites"), neutrals: band("neutrals"), blacks: band("blacks")
            )
        )
    }

    private static func parseBwMixerWeights(_ raw: Any) -> (weights: BwMixerChannelWeights, clamped: Bool)? {
        guard let d = raw as? [String: Any] else { return nil }
        var clamped = false
        func ch(_ k: String) -> Double {
            guard let v = AgentV25ParameterMapper.numericValue(d[k] as Any) else { return 0 }
            let c = clamp(v, -100, 100)
            if c != v { clamped = true }
            return c
        }
        return (BwMixerChannelWeights(
            red: ch("red"), orange: ch("orange"), yellow: ch("yellow"), green: ch("green"),
            aqua: ch("aqua"), blue: ch("blue"), purple: ch("purple"), magenta: ch("magenta")
        ), clamped)
    }

    static func clamp(_ v: Double, _ lo: Double, _ hi: Double) -> Double {
        guard v.isFinite else { return lo }
        return min(hi, max(lo, v))
    }

    static func wrapHue(_ raw: Double) -> Double {
        guard raw.isFinite else { return 0 }
        let mod = raw.truncatingRemainder(dividingBy: 360.0)
        let norm = mod < 0 ? mod + 360.0 : mod
        return norm >= 360.0 ? 0.0 : norm
    }
}
