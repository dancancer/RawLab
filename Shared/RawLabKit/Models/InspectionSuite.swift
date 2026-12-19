import CoreGraphics
import Foundation

// MARK: - Transient Inspection State (Never persisted to EditState or CanonicalEditRecipe)

public enum InspectionOverlayMode: String, CaseIterable, Identifiable, Sendable {
    case none
    case sketchLuminance
    case warmCoolBW
    case oversaturationHeatmap
    case skinHueAmplification
    case neutralGray50

    public var id: String { rawValue }

    public var titleKey: String {
        switch self {
        case .none: return "关闭观察层"
        case .sketchLuminance: return "素描明度"
        case .warmCoolBW: return "冷暖反差黑白"
        case .oversaturationHeatmap: return "过饱和熔断热力图"
        case .skinHueAmplification: return "肤色色相放大"
        case .neutralGray50: return "50% 中性灰"
        }
    }

    public var isActive: Bool { self != .none }
    public var isNeutralGray50: Bool { self == .neutralGray50 }
}

public struct InspectionColorSample: Equatable, Sendable {
    public let r: UInt8
    public let g: UInt8
    public let b: UInt8
    public let hueDeg: Double
    public let saturationPct: Double
    public let brightnessPct: Double
    public let luminance: Double

    public init(
        r: UInt8,
        g: UInt8,
        b: UInt8,
        hueDeg: Double,
        saturationPct: Double,
        brightnessPct: Double,
        luminance: Double
    ) {
        self.r = r
        self.g = g
        self.b = b
        self.hueDeg = hueDeg
        self.saturationPct = saturationPct
        self.brightnessPct = brightnessPct
        self.luminance = luminance
    }

    public var rgbText: String {
        "\(r) \(g) \(b)"
    }

    public var hsbText: String {
        String(format: "%.0f° %.0f%% %.0f%%", hueDeg, saturationPct, brightnessPct)
    }
}

public struct InspectionAnchor: Identifiable, Equatable, Sendable {
    public static let maxCount = 4

    public let id: UUID
    public var sourcePoint: CGPoint

    public init(id: UUID = UUID(), sourcePoint: CGPoint) {
        self.id = id
        self.sourcePoint = CGPoint(
            x: min(1.0, max(0.0, sourcePoint.x)),
            y: min(1.0, max(0.0, sourcePoint.y))
        )
    }
}

public struct InspectionSessionState: Equatable, Sendable {
    public var monitorEnabled: Bool = false
    public var pinModeEnabled: Bool = false
    public var liveOutputPoint: CGPoint? = nil
    public var anchors: [InspectionAnchor] = []
    public var selectedAnchorID: UUID? = nil
    public var overlay: InspectionOverlayMode = .none
    public var lastNonGrayOverlay: InspectionOverlayMode = .none
    public var focusPointOverlayEnabled: Bool = false

    public init(
        monitorEnabled: Bool = false,
        pinModeEnabled: Bool = false,
        liveOutputPoint: CGPoint? = nil,
        anchors: [InspectionAnchor] = [],
        selectedAnchorID: UUID? = nil,
        overlay: InspectionOverlayMode = .none,
        lastNonGrayOverlay: InspectionOverlayMode = .none,
        focusPointOverlayEnabled: Bool = false
    ) {
        self.monitorEnabled = monitorEnabled
        self.pinModeEnabled = pinModeEnabled
        self.liveOutputPoint = liveOutputPoint
        self.anchors = Array(anchors.prefix(InspectionAnchor.maxCount))
        self.selectedAnchorID = selectedAnchorID
        self.overlay = overlay
        self.lastNonGrayOverlay = lastNonGrayOverlay
        self.focusPointOverlayEnabled = focusPointOverlayEnabled
    }

    public var canPinMore: Bool { anchors.count < InspectionAnchor.maxCount }

    public mutating func selectOverlay(_ mode: InspectionOverlayMode) {
        if mode != .neutralGray50 {
            lastNonGrayOverlay = mode
        }
        overlay = mode
    }

    public mutating func toggleNeutralGray50() {
        if overlay == .neutralGray50 {
            overlay = lastNonGrayOverlay == .neutralGray50 ? .none : lastNonGrayOverlay
        } else {
            lastNonGrayOverlay = overlay
            overlay = .neutralGray50
        }
    }

    @discardableResult
    public mutating func pinAnchor(atSourcePoint point: CGPoint) -> InspectionAnchor? {
        guard canPinMore else { return nil }
        let anchor = InspectionAnchor(sourcePoint: point)
        anchors.append(anchor)
        selectedAnchorID = anchor.id
        return anchor
    }

    public mutating func removeAnchor(id: UUID) {
        anchors.removeAll { $0.id == id }
        if selectedAnchorID == id {
            selectedAnchorID = anchors.last?.id
        }
    }

    public mutating func clearAnchors() {
        anchors.removeAll()
        selectedAnchorID = nil
    }

