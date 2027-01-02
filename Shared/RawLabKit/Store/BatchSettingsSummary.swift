import Foundation

public struct BatchSettingRow: Equatable, Sendable {
    public let title: String
    public let value: String

    public init(title: String, value: String) {
        self.title = title
        self.value = value
    }
}

public enum BatchSettingsSummary {
    public static func headline(_ settings: RawSettings, isRaw: Bool) -> [BatchSettingRow] {
        if settings.isHDREditing {
            return [row("HDR 编辑", L10n.text("开启")),
                    BatchSettingRow(title: AdjustmentKind.exposure.title, value: AdjustmentKind.exposure.displayValue(settings.hdr!.exposure)),
                    row("白平衡", L10n.text("相对白平衡"))]
        }
        return [
            BatchSettingRow(title: AdjustmentKind.exposure.title,
                            value: AdjustmentKind.exposure.displayValue(settings.exposure)),
            row("曝光基准", settings.exposureMode.title),
            BatchSettingRow(title: "HSL", value: L10n.text(settings.hslSettings.isIdentity ? "未调整" : "已调整")),
            row("白平衡", L10n.text(!isRaw ? "相对白平衡" : (settings.whiteBalanceMode == .camera ? "拍摄时设置" : "自定义")))
        ]
    }

    public static func details(_ settings: RawSettings, isRaw: Bool) -> [BatchSettingRow] {
        if settings.isHDREditing {
            return [AdjustmentKind.highlights, .shadows, .contrast, .saturation, .temperature, .tint].map {
                BatchSettingRow(title: $0.title, value: $0.displayValue($0.value(from: settings)))
            } + geometry(settings.geometrySettings)
        }
        let scalars: [AdjustmentKind] = [.strength, .highlights, .shadows, .contrast, .toneCurve, .blackPoint, .whitePoint, .saturation, .vibrance, .sharpening, .clarity, .dehaze, .texture]
        let tools = scalars.filter { (settings.curveSettings.mode == .legacy && settings.curveSettings.algorithm != .huePreserving) || $0 != .toneCurve }.map {
            BatchSettingRow(title: $0 == .toneCurve ? L10n.text("S 曲线") : $0.title, value: $0.displayValue($0.value(from: settings)))
        }
        let refineSuffix = settings.curveSettings.curveRefineSaturationSummary().map { " · \($0)" } ?? ""
        let curve = settings.curveSettings.isDefault ? [] :
            [row("曲线", L10n.format("多点曲线（%d 个控制点）", settings.curveSettings.labeledPoints.count) + refineSuffix)] +
            settings.curveSettings.labeledPoints.enumerated().map { index, point in
                BatchSettingRow(title: point.channel.shortLabel + " · " + L10n.format("控制点 %d", index + 1), value: String(format: "%.2f → %.2f", locale: L10n.locale, point.point.x, point.point.y))
            }
        let grading = ColorGradingZone.allCases.map { zone in
            BatchSettingRow(title: L10n.text("颜色分级") + " · " + zone.title,
                            value: String(format: "%.1f° · %.1f%%", locale: L10n.locale, settings.gradingSettings[zone].hue, settings.gradingSettings[zone].saturation))
        }
        return tools + curve + grading + hsl(settings.hslSettings) + geometry(settings.geometrySettings) + whiteBalance(settings, isRaw: isRaw) + denoise(settings.denoise)
            + effects.map { row($0.key, effectValue(settings.effectSettings, $0.parameter)) } + lens(settings.lensSettings)
    }

    private static func hsl(_ settings: HSLSettings) -> [BatchSettingRow] {
        (0..<8).flatMap { channel in
            HSLAxis.allCases.map { axis in
                BatchSettingRow(title: "HSL · " + L10n.text(HSLSettings.channelNames[channel]) + " · " + axis.title,
                                value: String(format: "%+.1f", locale: L10n.locale, settings.value(axis, channel: channel)))
            }
        }
    }

