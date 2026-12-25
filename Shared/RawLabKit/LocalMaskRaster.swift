import Foundation

public extension LocalMaskLimits {
    static let maxRasterDimension = 2048
    static let maxRasterDataLength = 262_144
    static let maxRasterSourceBytes = 64
    static let rasterFeatherRange = 0.0...100.0
    static let minRasterRectSide: Float = 1.0 / 65_536
    static let maxTotalRasterDataLength = 655_360
    static let maxTotalRasterPixels = 8_388_608
}

public extension LocalMaskComponentKind {
    /// 能用默认参数新建的组件。栅格蒙版只来自识别结果，不出现在“新建”菜单里。
    static let parametricCases = allCases.filter { $0 != .raster }
}

/// 蒙版盖住照片的哪一块：未裁切、已转正的源图坐标，左上原点。
public struct LocalMaskRasterRect: Equatable, Hashable, Sendable {
    public static let whole = LocalMaskRasterRect(edges: [0, 0, 1, 1])!

    /// 左、上、右、下。
    public let edges: [Double]

    public init?(edges: [Double]) {
        // lutools 用单精度计算，所以宽高也按单精度检查。
        func hasLength(_ low: Double, _ high: Double) -> Bool { Float(high) - Float(low) >= LocalMaskLimits.minRasterRectSide }
        guard edges.count == 4, edges.allSatisfy(LocalMaskLimits.unitRange.contains),
              hasLength(edges[0], edges[2]), hasLength(edges[1], edges[3]) else { return nil }
        self.edges = edges
    }
}

/// 冻结的单通道蒙版。`data` 只在 lutools 解码，客户端当作不透明字符串保存。
/// 字段不可变，检查只在构造时做一次，拖动滑块时不会反复扫描上百 KB 的文本。
public struct LocalMaskRaster: Equatable, Hashable, Codable, Sendable {
    public static let encoding = "zlib-r8"

    public let width: Int
    public let height: Int
    public let data: String
    /// 生成方式的记录，不影响像素。
    public let source: String?
    /// 渲染时柔化选区边缘；`data` 始终是羽化前的蒙版。
    public let feather: Double
    /// `data` 盖住的范围，之外都没选中。
    public let rect: LocalMaskRasterRect

    public init?(width: Int, height: Int, data: String, source: String? = nil, feather: Double = 0,
                 rect: LocalMaskRasterRect = .whole) {
        var data = data
        data.makeContiguousUTF8()
        // 契约里空的 source 等同于没有，统一成 nil，写出时省略。
        let source = source.flatMap { $0.isEmpty ? nil : $0 }
        let dimensions = 1...LocalMaskLimits.maxRasterDimension
        guard dimensions.contains(width), dimensions.contains(height),
              (1...LocalMaskLimits.maxRasterDataLength).contains(data.utf8.count),
              LocalMaskLimits.rasterFeatherRange.contains(feather),
              source.map(Self.isValidSource) ?? true else { return nil }
        self.width = width
        self.height = height
        self.data = data
        self.source = source
        self.feather = feather
        self.rect = rect
    }

    private init(_ other: LocalMaskRaster, feather: Double) {
        width = other.width
        height = other.height
        data = other.data
        source = other.source
        rect = other.rect
        self.feather = feather
    }

    /// 只换羽化值，不重新检查上百 KB 的数据。
    public func feathered(_ value: Double) -> LocalMaskRaster {
        guard value.isFinite else { return self }
        let range = LocalMaskLimits.rasterFeatherRange
        return LocalMaskRaster(self, feather: min(range.upperBound, max(range.lowerBound, value)))
    }

    public var pixelCount: Int { width * height }

    private static func isValidSource(_ source: String) -> Bool {
        source.utf8.count <= LocalMaskLimits.maxRasterSourceBytes
            && source.utf8.allSatisfy { (0x20...0x7E).contains($0) }
    }

    /// 相等比较仍核对全部数据；散列只取长度，查缓存时不必遍历整段文本。
    public func hash(into hasher: inout Hasher) {
        hasher.combine(width)
        hasher.combine(height)
        hasher.combine(data.utf8.count)
        hasher.combine(feather)
        hasher.combine(rect)
    }

    public enum CodingKeys: String, CodingKey {
        case width
        case height
        case encoding
        case data
        case source
        case feather
        case rect
    }

    public init(from decoder: Decoder) throws {
        try LocalEditLabelValidation.validateKnownKeys(
            in: decoder,
            allowed: ["width", "height", "encoding", "data", "source", "feather", "rect"],
            keyType: CodingKeys.self
        )
        let container = try decoder.container(keyedBy: CodingKeys.self)
        let edges = container.contains(.rect) ? try container.decode([Double].self, forKey: .rect) : LocalMaskRasterRect.whole.edges
        guard try container.decode(String.self, forKey: .encoding) == Self.encoding,
              let rect = LocalMaskRasterRect(edges: edges),
              let raster = LocalMaskRaster(
                  width: try container.decode(Int.self, forKey: .width),
                  height: try container.decode(Int.self, forKey: .height),
                  data: try container.decode(String.self, forKey: .data),
                  source: try container.decodeIfPresent(String.self, forKey: .source),
                  feather: try container.decodeIfPresent(Double.self, forKey: .feather) ?? 0,
                  rect: rect
              ) else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "Invalid raster mask"))
        }
        self = raster
    }

    public func encode(to encoder: Encoder) throws {
        var container = encoder.container(keyedBy: CodingKeys.self)
        try container.encode(width, forKey: .width)
        try container.encode(height, forKey: .height)
        try container.encode(Self.encoding, forKey: .encoding)
        try container.encode(data, forKey: .data)
        try container.encodeIfPresent(source, forKey: .source)
        if feather != 0 { try container.encode(feather, forKey: .feather) }
        if rect != .whole { try container.encode(rect.edges, forKey: .rect) }
    }
}

/// 整个蒙版栈剩余的栅格数据量和像素量。
struct LocalMaskRasterBudget {
    private var dataLength = LocalMaskLimits.maxTotalRasterDataLength
    private var pixels = LocalMaskLimits.maxTotalRasterPixels

    mutating func consume(_ raster: LocalMaskRaster) -> Bool {
        guard raster.data.utf8.count <= dataLength, raster.pixelCount <= pixels else { return false }
        dataLength -= raster.data.utf8.count
        pixels -= raster.pixelCount
        return true
    }
}
