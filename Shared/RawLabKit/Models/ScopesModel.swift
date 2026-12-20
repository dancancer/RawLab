import CoreGraphics
import Foundation

public enum ScopeCardKind: String, CaseIterable, Identifiable, Codable, Sendable {
    case lumaWaveform = "luma_waveform"
    case rgbParade = "rgb_parade"
    case vectorscope = "vectorscope"

    public var id: String { rawValue }

    public var titleKey: String {
        switch self {
        case .lumaWaveform: return "亮度波形"
        case .rgbParade: return "RGB 分量"
        case .vectorscope: return "矢量示波器"
        }
    }

    public var accessibilityIdentifier: String {
        switch self {
        case .lumaWaveform: return "scopes.card.waveform"
        case .rgbParade: return "scopes.card.parade"
        case .vectorscope: return "scopes.card.vectorscope"
        }
    }
}

public enum ScopeComparisonSide: String, CaseIterable, Identifiable, Codable, Sendable {
    case before
    case after

    public var id: String { rawValue }

    public var titleKey: String {
        switch self {
        case .before: return "调整前"
        case .after: return "调整后"
        }
    }
}

public struct ScopeCardPreferences: Equatable, Codable, Sendable {
    public static let defaultsKey = "workspace.scopes.preferences.v1"

    public var panelExpanded: Bool
    public var order: [ScopeCardKind]
    public var collapsedCards: Set<ScopeCardKind>
    public var side: ScopeComparisonSide

    public init(
        panelExpanded: Bool = false,
        order: [ScopeCardKind] = ScopeCardKind.allCases,
        collapsedCards: Set<ScopeCardKind> = [],
        side: ScopeComparisonSide = .after
    ) {
        self.panelExpanded = panelExpanded
        self.order = Self.normalizedOrder(order)
        self.collapsedCards = collapsedCards
        self.side = side
    }

    public static func normalizedOrder(_ raw: [ScopeCardKind]) -> [ScopeCardKind] {
        var result: [ScopeCardKind] = []
        var seen = Set<ScopeCardKind>()
        for item in raw where !seen.contains(item) {
            result.append(item)
            seen.insert(item)
        }
        for item in ScopeCardKind.allCases where !seen.contains(item) {
            result.append(item)
            seen.insert(item)
        }
        return result
    }

    public func isCollapsed(_ kind: ScopeCardKind) -> Bool {
        collapsedCards.contains(kind)
    }

    public mutating func toggleCollapsed(_ kind: ScopeCardKind) {
        if collapsedCards.contains(kind) {
            collapsedCards.remove(kind)
        } else {
            collapsedCards.insert(kind)
        }
    }

    public mutating func move(_ kind: ScopeCardKind, offset: Int) {
        order = Self.normalizedOrder(order)
        guard let currentIndex = order.firstIndex(of: kind), offset != 0 else { return }
        let targetIndex = max(0, min(order.count - 1, currentIndex + offset))
        guard targetIndex != currentIndex else { return }
        let item = order.remove(at: currentIndex)
        order.insert(item, at: targetIndex)
    }

    public mutating func move(kind: ScopeCardKind, before target: ScopeCardKind) {
        guard kind != target else { return }
        order = Self.normalizedOrder(order)
        guard let fromIndex = order.firstIndex(of: kind),
              let toIndex = order.firstIndex(of: target) else { return }
        let item = order.remove(at: fromIndex)
        let insertIndex = fromIndex < toIndex ? max(0, toIndex - 1) : toIndex
        order.insert(item, at: insertIndex)
    }

    public static func load(defaults: UserDefaults = .standard) -> ScopeCardPreferences {
        guard let data = defaults.data(forKey: defaultsKey),
              var decoded = try? JSONDecoder().decode(ScopeCardPreferences.self, from: data) else {
            return ScopeCardPreferences()
        }
        decoded.order = normalizedOrder(decoded.order)
        return decoded
    }

    public func save(defaults: UserDefaults = .standard) {
        var normalized = self
        normalized.order = Self.normalizedOrder(order)
        if let data = try? JSONEncoder().encode(normalized) {
            defaults.set(data, forKey: Self.defaultsKey)
        }
    }
}

public struct ScopeWaveformColumnStats: Equatable, Sendable {
    public let minLuma: Float
    public let p10Luma: Float
    public let p50Luma: Float
    public let p90Luma: Float
    public let maxLuma: Float
    public let meanLuma: Float

    public init(
        minLuma: Float,
        p10Luma: Float,
        p50Luma: Float,
        p90Luma: Float,
        maxLuma: Float,
        meanLuma: Float
    ) {
        self.minLuma = minLuma
        self.p10Luma = p10Luma
        self.p50Luma = p50Luma
        self.p90Luma = p90Luma
        self.maxLuma = maxLuma
        self.meanLuma = meanLuma
    }
}

public struct ScopeVectorscopeTarget: Equatable, Sendable {
    public static let standardLabels = ["R", "Yl", "G", "Cy", "B", "Mg"]

    public let label: String
    public let x75: Float
    public let y75: Float
    public let x100: Float
    public let y100: Float

