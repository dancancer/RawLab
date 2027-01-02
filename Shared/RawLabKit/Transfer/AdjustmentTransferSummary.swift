import Foundation

public struct AdjustmentTransferSummary {
    public struct Group: Identifiable {
        public let id: String
        public let fields: [AdjustmentTransferField]
        public init(id: String, fields: [AdjustmentTransferField]) {
            self.id = id; self.fields = fields
        }
    }

    public let payload: AdjustmentTransferPayload
    /// 没有 Analog 引擎的构建不展示物理柔光镜/胶片显影（已保存的预设里即使带有也隐藏）。
    public let analogAvailable: Bool
    private let locale: Locale
    private let text: (String) -> String

    public init(payload: AdjustmentTransferPayload, analogAvailable: Bool = true,
         locale: Locale = L10n.locale,
         text: @escaping (String) -> String = { L10n.text($0) }) {
        self.payload = payload
        self.analogAvailable = analogAvailable
        self.locale = locale
        self.text = text
    }

    private var visibleFields: Set<AdjustmentTransferField> {
        analogAvailable ? payload.fields : payload.fields.subtracting(AdjustmentTransferField.analogFields)
    }

    public var groups: [Group] {
        ["looks", "light", "color", "effects", "detail", "geometry"].compactMap { group in
            let fields = AdjustmentTransferField.allCases.filter {
                $0.group == group && visibleFields.contains($0)
            }
            return fields.isEmpty ? nil : Group(id: group, fields: fields)
        }
    }

    public var fieldCount: Int { visibleFields.count }

    public var count: Int {
        fieldCount + (payload.localMasks != nil ? 1 : 0) + (payload.spotHeal != nil ? 1 : 0) + (payload.captureSharpening != nil ? 1 : 0)
    }

    public var includesGeometry: Bool { visibleFields.contains { $0.group == "geometry" } }
    public var includesLocalMasks: Bool { payload.localMasks != nil }
    public var includesSpotHeal: Bool { payload.spotHeal != nil }
    public var includesCaptureSharpening: Bool { payload.captureSharpening != nil }
    public var localMaskLayerCount: Int? { payload.localMasks?.layers.count }
    public var spotHealItemCount: Int? { payload.spotHeal?.items.count }

    public var captureSharpeningText: String? {
        guard let cs = payload.captureSharpening else { return nil }
        if !cs.enabled { return text("停用") }
        let radiusText = cs.radiusMode == .auto ? text("自动") : number(cs.radius, minimumFractionDigits: 2) + " px"
        var parts = [radiusText]
        if cs.thresholdMode == .manual {
            parts.append(text("阈值") + " " + number(cs.threshold))
        }
        if cs.hasFineAdjustmentsModified {
            parts.append("\(cs.iterations)×")
        }
        return parts.joined(separator: " · ")
    }

    public var localMasksText: String? {
        guard let masks = payload.localMasks else { return nil }
        let isZh = locale.identifier.hasPrefix("zh")
        if masks.layers.isEmpty {
            let noneKey = "无"
            let localized = text(noneKey)
            return localized != noneKey ? localized : (isZh ? noneKey : "None")
        }
        let key = "%d 个图层"
        let localized = text(key)
        if localized != key || isZh {
            return String(format: localized, locale: locale, masks.layers.count)
        }
        return masks.layers.count == 1 ? "1 layer" : "\(masks.layers.count) layers"
    }

    public var spotHealText: String? {
        guard let heal = payload.spotHeal else { return nil }
        let isZh = locale.identifier.hasPrefix("zh")
        if heal.items.isEmpty {
            let noneKey = "无"
            let localized = text(noneKey)
            return localized != noneKey ? localized : (isZh ? noneKey : "None")
        }
        let key = "%d 处"
        let localized = text(key)
        if localized != key || isZh {
            return String(format: localized, locale: locale, heal.items.count)
        }
        return heal.items.count == 1 ? "1 spot" : "\(heal.items.count) spots"
    }

    public var recipeNote: String? {
        guard let recipe = payload.source.recipe else { return nil }
        let strength = number(recipe.strength * 100) + "%"
        return format("以下为配方逻辑值；强度为 %@。部分范围会按此强度换算。", strength)
    }

