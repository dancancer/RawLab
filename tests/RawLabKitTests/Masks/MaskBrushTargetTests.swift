import XCTest
@testable import RawLabKit

final class MaskBrushTargetTests: XCTestCase {
    private let raster = LocalMaskRaster(width: 1, height: 1, data: "eA==")!

    private func image(_ extra: [LocalMaskComponent] = [], inverted: Bool = false) -> LocalMaskStackSettings {
        .init(layers: [LocalMaskLayer(id: "layer", inverted: inverted,
                                      components: [LocalMaskComponent(id: "image", payload: .raster(raster))] + extra)])
    }

    private func brush(_ id: String, _ op: LocalMaskBooleanOp, strokes: Int = 1, points: Int = 2) -> LocalMaskComponent {
        let line = LocalMaskBrushStroke(points: Array(repeating: LocalMaskPoint(x: 0.5, y: 0.5), count: points))
        return LocalMaskComponent(id: id, op: op, payload: .brush(LocalMaskBrush(strokes: Array(repeating: line, count: strokes))))
    }

    private func stroke(_ x: Double, points: Int = 2) -> LocalMaskBrushStroke {
        LocalMaskBrushStroke(points: (0..<points).map { LocalMaskPoint(x: x, y: Double($0) / Double(max(points, 2))) })
    }

    /// 一笔从选目标到写入的完整过程，与两端界面的调用顺序相同。
    private func paint(_ stroke: LocalMaskBrushStroke, erase: Bool, on stack: LocalMaskStackSettings) -> LocalMaskStackSettings? {
        var stack = stack
        guard let target = stack.imageMaskBrushTarget(layerIndex: 0, erase: erase) else { return nil }
        return stack.committing(stroke, to: target, usedPoints: stack.totalBrushPoints)
    }

    /// 按组件顺序求一个点是否选中；每一笔只覆盖自己的 x 坐标，足够判断先后关系，不涉及像素算法。
    private func selects(_ x: Double, in stack: LocalMaskStackSettings, image: Bool = false) -> Bool {
        let layer = stack.layers[0]
        var selected = false
        for component in layer.components where component.enabled {
            var covered = false
            if case .brush(let brush) = component.payload {
                for stroke in brush.strokes where stroke.points.contains(where: { $0.x == x }) { covered = !stroke.erase }
            } else {
                covered = image
            }
            if covered { selected = component.op != .subtract }
        }
        return selected != layer.inverted
    }

    func testTheNewestStrokeWinsWithoutTouchingTheImage() throws {
        for inverted in [false, true] {
            var stack = image(inverted: inverted)
            for (index, erase) in [false, true, false, false, true, true, false].enumerated() {
                stack = try XCTUnwrap(paint(stroke(0.25), erase: erase, on: stack))
                XCTAssertEqual(selects(0.25, in: stack), !erase, "stroke \(index), inverted \(inverted)")
            }
            XCTAssertEqual(stack.layers[0].components.first, image().layers[0].components.first)
            // 反转图层先画的那个“减去”组件不在末尾，会再多一个。
            XCTAssertLessThanOrEqual(stack.layers[0].components.count, 4, "strokes share brush components")
        }
    }

    func testStrokesElsewhereKeepTheirResult() throws {
        var stack = image()
        for (x, erase) in [(0.1, false), (0.2, true), (0.3, false), (0.2, true), (0.4, true)] {
            stack = try XCTUnwrap(paint(stroke(x), erase: erase, on: stack))
        }
        XCTAssertEqual([0.1, 0.2, 0.3, 0.4, 0.5].map { selects($0, in: stack, image: true) }, [true, false, true, false, true])
    }

    func testChangedOrFullBrushesAreNotReused() throws {
        var dimmed = brush("dimmed", .add), off = brush("off", .add), flipped = brush("flipped", .add)
        dimmed.opacity = 50
        off.enabled = false
        flipped.inverted = true
        for used in [dimmed, off, flipped, brush("full", .add, strokes: LocalMaskLimits.maxStrokesPerBrush)] {
            var stack = image([used])
            let target = try XCTUnwrap(stack.imageMaskBrushTarget(layerIndex: 0, erase: false))
            XCTAssertNotEqual(target.componentID, used.id)
            XCTAssertEqual(stack.layers[0].components.last?.id, target.componentID, used.id)
        }
    }

