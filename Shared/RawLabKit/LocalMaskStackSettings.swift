import Foundation

public struct LocalMaskStackSettings: Equatable, Hashable, Codable {
    public var layers: [LocalMaskLayer]

    public init(layers: [LocalMaskLayer] = []) {
        self.layers = layers
    }

    public var isEmpty: Bool { layers.isEmpty }
    public var isDefault: Bool { layers.isEmpty }

    /// 画面只取决于起作用的图层；停用、强度为 0 或还没有调整的图层怎么改，照片都不变。
    /// 图像蒙版例外：任何一层的数据损坏，核心都会拒绝整张照片，所以它们也要相同。羽化和范围总是合法的，不用比。
    func rendersSamePixels(as other: Self) -> Bool {
        layers.filter(\.isActive) == other.layers.filter(\.isActive) && rasters.elementsEqual(other.rasters) {
            $0.width == $1.width && $0.height == $1.height && $0.data == $1.data
        }
    }

    public var totalBrushPoints: Int {
        layers.reduce(0) { $0 + $1.brushPointCount }
    }

    private var rasters: some Sequence<LocalMaskRaster> {
        layers.lazy.flatMap(\.components).compactMap {
            if case .raster(let raster) = $0.payload { return raster }
            return nil
        }
    }

    public var containsRaster: Bool {
        rasters.contains { _ in true }
    }

    /// 再加入一个栅格蒙版后是否仍在整栈上限内。
    public func hasRasterBudget(for raster: LocalMaskRaster) -> Bool {
        var budget = LocalMaskRasterBudget()
        return rasters.allSatisfy { budget.consume($0) } && budget.consume(raster)
    }

    /// 整栈还剩多少栅格额度。
    public var freeRasterBudget: (pixels: Int, characters: Int) {
        (max(0, rasters.reduce(LocalMaskLimits.maxTotalRasterPixels) { $0 - $1.pixelCount }),
         max(0, rasters.reduce(LocalMaskLimits.maxTotalRasterDataLength) { $0 - $1.data.utf8.count }))
    }

    public var isValid: Bool {
        guard layers.count <= LocalMaskLimits.maxLayers else { return false }
        var rasterBudget = LocalMaskRasterBudget()
        guard rasters.allSatisfy({ rasterBudget.consume($0) }) else { return false }
        var totalPoints = 0
        for layer in layers {
            guard layer.isValid else { return false }
            let pts = layer.brushPointCount
            if pts > LocalMaskLimits.maxTotalBrushPoints - totalPoints {
                return false
            }
            totalPoints += pts
        }
        return true
    }

    public func canonicalClamped() -> Self {
        var remaining = LocalMaskLimits.maxTotalBrushPoints
        var rasterBudget = LocalMaskRasterBudget()
        var clampedLayers: [LocalMaskLayer] = []
        clampedLayers.reserveCapacity(min(layers.count, LocalMaskLimits.maxLayers))
        for raw in layers.prefix(LocalMaskLimits.maxLayers) {
            var layer = raw.canonicalClamped()
            // 栅格数据不能截短，放不下的组件整个去掉。
            layer.components.removeAll {
                if case .raster(let raster) = $0.payload { return !rasterBudget.consume(raster) }
                return false
            }
            for idx in layer.components.indices {
                if case .brush(var brush) = layer.components[idx].payload {
                    var kept: [LocalMaskBrushStroke] = []
                    for var stroke in brush.strokes {
                        guard !stroke.points.isEmpty, remaining > 0 else { continue }
                        if stroke.points.count > remaining {
                            stroke.points = Array(stroke.points.prefix(remaining))
                        }
                        remaining -= stroke.points.count
                        kept.append(stroke)
                    }
                    brush.strokes = kept
                    layer.components[idx].payload = .brush(brush)
                }
            }
            clampedLayers.append(layer)
        }
        return .init(layers: clampedLayers)
    }

    public enum CodingKeys: String, CodingKey {
        case layers
    }

    public init(from decoder: Decoder) throws {
        try LocalEditLabelValidation.validateKnownKeys(in: decoder, allowed: ["layers"], keyType: CodingKeys.self)
        let container = try decoder.container(keyedBy: CodingKeys.self)
        layers = try container.decode([LocalMaskLayer].self, forKey: .layers)
        guard isValid else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "Invalid local mask stack"))
        }
    }
}

public extension Adjustments {
    /// 两份设置渲染出的照片是否一定相同。给还没有调整的蒙版涂抹时，用它省掉整张照片的重算。
    func rendersSamePixels(as other: Self) -> Bool {
        if localMaskSettings == other.localMaskSettings { return self == other }
        guard localMaskSettings.rendersSamePixels(as: other.localMaskSettings) else { return false }
        var same = self
        same.localMaskSettings = other.localMaskSettings
        return same == other
    }
}
