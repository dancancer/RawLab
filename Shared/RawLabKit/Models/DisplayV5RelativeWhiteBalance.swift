import Foundation

/// Single Swift source of truth for BasicV5 display-input (-100..100) relative white balance UI scale.
/// Storage and wire protocols always keep Kelvin; only UI display/input uses this scale when active.
public enum DisplayV5RelativeWhiteBalance {
    public static var zeroKelvin: Double { AdjustmentFieldSpec.SubFields.DisplayV5RelativeWb.zeroKelvin }
    public static var miredPerUnit: Double { AdjustmentFieldSpec.SubFields.DisplayV5RelativeWb.miredPerUnit }
    public static var sliderMin: Double { AdjustmentFieldSpec.SubFields.DisplayV5RelativeWb.sliderMin }
    public static var sliderMax: Double { AdjustmentFieldSpec.SubFields.DisplayV5RelativeWb.sliderMax }
    public static var sliderRange: ClosedRange<Double> { AdjustmentFieldSpec.SubFields.DisplayV5RelativeWb.sliderRange }
    public static var tintRange: ClosedRange<Double> { sliderRange }
    public static let minProcessingVersion: Int = ProcessingIdentity.v5.version

    public static func usesRelativeSlider(isRaw: Bool, isHDREditing: Bool, processingVersion: Int) -> Bool {
        !isRaw && !isHDREditing && processingVersion >= minProcessingVersion
    }

    public static func usesRelativeSlider(settings: Adjustments, isRaw: Bool) -> Bool {
        usesRelativeSlider(isRaw: isRaw, isHDREditing: settings.isHDREditing, processingVersion: settings.processing.version)
    }

    public static func sliderFromKelvin(_ kelvin: Double) -> Double {
        guard kelvin.isFinite, kelvin > 0 else { return 0 }
        if kelvin == zeroKelvin { return 0 }
        let u = (1_000_000.0 / zeroKelvin - 1_000_000.0 / kelvin) / miredPerUnit
        let clamped = min(sliderMax, max(sliderMin, u))
        return abs(clamped) < 1e-9 ? 0 : clamped
    }

    public static func kelvinFromSlider(_ slider: Double) -> Double {
        guard slider.isFinite, slider != 0 else { return zeroKelvin }
        let u = min(sliderMax, max(sliderMin, slider))
        if u == 0 { return zeroKelvin }
        return 1_000_000.0 / (1_000_000.0 / zeroKelvin - miredPerUnit * u)
    }

    public static func clampedTint(_ tint: Double) -> Double {
        guard tint.isFinite else { return 0 }
        let clamped = min(sliderMax, max(sliderMin, tint))
        return clamped == 0 ? 0 : clamped
    }

    public static func formattedSlider(_ slider: Double, locale: Locale = Locale(identifier: "en_US_POSIX")) -> String {
        let clamped = min(sliderMax, max(sliderMin, slider.isFinite ? slider : 0))
        let rounded = clamped.rounded()
        let clean = rounded == 0 ? 0 : rounded
        return String(format: clean > 0 ? "+%.0f" : "%.0f", locale: locale, clean)
    }

    public static func makeTemperatureSpec(title: String) -> AdjustmentSpec {
        AdjustmentSpec(
            title: title,
            keyPath: \.temperature,
            range: Adjustments.temperatureRange,
            defaultValue: zeroKelvin,
            step: 1,
            unit: "",
            displayRange: sliderRange,
            displayDefault: 0,
            displayScale: 1,
            decimals: 0,
            reciprocalScale: false,
            displayValue: sliderFromKelvin,
            modelValue: kelvinFromSlider
        )
    }

    public static func makeTintSpec(title: String) -> AdjustmentSpec {
        AdjustmentSpec(
            title: title,
            keyPath: \.tint,
            range: tintRange,
            defaultValue: 0,
            step: 0.1,
            unit: "",
            displayRange: tintRange,
            displayDefault: 0,
            displayScale: 1,
            decimals: 1,
            reciprocalScale: false,
            displayValue: clampedTint,
            modelValue: clampedTint
        )
    }

    public static func ringProgress(temperature: Double, tint: Double) -> Double {
        let t = sliderFromKelvin(temperature) / sliderMax
        let n = clampedTint(tint) / sliderMax
        return abs(t) >= abs(n) ? t : n
    }

    public static func rasterAdjustmentProgress(_ adjustment: AdjustmentKind, in settings: Adjustments) -> Double {
        guard usesRelativeSlider(settings: settings, isRaw: false) else { return 0 }
        return adjustment == .temperature
            ? ringProgress(temperature: settings.temperature, tint: settings.tint)
            : clampedTint(settings.tint) / sliderMax
    }

    public static func accessibilityLabel(for adjustment: AdjustmentKind, in settings: Adjustments, isRaw: Bool, locale: Locale = L10n.locale) -> String {
        if usesRelativeSlider(settings: settings, isRaw: isRaw) {
            if adjustment == .temperature { return formattedSlider(sliderFromKelvin(settings.temperature), locale: locale) }
            if adjustment == .tint { return formattedSlider(clampedTint(settings.tint), locale: locale) }
        }
        return adjustment.valueLabel(for: adjustment.value(from: settings))
    }
}