    public func valueText(for field: AdjustmentTransferField,
                   lookName: (String, String) -> String?) -> String {
        guard let value = payload[field] else { return "" }

        switch field {
        case .look: return lookText(value, lookName: lookName)
        case .hdrLook:
            guard let look = value.hdrLookSettings, let name = look.name else { return text("中性") }
            return name + " · " + percent(look.strength, signed: false)
        case .hdrCameraDevelopment:
            guard let camera = value.hdrCameraDevelopment else { return "" }
            let whiteBalance = camera.whiteBalance == .asShot ? text("相机白平衡（按目标照片）")
                : number(camera.temperature) + " K · " + text("色调") + " " + number(camera.tint, signed: true)
            let exposure = text(camera.exposureReference == .metadata ? "场景" : "传感器基准")
            let denoise = camera.fbddLevel == 0 ? text("关闭") : "FBDD \(camera.fbddLevel)"
            return [whiteBalance, exposure, denoise].joined(separator: " · ")
        case .strength: return number((value.number ?? 0) * 100) + "%"
        case .opticalDiffusion:
            guard value != .null, let diff = value.opticalDiffusionSettings, diff.enabled else { return text("停用") }
            return diff.family + " · " + diff.preset + " · " + percent(diff.intensity, signed: false)
        case .filmEmulsion:
            guard value != .null, let film = value.filmEmulsionSettings, film.enabled else { return text("停用") }
            return film.stock + " · " + film.format.rawValue + " · " + percent(film.strength, signed: false)
        case .exposure, .hdrSDRExposure: return number(value.number ?? 0, minimumFractionDigits: 2, signed: true) + " EV"
        case .hdrPeakLimit:
            return value.number == 0 ? text("不限") : number(value.number ?? 0, signed: true) + " EV"
        case .exposureMode:
            switch value.string {
            case "scene": return text("场景")
            case "preview": return text("匹配内嵌预览（旧版）")
            case "preview_display": return text("匹配内嵌预览")
            case "sensor": return text("传感器基准")
            default: return value.string ?? ""
            }
        case .contrast: return percent((value.number ?? 1) - 1, signed: true)
        case .highlights: return percent(-(value.number ?? 0), signed: true)
        case .shadows, .sCurve: return percent(value.number ?? 0, signed: true)
        case .blackPoint, .whitePoint, .vibrance, .clarity, .dehaze, .texture, .hdrSDRContrast, .hdrSDRSaturation:
            return number(value.number ?? 0, signed: true) + "%"
        case .saturation: return percent((value.number ?? 1) - 1, signed: true)
        case .hdrTemperature:
            return number(value.number ?? 0) + " K（" + text("相对白平衡") + "）"
        case .hdrTint:
            return number(value.number ?? 0, signed: true) + "（" + text("相对白平衡") + "）"
        case .whiteBalanceMode: return whiteBalanceModeText(value.string)
        case .temperature:
            if usesDisplayV5RelativeWbSummary {
                return displayV5RelativeTemperatureValue(value)
            }
            return whiteBalanceValue(value, unit: " K")
        case .tint:
            if usesDisplayV5RelativeWbSummary {
                return displayV5RelativeTintValue(value)
            }
            return whiteBalanceValue(value, unit: "", signed: true)
        case .curve: return curveText(value)
        case .curveApplyToLuminosity, .bwEnabled, .sharpeningLuminanceV2: return text((value.boolean ?? false) ? "开启" : "停用")
        case .curveParametric: return parametricCurveText(value)
        case .gradingShadows, .gradingMidtones, .gradingHighlights, .gradingGlobal: return gradingText(value)
        case .gradingBlending: return number(value.number ?? 50) + "%"
        case .gradingBalance: return number(value.number ?? 0, signed: true)
        case .calibrationShadowTint, .calibrationRedHue, .calibrationRedSaturation,
             .calibrationGreenHue, .calibrationGreenSaturation,
             .calibrationBlueHue, .calibrationBlueSaturation, .halationHue:
            return number(value.number ?? 0, signed: true)
        case .pointColor:
            let count = value.pointColorSettings?.swatches.count ?? 0
            return count == 0 ? text("停用") : number(Double(count)) + " " + text("色板")
        case .selectiveColor:
            let method = value.selectiveColorSettings?.method == .absolute ? "绝对" : "相对"
            return text(method)
        case .bwMixer:
            let nonZero = value.bwMixerWeights?.allChannels.filter { $0.1 != 0 }.count ?? 0
            return nonZero == 0 ? text("停用") : number(Double(nonZero))
        case .vignetteAmount, .vignetteRoundness:
            return number(value.number ?? 0, signed: true)
        case .perspectiveHorizontal, .perspectiveVertical:
            return number((value.number ?? 0) * 100, signed: true)
        case .vignetteMidpoint, .vignetteFeather, .vignetteHighlights,
             .grainAmount, .grainSize, .grainRoughness, .rawDenoise, .postRGBDenoise,
             .lensDefringePurpleAmount, .lensDefringePurpleHue,
             .lensDefringeGreenAmount, .lensDefringeGreenHue:
            return number(value.number ?? 0)
        case .sharpeningRadius: return number(value.number ?? 1.0) + " px"
        case .sharpeningDetail, .sharpeningMasking,
             .halationAmount, .halationThreshold, .halationRadius,
             .bloomAmount, .bloomThreshold, .bloomRadius:
            return number(value.number ?? 0) + "%"
        case .grainToneCurve:
            return text(value.string == "negative_asymmetric" ? "负片非对称" : "传统曲线")
        case .grainFormatPreset:
            switch value.string {
            case "135": return text("135 胶片")
            case "120": return text("120 中画幅")
            default: return text("自定义")
            }
        case .chromaDenoise: return chromaDenoiseText(value)
        case .waveletDenoise: return waveletText(value)
        case .sharpening: return percent(value.number ?? 0, signed: false)
        case .cropX, .cropY, .cropWidth, .cropHeight: return number((value.number ?? 0) * 100) + "%"
        case .quarterTurns: return number((value.number ?? 0) * 90) + "°"
        case .flipHorizontal, .flipVertical, .lensDistortion, .lensTCA, .lensVignetting, .lensAutoCrop:
            return text((value.boolean ?? false) ? "开启" : "停用")
        case .straighten: return number(value.number ?? 0, signed: true) + "°"
        case .lensProfile:
            if value == .null { return text("自动（按目标照片）") }
            if value.string == "__rawlab_manual_selection_required__" { return text("待选择的镜头配置") }
            return value.string ?? ""
        case .hslHueRed, .hslHueOrange, .hslHueYellow, .hslHueGreen,
             .hslHueAqua, .hslHueBlue, .hslHuePurple, .hslHueMagenta,
             .hslSaturationRed, .hslSaturationOrange, .hslSaturationYellow,
             .hslSaturationGreen, .hslSaturationAqua, .hslSaturationBlue,
             .hslSaturationPurple, .hslSaturationMagenta,
             .hslLightnessRed, .hslLightnessOrange, .hslLightnessYellow,
             .hslLightnessGreen, .hslLightnessAqua, .hslLightnessBlue,
             .hslLightnessPurple, .hslLightnessMagenta:
            return number(value.number ?? 0, signed: true)
        }
    }