    func testLimitsAreReportedBeforeAStrokeStarts() {
        let full = brush("full", .add, strokes: LocalMaskLimits.maxStrokesPerBrush)
        let crowded = image((1..<LocalMaskLimits.maxComponentsPerLayer).map { _ in full })
        XCTAssertTrue(crowded.imageMaskBrushIsFull(layerIndex: 0, erase: false))
        XCTAssertNil(paint(stroke(0.5), erase: false, on: crowded))
        XCTAssertFalse(image().imageMaskBrushIsFull(layerIndex: 0, erase: false))

        let single = MaskBrushTarget(layerID: "layer", componentID: "a", erase: false)
        let double = MaskBrushTarget(layerID: "layer", componentID: "a", erase: false, restoreComponentID: "b")
        let limit = LocalMaskLimits.maxTotalBrushPoints
        XCTAssertEqual([single, double].map { $0.hasPointBudget(usedPoints: limit - 4) }, [true, true])
        XCTAssertEqual([single, double].map { $0.hasPointBudget(usedPoints: limit - 3) }, [true, false])
        XCTAssertEqual([single, double].map { $0.hasPointBudget(usedPoints: limit - 1) }, [false, false])
    }

    func testAStrokeIsThinnedToTheRemainingPoints() throws {
        let used = LocalMaskLimits.maxTotalBrushPoints - 11
        let stack = image([brush("add", .add), brush("remove", .subtract)])
        let target = MaskBrushTarget(layerID: "layer", componentID: "add", erase: false, restoreComponentID: "remove")
        let long = stroke(0.25, points: 900)
        let result = try XCTUnwrap(stack.committing(long, to: target, usedPoints: used))
        let written = result.layers[0].components.dropFirst().map { $0.brush.strokes.last! }
        XCTAssertEqual(written.map(\.points.count), [5, 5])
        XCTAssertEqual(written.map(\.erase), [false, true])
        XCTAssertEqual(written[0].points.first, long.points.first)
        XCTAssertEqual(written[0].points.last, long.points.last)

        let roomy = try XCTUnwrap(stack.committing(long, to: target, usedPoints: stack.totalBrushPoints))
        XCTAssertEqual(roomy.layers[0].components[1].brush.strokes.last?.points.count, LocalMaskLimits.maxPointsPerStroke)
        XCTAssertNil(stack.committing(LocalMaskBrushStroke(), to: target, usedPoints: 0), "a stroke without points writes nothing")
    }

    func testPaintingALayerThatDoesNothingLeavesThePhotoAsItIs() throws {
        var before = Adjustments.default
        before.exposure = 0.5
        before.localMaskSettings = image()
        func painted(_ settings: Adjustments) throws -> Adjustments {
            var next = settings
            next.localMaskSettings = try XCTUnwrap(paint(stroke(0.2), erase: false, on: settings.localMaskSettings))
            return next
        }
        XCTAssertTrue(before.rendersSamePixels(as: try painted(before)))
        XCTAssertNotEqual(before, try painted(before))

        var other = try painted(before)
        other.exposure = 0.6
        XCTAssertFalse(before.rendersSamePixels(as: other))

        var adjusted = before
        adjusted.localMaskSettings.layers[0].adjustments.exposureEv = 1
        XCTAssertFalse(adjusted.rendersSamePixels(as: before))
        XCTAssertFalse(adjusted.rendersSamePixels(as: try painted(adjusted)))
        adjusted.localMaskSettings.layers[0].enabled = false
        XCTAssertTrue(adjusted.rendersSamePixels(as: try painted(adjusted)))
        XCTAssertTrue(adjusted.rendersSamePixels(as: before))

        // 核心会因为任何一层的图像蒙版损坏而拒绝整张照片，停用的图层也算。
        func raster(_ data: String, feather: Double = 0, rect: LocalMaskRasterRect = .whole) throws -> LocalMaskComponent {
            LocalMaskComponent(id: "other", payload: .raster(try XCTUnwrap(LocalMaskRaster(width: 4, height: 4, data: data, feather: feather, rect: rect))))
        }
        var damaged = adjusted
        damaged.localMaskSettings.layers[0].components.append(try raster("AAAAAAAA"))
        XCTAssertFalse(damaged.rendersSamePixels(as: adjusted))
        var feathered = damaged
        feathered.localMaskSettings.layers[0].components[feathered.localMaskSettings.layers[0].components.count - 1] = try raster("AAAAAAAA", feather: 20)
        XCTAssertTrue(feathered.rendersSamePixels(as: damaged))

        // 只有起作用的图层才要求范围相同。
        var moved = damaged
        moved.localMaskSettings.layers[0].components[moved.localMaskSettings.layers[0].components.count - 1] =
            try raster("AAAAAAAA", rect: XCTUnwrap(LocalMaskRasterRect(edges: [0.5, 0, 1, 1])))
        XCTAssertTrue(moved.rendersSamePixels(as: damaged))
        moved.localMaskSettings.layers[0].enabled = true
        damaged.localMaskSettings.layers[0].enabled = true
        XCTAssertFalse(moved.rendersSamePixels(as: damaged))
    }
}
