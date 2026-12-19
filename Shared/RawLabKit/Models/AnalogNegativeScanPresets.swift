import Foundation

public enum AnalogNegativeScanPreset: String, CaseIterable, Identifiable, Sendable {
    case neutralDirect = "neutral_direct"
    case autoWbDirect = "auto_wb_direct"
    case exposurePlus07 = "exposure_plus_07"
    case contrast125 = "contrast_125"
    case cyan050AutoWbOff = "cyan_050_auto_wb_off"
    case cyan050AutoWbOn = "cyan_050_auto_wb_on"
    case red670nm = "red_670nm"
    case wideband80nm = "wideband_80nm"

    public static let customID = "custom"
    public static let customTitleKey = "自定义"
    public static let defaultMatchTolerance = 1e-4

    public var id: String { rawValue }

    public var titleKey: String {
        switch self {
        case .neutralDirect: return "标准中性直扫"
        case .autoWbDirect: return "自动白平衡直扫"
        case .exposurePlus07: return "曝光 +0.7 EV"
        case .contrast125: return "反差 1.25"
        case .cyan050AutoWbOff: return "青色 +0.50（关自动白平衡）"
        case .cyan050AutoWbOn: return "青色 +0.50（开自动白平衡）"
        case .red670nm: return "红光 670nm"
        case .wideband80nm: return "宽带 80nm"
        }
    }

    public var settings: AnalogNegativeScanSettings {
        switch self {
        case .neutralDirect:
            return AnalogNegativeScanSettings()
        case .autoWbDirect:
            return AnalogNegativeScanSettings(autoWb: .smallerCast)
        case .exposurePlus07:
            return AnalogNegativeScanSettings(exposureEV: 0.7)
        case .contrast125:
            return AnalogNegativeScanSettings(contrast: 1.25)
        case .cyan050AutoWbOff:
            return AnalogNegativeScanSettings(autoWb: .off, cyan: 0.50)
        case .cyan050AutoWbOn:
            return AnalogNegativeScanSettings(autoWb: .smallerCast, cyan: 0.50)
        case .red670nm:
            return AnalogNegativeScanSettings(redNm: 670.0)
        case .wideband80nm:
            return AnalogNegativeScanSettings(bandwidthNm: 80.0)
        }
    }

    public func matches(_ value: AnalogNegativeScanSettings, tolerance: Double = defaultMatchTolerance) -> Bool {
        let p = settings
        return value.autoWb == p.autoWb
            && abs(value.redNm - p.redNm) <= tolerance
            && abs(value.greenNm - p.greenNm) <= tolerance
            && abs(value.blueNm - p.blueNm) <= tolerance
            && abs(value.bandwidthNm - p.bandwidthNm) <= tolerance
            && abs(value.exposureEV - p.exposureEV) <= tolerance
            && abs(value.contrast - p.contrast) <= tolerance
            && abs(value.cyan - p.cyan) <= tolerance
            && abs(value.magenta - p.magenta) <= tolerance
            && abs(value.yellow - p.yellow) <= tolerance
    }

    public static func matching(_ value: AnalogNegativeScanSettings, tolerance: Double = defaultMatchTolerance) -> AnalogNegativeScanPreset? {
        allCases.first { $0.matches(value, tolerance: tolerance) }
    }

    public static func selectionID(for value: AnalogNegativeScanSettings, tolerance: Double = defaultMatchTolerance) -> String {
        matching(value, tolerance: tolerance)?.id ?? customID
    }
}