    public init(label: String, x75: Float, y75: Float, x100: Float, y100: Float) {
        self.label = label
        self.x75 = x75
        self.y75 = y75
        self.x100 = x100
        self.y100 = y100
    }
}

public struct ScopeProbeLocus: Equatable, Sendable {
    public let valid: Bool
    public let sampleCount: UInt32
    public let r: Float
    public let g: Float
    public let b: Float
    public let luma: Float
    public let cb: Float
    public let cr: Float
    public let waveformX: Float
    public let waveformY: Float
    public let paradeX: Float
    public let paradeR: Float
    public let paradeG: Float
    public let paradeB: Float
    public let vectorscopeX: Float
    public let vectorscopeY: Float
    public let toneCurvePoints: [ToneCurvePoint]

    public init(
        valid: Bool,
        sampleCount: UInt32,
        r: Float,
        g: Float,
        b: Float,
        luma: Float,
        cb: Float,
        cr: Float,
        waveformX: Float,
        waveformY: Float,
        paradeX: Float,
        paradeR: Float,
        paradeG: Float,
        paradeB: Float,
        vectorscopeX: Float,
        vectorscopeY: Float,
        toneCurvePoints: [ToneCurvePoint]
    ) {
        self.valid = valid
        self.sampleCount = sampleCount
        self.r = r
        self.g = g
        self.b = b
        self.luma = luma
        self.cb = cb
        self.cr = cr
        self.waveformX = waveformX
        self.waveformY = waveformY
        self.paradeX = paradeX
        self.paradeR = paradeR
        self.paradeG = paradeG
        self.paradeB = paradeB
        self.vectorscopeX = vectorscopeX
        self.vectorscopeY = vectorscopeY
        self.toneCurvePoints = toneCurvePoints
    }

    public func toneCurvePoint(for channel: ToneCurveChannel) -> ToneCurvePoint? {
        let index: Int
        switch channel {
        case .rgb: index = 0
        case .red: index = 1
        case .green: index = 2
        case .blue: index = 3
        }
        guard toneCurvePoints.indices.contains(index) else { return nil }
        return toneCurvePoints[index]
    }
}

public struct ToneCurveScopeLocus: Identifiable, Equatable, Sendable {
    public let id: String
    public let badgeText: String
    public let isLive: Bool
    public let isSelected: Bool
    public let probe: ScopeProbeLocus

    public init(
        id: String,
        badgeText: String,
        isLive: Bool,
        isSelected: Bool,
        probe: ScopeProbeLocus
    ) {
        self.id = id
        self.badgeText = badgeText
        self.isLive = isLive
        self.isSelected = isSelected
        self.probe = probe
    }
}

public struct ScopesSnapshot: Equatable, Sendable {
    public let generation: UInt64
    public let side: ScopeComparisonSide
    public let waveformCols: Int
    public let waveformRows: Int
    public let lumaWaveform: [Float]
    public let paradeCols: Int
    public let paradeRows: Int
    public let paradeR: [Float]
    public let paradeG: [Float]
    public let paradeB: [Float]
    public let vectorscopeSize: Int
    public let vectorscope: [Float]
    public let waveformColStats: [ScopeWaveformColumnStats]
    public let vectorscopeTargets: [ScopeVectorscopeTarget]
    public let skinLineStart: CGPoint
    public let skinLineEnd: CGPoint
    public let sampledWidth: Int
    public let sampledHeight: Int
    public let effectiveStride: Int
    public let sampledPixels: UInt64
    public let anchors: [ScopeProbeLocus]
    public let liveProbe: ScopeProbeLocus?

    public init(
        generation: UInt64,
        side: ScopeComparisonSide,
        waveformCols: Int,
        waveformRows: Int,
        lumaWaveform: [Float],
        paradeCols: Int,
        paradeRows: Int,
        paradeR: [Float],
        paradeG: [Float],
        paradeB: [Float],
        vectorscopeSize: Int,
        vectorscope: [Float],
        waveformColStats: [ScopeWaveformColumnStats],
        vectorscopeTargets: [ScopeVectorscopeTarget],
        skinLineStart: CGPoint,
        skinLineEnd: CGPoint,
        sampledWidth: Int,
        sampledHeight: Int,
        effectiveStride: Int,
        sampledPixels: UInt64,
        anchors: [ScopeProbeLocus],
        liveProbe: ScopeProbeLocus?
    ) {
        self.generation = generation
        self.side = side
        self.waveformCols = waveformCols
        self.waveformRows = waveformRows
        self.lumaWaveform = lumaWaveform
        self.paradeCols = paradeCols
        self.paradeRows = paradeRows
        self.paradeR = paradeR
        self.paradeG = paradeG
        self.paradeB = paradeB
        self.vectorscopeSize = vectorscopeSize
        self.vectorscope = vectorscope
        self.waveformColStats = waveformColStats
        self.vectorscopeTargets = vectorscopeTargets
        self.skinLineStart = skinLineStart
        self.skinLineEnd = skinLineEnd
        self.sampledWidth = sampledWidth
        self.sampledHeight = sampledHeight
        self.effectiveStride = effectiveStride
        self.sampledPixels = sampledPixels
        self.anchors = anchors
        self.liveProbe = liveProbe
    }
}