    public mutating func resetForNewSource() {
        pinModeEnabled = false
        liveOutputPoint = nil
        anchors.removeAll()
        selectedAnchorID = nil
        overlay = .none
        lastNonGrayOverlay = .none
        focusPointOverlayEnabled = false
    }

    @discardableResult
    public mutating func handleEscape() -> Bool {
        if overlay == .neutralGray50 {
            overlay = lastNonGrayOverlay == .neutralGray50 ? .none : lastNonGrayOverlay
            return true
        }
        if overlay != .none {
            overlay = .none
            lastNonGrayOverlay = .none
            return true
        }
        if pinModeEnabled {
            pinModeEnabled = false
            return true
        }
        if monitorEnabled {
            monitorEnabled = false
            liveOutputPoint = nil
            return true
        }
        return false
    }
}

// MARK: - Transient RAW Focus Point Types (Read-only view overlay; never persisted)

public enum FocusPointStatus: String, CaseIterable, Equatable, Sendable {
    case unavailable
    case available
    case manualFocus = "manual_focus"
    case noAfMetadata = "no_af_metadata"
    case unsupportedFormat = "unsupported_format"
    case outsideCrop = "outside_crop"
    case notRaw = "not_raw"

    public var unavailableReasonKey: String? {
        switch self {
        case .available:
            return nil
        case .manualFocus:
            return "对焦点不可用：手动对焦"
        case .noAfMetadata:
            return "对焦点不可用：无对焦元数据"
        case .unsupportedFormat:
            return "对焦点不可用：暂不支持该机型的对焦点格式"
        case .outsideCrop:
            return "对焦点已位于裁切区域外"
        case .notRaw:
            return "仅 RAW 照片支持对焦点显示"
        case .unavailable:
            return "对焦点不可用"
        }
    }
}

public enum FocusPointSource: String, CaseIterable, Equatable, Sendable {
    case none
    case sonyFocusLocation = "sony_focus_location"
    case sonyFlexibleSpot = "sony_flexible_spot"
    case canonAfInfo = "canon_af_info"
    case nikonAfInfo = "nikon_af_info"
    case fujiFocusPixel = "fuji_focus_pixel"
    case olympusAf = "olympus_af"
    case pentaxRicohAf = "pentax_ricoh_af"
    case panasonicAf = "panasonic_af"
    case exifSubjectArea = "exif_subject_area"
}

public enum FocusModeKind: String, CaseIterable, Equatable, Sendable {
    case unknown
    case auto
    case manual
}

public struct FocusPointInfo: Equatable, Sendable {
    public let available: Bool
    public let status: FocusPointStatus
    public let source: FocusPointSource
    public let focusMode: FocusModeKind
    public let orientedSourceWidth: Int
    public let orientedSourceHeight: Int
    public let normX: Double
    public let normY: Double
    public let normWidth: Double
    public let normHeight: Double
    public let hasBox: Bool
    public let exifOrientation: Int
    public let rawFlip: Int

    public init(
        available: Bool = false,
        status: FocusPointStatus = .unavailable,
        source: FocusPointSource = .none,
        focusMode: FocusModeKind = .unknown,
        orientedSourceWidth: Int = 0,
        orientedSourceHeight: Int = 0,
        normX: Double = 0,
        normY: Double = 0,
        normWidth: Double = 0,
        normHeight: Double = 0,
        hasBox: Bool = false,
        exifOrientation: Int = 0,
        rawFlip: Int = 0
    ) {
        self.available = available
        self.status = status
        self.source = source
        self.focusMode = focusMode
        self.orientedSourceWidth = orientedSourceWidth
        self.orientedSourceHeight = orientedSourceHeight
        self.normX = normX
        self.normY = normY
        self.normWidth = normWidth
        self.normHeight = normHeight
        self.hasBox = hasBox
        self.exifOrientation = exifOrientation
        self.rawFlip = rawFlip
    }
}

public struct FocusPointProjection: Equatable, Sendable {
    public let visible: Bool
    public let hasBox: Bool
    public let normX: Double
    public let normY: Double
    public let normWidth: Double
    public let normHeight: Double
    public let outputWidth: Int
    public let outputHeight: Int

    public init(
        visible: Bool = false,
        hasBox: Bool = false,
        normX: Double = 0,
        normY: Double = 0,
        normWidth: Double = 0,
        normHeight: Double = 0,
        outputWidth: Int = 0,
        outputHeight: Int = 0
    ) {
        self.visible = visible
        self.hasBox = hasBox
        self.normX = normX
        self.normY = normY
        self.normWidth = normWidth
        self.normHeight = normHeight
        self.outputWidth = outputWidth
        self.outputHeight = outputHeight
    }

    public var normPoint: CGPoint {
        CGPoint(x: normX, y: normY)
    }

    public var normRect: CGRect? {
        guard hasBox, normWidth > 0, normHeight > 0 else { return nil }
        return CGRect(
            x: normX - normWidth * 0.5,
            y: normY - normHeight * 0.5,
            width: normWidth,
            height: normHeight
        )
    }
}