    private static func geometry(_ value: GeometrySettings) -> [BatchSettingRow] {
        [row("裁切区域", String(format: "%.2f, %.2f · %.2f × %.2f", locale: L10n.locale,
                               value.cropX, value.cropY, value.cropWidth, value.cropHeight)),
         row("旋转", "\(value.quarterTurns * 90)°"), row("水平翻转", onOff(value.flipHorizontal)),
         row("垂直翻转", onOff(value.flipVertical)), row("拉直", String(format: "%.2f°", locale: L10n.locale, value.straightenDegrees)),
         row("水平透视", String(format: "%+.2f", locale: L10n.locale, value.perspectiveHorizontal)),
         row("垂直透视", String(format: "%+.2f", locale: L10n.locale, value.perspectiveVertical))]
    }

    private static func whiteBalance(_ settings: RawSettings, isRaw: Bool) -> [BatchSettingRow] {
        let recipe = settings.hasLegacyRecipeTint
        if !isRaw {
            if DisplayV5RelativeWhiteBalance.usesRelativeSlider(settings: settings, isRaw: false) {
                let temp = DisplayV5RelativeWhiteBalance.formattedSlider(
                    DisplayV5RelativeWhiteBalance.sliderFromKelvin(settings.temperature), locale: L10n.locale)
                let tint = DisplayV5RelativeWhiteBalance.formattedSlider(
                    DisplayV5RelativeWhiteBalance.clampedTint(settings.tint), locale: L10n.locale)
                return [row("色温", temp), row(recipe ? "色调偏移" : "色调", tint)]
            }
            return [
                row("色温", AdjustmentKind.temperature.displayValue(settings.temperature)),
                row(recipe ? "色调偏移" : "色调", AdjustmentKind.tint.formatted(settings.tint))
            ]
        }
        let perPhoto = settings.whiteBalanceMode == .camera
        return [
            row("色温", perPhoto ? L10n.text("按每张照片") : AdjustmentKind.temperature.displayValue(settings.temperature)),
            row(recipe ? "色调偏移" : "色调",
                perPhoto && !recipe ? L10n.text("按每张照片") : AdjustmentKind.tint.formatted(settings.tint))
        ]
    }

    private static func denoise(_ denoise: RawDenoiseSettings) -> [BatchSettingRow] {
        [
            row("降噪", onOff(denoise.enabled)),
            row("亮度降噪", integer(denoise.luma)),
            row("色彩降噪", integer(denoise.chroma)),
            row("粗色斑抑制", integer(denoise.coarse))
        ]
    }

    private static let effects: [(key: String, parameter: PhotoEffectParameter)] = [
        ("暗角强度", .vignetteAmount), ("暗角中点", .vignetteMidpoint), ("暗角圆度", .vignetteRoundness),
        ("暗角羽化", .vignetteFeather), ("暗角高光保护", .vignetteHighlights),
        ("颗粒强度", .grainAmount), ("颗粒大小", .grainSize), ("颗粒粗糙度", .grainRoughness)
    ]

    private static func effectValue(_ effects: PhotoEffectsSettings, _ parameter: PhotoEffectParameter) -> String {
        let value = effects[keyPath: parameter.keyPath]
        let signed = value != 0 && parameter.range.lowerBound < 0
        return String(format: signed ? "%+.0f" : "%.0f", locale: L10n.locale, value)
    }

    private static func lens(_ lens: LensCorrectionSettings) -> [BatchSettingRow] {
        [
            row("镜头匹配", lens.mode == .automatic ? "\(L10n.text("自动")) · \(L10n.text("按每张照片"))" : L10n.text("手动")),
            row("畸变矫正", onOff(lens.distortion)),
            row("横向色差", onOff(lens.tca)),
            row("暗角校正", onOff(lens.vignetting)),
            row("自动裁边", onOff(lens.autoCrop))
        ]
    }

    private static func row(_ key: String, _ value: String) -> BatchSettingRow {
        BatchSettingRow(title: L10n.text(key), value: value)
    }

    private static func integer(_ value: Double) -> String { String(format: "%.0f", locale: L10n.locale, value) }

    private static func onOff(_ on: Bool) -> String { L10n.text(on ? "开启" : "停用") }
}
