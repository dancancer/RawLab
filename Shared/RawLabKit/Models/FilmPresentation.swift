import Foundation

public enum MobileEditorGroupItem: Equatable, Hashable, Identifiable, Sendable {
    case adjustment(EditorAdjustmentGroup)
    case local

    public static var allPossibleCases: [Self] {
        EditorAdjustmentGroup.allCases.map(Self.adjustment) + [.local]
    }

    public var id: String {
        switch self {
        case .adjustment(let group): return group.rawValue
        case .local: return "local"
        }
    }

    public var title: String {
        switch self {
        case .adjustment(let group): return group.title
        case .local: return L10n.text("局部")
        }
    }

    public var adjustmentGroup: EditorAdjustmentGroup? {
        if case .adjustment(let group) = self { return group }
        return nil
    }
}

public enum EditorLayoutPolicy {
    public static func usesSidePanel(width: Double, height: Double, accessibility: Bool) -> Bool {
        !accessibility && width >= 600 && width > height
    }

    public static func sidePanelWidth(totalWidth: Double) -> Double {
        min(336, totalWidth * 0.48)
    }

    public static func parameterPanelHeight(measuredHeight: Double, totalHeight: Double, accessibility: Bool) -> Double {
        let fallback = measuredHeight > 0 ? measuredHeight : 240
        let maxRatio = accessibility ? 0.62 : 0.52
        return min(fallback, max(44, min(totalHeight * maxRatio, totalHeight - 140)))
    }

    /// 曲线面板高度上限：不超出既有面板高度，同时在 iPhone SE 等矮屏为照片留足至少四成高度。
    public static func curvePanelHeightBudget(totalHeight: Double, side: Bool, accessibility: Bool) -> Double {
        if side { return max(220, totalHeight - 50) }
        let base = parameterPanelHeight(measuredHeight: 10_000, totalHeight: totalHeight, accessibility: accessibility)
        guard !accessibility else { return base }
        return min(base, max(180, floor(totalHeight * 0.60 - 58)))
    }

    public static func toolGridColumns(accessibility: Bool) -> Int {
        accessibility ? 3 : 4
    }

    public static func toolGridMinRowHeight(accessibility: Bool) -> Double {
        accessibility ? 68 : 52
    }

    public static func toolGridHeight(side: Bool, accessibility: Bool) -> Double? {
        side ? nil : (accessibility ? 148 : 116)
    }

    public static func toolGridVisibleRows(accessibility: Bool, itemCount: Int) -> Int {
        let columns = toolGridColumns(accessibility: accessibility)
        let totalRows = max(1, Int(ceil(Double(itemCount) / Double(columns))))
        let maxRows = accessibility ? 2 : 3
        return min(maxRows, totalRows)
    }

    public static func toolGridShowsScrollIndicators(side: Bool, accessibility: Bool, itemCount: Int) -> Bool {
        guard !side else { return false }
        let columns = toolGridColumns(accessibility: accessibility)
        let totalRows = max(1, Int(ceil(Double(itemCount) / Double(columns))))
        return totalRows > toolGridVisibleRows(accessibility: accessibility, itemCount: itemCount)
    }

    public static func toolGridHeight(side: Bool, accessibility: Bool, itemCount: Int) -> Double? {
        guard !side else { return nil }
        let rows = toolGridVisibleRows(accessibility: accessibility, itemCount: itemCount)
        switch rows {
        case 1: return accessibility ? 76 : 60
        case 2: return accessibility ? 148 : 116
        default: return accessibility ? 148 : 172
        }
    }

    public static func editorToolHeight(accessibility: Bool, bodyLineHeight: Double, standardHeight: Double) -> Double {
        accessibility ? max(44, bodyLineHeight + 16) : standardHeight
    }

    public static func singleLineGroupNavigationHeight(captionLineHeight: Double) -> Double {
        max(44, ceil(captionLineHeight) + 8)
    }

    public static func scrollsToolsWithParameters(
        width: Double,
        height: Double,
        accessibility: Bool,
        bodyLineHeight: Double,
        groupButtonHeight: Double,
        toolStripHeight: Double
    ) -> Bool {
        guard accessibility && width > height else { return false }
        let actionSpace = max(44, bodyLineHeight + 16) + 16
        let parameterSpace = max(44, bodyLineHeight) + 8
        return height < groupButtonHeight + toolStripHeight + actionSpace + parameterSpace + 24
    }

    public static func mobileEditorGroups(isHDREditing: Bool) -> [EditorAdjustmentGroup] {
        let base: [EditorAdjustmentGroup] = [.looks, .light, .color, .detail, .geometry, .effects]
        return isHDREditing ? base + [.hdrRendition] : base
    }

    public static func mobileEditorGroupItems(isHDREditing: Bool) -> [MobileEditorGroupItem] {
        let base: [MobileEditorGroupItem] = [
            .adjustment(.looks), .adjustment(.light), .adjustment(.color),
            .adjustment(.detail), .adjustment(.geometry), .adjustment(.effects), .local
        ]
        return isHDREditing ? base + [.adjustment(.hdrRendition)] : base
    }

    public static func mobileEditorTools(for group: EditorAdjustmentGroup) -> [EditorToolSelection] {
        switch group {
        case .looks: return [.film, .recipe]
        case .light: return [.adjustment(.exposure), .adjustment(.contrast), .adjustment(.highlights), .adjustment(.shadows), .adjustment(.whitePoint), .adjustment(.blackPoint), .adjustment(.toneCurve)]
        case .color: return [.adjustment(.temperature), .adjustment(.vibrance), .adjustment(.saturation), .adjustment(.hsl),
                             .pointColor, .selectiveColor, .bwMixer, .adjustment(.colorGrading), .cameraCalibration]
        case .detail: return [.captureSharpening, .adjustment(.noiseReduction), .adjustment(.sharpening)]
        default: return EditorAdjustmentRules.tools(group)
        }
    }
}

public struct FilmPresentation {
    public static let artworkNames = [
        "ACROS": "acros", "ASTIA": "astia", "CLASSIC-CHROME": "classic-chrome",
        "CLASSIC-NEG.": "classic-neg", "ETERNA": "eterna", "ETERNA-BB": "eterna-bb",
        "PRO-NEG.STD": "pro-neg-std", "PROVIA": "provia", "REALA-ACE": "reala-ace",
        "VELVIA": "velvia"
    ].merging(Dictionary(uniqueKeysWithValues: BundledLook.all.map { ($0.id.uppercased(), $0.artworkName) })) { _, new in new }
    public let name: String
    public let artworkName: String?
    public let group: FilmGroup

    public init(fileName: String) {
        group = FilmGroup.builtIn(fileName)
        if let look = BundledLook.find(fileName) {
            name = look.name
            artworkName = look.artworkName
            return
        }
        guard let start = fileName.range(of: "_to_", options: .caseInsensitive),
              let end = fileName.range(of: "_BT.709", options: .caseInsensitive)
                ?? fileName.range(of: "_65grid", options: .caseInsensitive),
              start.upperBound < end.lowerBound else {
            name = fileName
            artworkName = nil
            return
        }
        let film = String(fileName[start.upperBound..<end.lowerBound])
        name = film.replacingOccurrences(of: "-", with: " ")
        artworkName = Self.artworkNames[film.uppercased()]
    }
}