    private func lookText(_ value: AdjustmentTransferValue,
                          lookName: (String, String) -> String?) -> String {
        guard let object = value.object, let kind = object["kind"]?.string else { return "" }
        guard kind != "neutral" else { return text("中性") }
        guard let id = object["id"]?.string else { return kind }
        let type = lookKind(kind)
        if let name = lookName(kind, id), !name.isEmpty {
            return type + " · " + name
        }
        return type + " · " + id + " · " + text("外观不可用。")
    }

    private func lookKind(_ kind: String) -> String {
        switch kind {
        case "builtin": return text("内置")
        case "managed": return text("已保存")
        case "recipe": return text("配方")
        case "recipe_lut": return text("配方 LUT")
        default: return kind
        }
    }

    private func whiteBalanceModeText(_ mode: String?) -> String {
        switch mode {
        case "camera": return text("相机白平衡（按目标照片）")
        case "temperature": return text("自定义")
        case "relative": return text("相对白平衡")
        case "none": return text("不适用")
        default: return mode ?? ""
        }
    }

    private var usesDisplayV5RelativeWbSummary: Bool {
        payload[.whiteBalanceMode]?.string == "relative"
            && DisplayV5RelativeWhiteBalance.usesRelativeSlider(
                isRaw: payload.source.isRaw,
                isHDREditing: payload.source.isHDR,
                processingVersion: payload.source.processingVersion
            )
    }

    private func displayV5RelativeTemperatureValue(_ value: AdjustmentTransferValue) -> String {
        if value == .null {
            return text("不适用")
        }
        guard let kelvin = value.number else { return "" }
        let slider = DisplayV5RelativeWhiteBalance.sliderFromKelvin(kelvin)
        return number(slider.rounded(), signed: true)
    }

    private func displayV5RelativeTintValue(_ value: AdjustmentTransferValue) -> String {
        if value == .null {
            return text("不适用")
        }
        guard let tint = value.number else { return "" }
        return number(DisplayV5RelativeWhiteBalance.clampedTint(tint), signed: true)
    }

    private func whiteBalanceValue(_ value: AdjustmentTransferValue,
                                   unit: String,
                                   signed: Bool = false) -> String {
        if value == .null {
            return payload[.whiteBalanceMode]?.string == "camera"
                ? text("相机白平衡（按目标照片）")
                : text("不适用")
        }
        guard let value = value.number else { return "" }
        return number(value, signed: signed) + unit
    }

