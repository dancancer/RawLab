import CoreGraphics
import Foundation

/// 用户画的框和点的点。坐标是蒙版坐标 0...1：镜头校正之后、裁剪旋转透视之前，左上原点。
public struct ObjectPrompt: Equatable, Sendable {
    public struct Point: Equatable, Sendable {
        public let x: Double
        public let y: Double
        public let add: Bool

        public init(x: Double, y: Double, add: Bool) {
            self.x = min(1, max(0, x))
            self.y = min(1, max(0, y))
            self.add = add
        }
    }

    /// 模型一次最多接受这么多点。
    public static let maxPoints = 30

    public var box: CGRect?
    public var points: [Point]

    public init(box: CGRect? = nil, points: [Point] = []) {
        self.box = box
        self.points = points
    }

    /// 只有“去”点时模型会选到不相干的地方，当作还没有开始。
    public var isEmpty: Bool { box == nil && !points.contains(where: \.add) }
}

/// 识别出来的一张蒙版。
public struct ObjectSelection: Equatable, Sendable {
    public let raster: LocalMaskRaster
    /// 与 `raster` 相同的蒙版，一个像素一个字节。
    public let coverage: Data
    /// false 表示边缘没能修细，还是粗选区的边。
    public let hasFineEdge: Bool

    public init(raster: LocalMaskRaster, coverage: Data, hasFineEdge: Bool) {
        self.raster = raster
        self.coverage = coverage
        self.hasFineEdge = hasFineEdge
    }

    /// 蒙版坐标里的这一点选中了没有。界面按它决定下一次点是加还是去。
    public func contains(x: Double, y: Double) -> Bool {
        let edges = raster.rect.edges
        let u = (x - edges[0]) / (edges[2] - edges[0]), v = (y - edges[1]) / (edges[3] - edges[1])
        guard (0...1).contains(u), (0...1).contains(v) else { return false }
        let column = min(Int(u * Double(raster.width)), raster.width - 1), row = min(Int(v * Double(raster.height)), raster.height - 1)
        let index = coverage.startIndex + row * raster.width + column
        return coverage.indices.contains(index) && coverage[index] >= 128
    }
}

/// 识别用的是哪张照片的哪种画面。其中一项变了，画面内容就会移动，旧的框、点和蒙版都对不上。
public struct ObjectMaskPhoto: Equatable, Sendable {
    public let revision: UUID
    public let lens: SubjectMaskLensMark
    public let x3fMode: X3fMode

    public init(revision: UUID, lens: SubjectMaskLensMark, x3fMode: X3fMode) {
        self.revision = revision
        self.lens = lens
        self.x3fMode = x3fMode
    }
}

public enum ObjectMaskFailure: Error, Equatable, Sendable {
    case modelMissing
    case unsupported
    case outOfMemory
    case maskTooLarge
    case cancelled
    case failed
}

public extension LocalMaskStackSettings {
    /// 识别出来的蒙版都来自「选择物体」，没有一个是主体。
    var selectsOnlyObjects: Bool {
        let sources = layers.flatMap(\.components).compactMap { component -> String? in
            guard case .raster(let raster) = component.payload else { return nil }
            return raster.source
        }
        return sources.contains { $0.contains("/object/") } && !sources.contains { $0.contains("/subject/") }
    }

    /// 还能不能再加一个物体：图层没满，剩下的额度放得下一张长边 512 的蒙版。
    var hasRoomForObjectMask: Bool {
        let free = freeRasterBudget
        return layers.count < LocalMaskLimits.maxLayers && free.pixels >= 512 * 512 && free.characters >= 32_768
    }
}