    private func curveText(_ value: AdjustmentTransferValue) -> String {
        guard let curve = value.curve else { return text("无效的曲线参数") }
        func describe(_ shape: ToneCurveShape) -> String {
            guard shape.mode == .custom else { return text("S 曲线") }
            let title = format("多点曲线（%d 个控制点）", shape.points.count)
            let points = shape.points.map {
                number($0.x, minimumFractionDigits: 2) + " → " + number($0.y, minimumFractionDigits: 2)
            }.joined(separator: " · ")
            return title + "：" + points
        }
        var parts = [describe(curve.master)]
        if let refineSummary = curve.curveRefineSaturationSummary(text: text) {
            parts[0] += " · " + refineSummary
        }
        for channel in ToneCurveChannel.allCases where channel != .rgb && curve.shape(channel).mode == .custom {
            parts.append(channel.shortLabel + " · " + describe(curve.shape(channel)))
        }
        return parts.joined(separator: "\n")
    }

    private func parametricCurveText(_ value: AdjustmentTransferValue) -> String {
        guard let parametric = value.parametricCurve else { return text("无效的曲线参数") }
        return [
            text("高光") + " " + number(parametric.highlights, signed: true),
            text("亮部") + " " + number(parametric.lights, signed: true),
            text("暗部") + " " + number(parametric.darks, signed: true),
            text("阴影") + " " + number(parametric.shadows, signed: true),
        ].joined(separator: " · ")
    }

    private func gradingText(_ value: AdjustmentTransferValue) -> String {
        guard let wheel = value.gradingWheel else {
            return text("无效的颜色分级参数")
        }
        var summary = text("色相") + " " + number(wheel.hue) + "° · " +
            text("饱和度") + " " + number(wheel.saturation) + "%"
        if wheel.luminance != 0.0 {
            summary += " · " + text("明亮度") + " " + number(wheel.luminance, signed: true)
        }
        return summary
    }

    private func chromaDenoiseText(_ value: AdjustmentTransferValue) -> String {
        if value == .null { return text("默认降噪设置") }
        guard let mode = value.number else { return "" }
        switch Int(mode) {
        case 0: return text("停用")
        case 1: return text("细节优先")
        case 2: return text("去噪优先")
        default: return number(mode)
        }
    }

    private func waveletText(_ value: AdjustmentTransferValue) -> String {
        guard let object = value.object,
              let enabled = object["enabled"]?.boolean,
              let luma = object["luma"]?.number,
              let chroma = object["chroma"]?.number,
              let coarse = object["coarse"]?.number,
              let preset = object["preset"]?.string else {
            return value == .null ? text("默认降噪设置") : text("无效的降噪参数")
        }
        let presetText: String
        if WaveletDenoiseSettings.isLightPreset(luma: luma, chroma: chroma, coarse: coarse) {
            presetText = text("轻微")
        } else {
            switch preset {
            case "detail": presetText = text("细节优先")
            case "clean": presetText = text("去噪优先")
            case "custom": presetText = text("自定义")
            default: presetText = preset
            }
        }
        return text(enabled ? "开启" : "停用") + " · " +
            text("亮度降噪") + " " + number(luma) + " · " +
            text("色彩降噪") + " " + number(chroma) + " · " +
            text("粗色斑抑制") + " " + number(coarse) + " · " + presetText
    }

    private func percent(_ value: Double, signed: Bool) -> String {
        number(value * 100, signed: signed) + "%"
    }

    private func format(_ key: String, _ arguments: CVarArg...) -> String {
        let localized = text(key)
        return String(format: localized, locale: locale, arguments: arguments)
    }

    private func number(_ value: Double,
                        minimumFractionDigits: Int = 0,
                        signed: Bool = false) -> String {
        let formatter = NumberFormatter()
        formatter.locale = locale
        formatter.numberStyle = .decimal
        formatter.usesGroupingSeparator = false
        formatter.minimumFractionDigits = minimumFractionDigits
        formatter.maximumFractionDigits = max(2, minimumFractionDigits)
        formatter.roundingMode = .halfUp
        let threshold = minimumFractionDigits > 0
            ? pow(10, Double(-minimumFractionDigits - 1))
            : 0.0000001
        let normalized = abs(value) < threshold ? 0 : value
        let string = formatter.string(from: NSNumber(value: normalized)) ?? String(normalized)
        return signed && normalized > 0 ? "+" + string : string
    }
}
