import XCTest
@testable import RawLabKit

final class LocalMaskLayerOperationsTests: XCTestCase {
    private func makeRaster(width: Int = 16, height: Int = 16, dataCount: Int = 12) -> LocalMaskRaster {
        LocalMaskRaster(width: width, height: height, data: String(repeating: "A", count: dataCount), source: "test")!
    }

    private func makeLayer(
        id: String,
        name: String,
        enabled: Bool = true,
        inverted: Bool = false,
        amount: Double = 80,
        exposureEv: Double = 1.25,
        components: [LocalMaskComponent]? = nil
    ) -> LocalMaskLayer {
        let comps = components ?? [
            LocalMaskComponent(id: "\(id)-c1", op: .add, payload: .linear(.init())),
            LocalMaskComponent(id: "\(id)-c2", op: .subtract, payload: .radial(.init())),
        ]
        var adj = LocalMaskAdjustments()
        adj.exposureEv = exposureEv
        adj.saturation = 0.2
        return LocalMaskLayer(
            id: id,
            name: name,
            enabled: enabled,
            inverted: inverted,
            amount: amount,
            components: comps,
            adjustments: adj
        )
    }

    func testDuplicatedNameClampsBaseAndPreservesSuffix() {
        XCTAssertEqual(LocalMaskLayer.duplicatedName(from: "主体", suffix: "副本"), "主体 副本")
        XCTAssertEqual(LocalMaskLayer.duplicatedName(from: "Subject", suffix: "copy"), "Subject copy")
        XCTAssertEqual(LocalMaskLayer.duplicatedName(from: "", suffix: "副本"), "副本")

        let longASCII = String(repeating: "a", count: LocalMaskLimits.maxNameBytes)
        let asciiResult = LocalMaskLayer.duplicatedName(from: longASCII, suffix: "copy")
        XCTAssertTrue(asciiResult.hasSuffix(" copy"))
        XCTAssertLessThanOrEqual(asciiResult.utf8.count, LocalMaskLimits.maxNameBytes)

        let longCJK = String(repeating: "光", count: 50)
        let cjkResult = LocalMaskLayer.duplicatedName(from: longCJK, suffix: "副本")
        XCTAssertTrue(cjkResult.hasSuffix(" 副本"))
        XCTAssertLessThanOrEqual(cjkResult.utf8.count, LocalMaskLimits.maxNameBytes)

        let longEmoji = String(repeating: "🌅", count: 40)
        let emojiResult = LocalMaskLayer.duplicatedName(from: longEmoji, suffix: "副本")
        XCTAssertTrue(emojiResult.hasSuffix(" 副本"))
        XCTAssertLessThanOrEqual(emojiResult.utf8.count, LocalMaskLimits.maxNameBytes)
    }

    func testDuplicateLayerInsertsAfterOriginalWithFreshIDsAndPreservesState() throws {
        let first = makeLayer(id: "l1", name: "主体", enabled: false, inverted: true, amount: 65, exposureEv: -1.5)
        let second = makeLayer(id: "l2", name: "天空")
        let stack = LocalMaskStackSettings(layers: [first, second])

        var counter = 0
        let outcome = stack.duplicatingLayer(id: "l1", invert: false, copySuffix: "副本") {
            counter += 1
            return "new-\(counter)"
        }
        let duplicated = try outcome.get()
        XCTAssertEqual(duplicated.index, 1)
        XCTAssertEqual(duplicated.stack.layers.count, 3)
        XCTAssertEqual(duplicated.stack.layers[0], first)
        XCTAssertEqual(duplicated.stack.layers[1], duplicated.layer)
        XCTAssertEqual(duplicated.stack.layers[2], second)

        let copy = duplicated.layer
        XCTAssertEqual(copy.id, "new-1")
        XCTAssertEqual(copy.name, "主体 副本")
        XCTAssertEqual(copy.enabled, first.enabled)
        XCTAssertEqual(copy.inverted, first.inverted)
        XCTAssertEqual(copy.amount, first.amount)
        XCTAssertEqual(copy.adjustments, first.adjustments)
        XCTAssertEqual(copy.components.map(\.id), ["new-2", "new-3"])
        XCTAssertEqual(copy.components.map(\.payload), first.components.map(\.payload))
        XCTAssertTrue(duplicated.stack.isValid)
    }

    func testDuplicateAndInvertFlipsInvertedZeroesAdjustmentsAndResetsAmount() throws {
        let original = makeLayer(id: "l1", name: "Subject", enabled: true, inverted: false, amount: 42, exposureEv: 2.0)
        let stack = LocalMaskStackSettings(layers: [original])

        let duplicated = try stack.duplicatingLayer(id: "l1", invert: true, copySuffix: "copy").get()
        XCTAssertEqual(duplicated.index, 1)
        XCTAssertEqual(duplicated.layer.name, "Subject copy")
        XCTAssertTrue(duplicated.layer.inverted)
        XCTAssertEqual(duplicated.layer.amount, 100.0)
        XCTAssertEqual(duplicated.layer.adjustments, LocalMaskAdjustments())
        XCTAssertNotEqual(duplicated.layer.id, original.id)
        XCTAssertEqual(Set(duplicated.layer.components.map(\.id)).intersection(original.components.map(\.id)), [])

        // 对已经反转的图层再次复制并反转，应翻回非反转。
        let flippedBack = try duplicated.stack.duplicatingLayer(id: duplicated.layer.id, invert: true, copySuffix: "copy").get()
        XCTAssertEqual(flippedBack.index, 2)
        XCTAssertFalse(flippedBack.layer.inverted)
        XCTAssertEqual(flippedBack.layer.amount, 100.0)
        XCTAssertEqual(flippedBack.layer.adjustments, LocalMaskAdjustments())
    }

    func testDuplicateRespectsLayerLimitAndRasterAndBrushBudgets() {
        let fullLayers = (0..<LocalMaskLimits.maxLayers).map { makeLayer(id: "l\($0)", name: "L\($0)") }
        let fullStack = LocalMaskStackSettings(layers: fullLayers)
        XCTAssertEqual(fullStack.duplicatingLayer(id: "l0", invert: false, copySuffix: "副本"), .failure(.layerLimitReached))
        XCTAssertEqual(fullStack.duplicatingLayer(id: "missing", invert: false, copySuffix: "副本"), .failure(.layerNotFound))

        // 图像蒙版像素总量达到上限（2 × 2048×2048 = 8,388,608），再复制必须拒绝。
        let bigRaster = makeRaster(width: 2048, height: 2048, dataCount: 64)
        let rasterLayerA = LocalMaskLayer(id: "ra", name: "A", components: [LocalMaskComponent(id: "ca", payload: .raster(bigRaster))])
        let rasterLayerB = LocalMaskLayer(id: "rb", name: "B", components: [LocalMaskComponent(id: "cb", payload: .raster(bigRaster))])
        let rasterFull = LocalMaskStackSettings(layers: [rasterLayerA, rasterLayerB])
        XCTAssertTrue(rasterFull.isValid)
        XCTAssertEqual(rasterFull.duplicatingLayer(id: "ra", invert: false, copySuffix: "副本"), .failure(.stackBudgetExceeded))
        XCTAssertEqual(rasterFull.duplicatingLayer(id: "ra", invert: true, copySuffix: "副本"), .failure(.stackBudgetExceeded))

        // 图像蒙版数据长度超额（单层 250KB × 2 合法，3 份超 655,360 字节上限）。
        let heavyRaster = makeRaster(width: 64, height: 64, dataCount: 250_000)
        let heavyStack = LocalMaskStackSettings(layers: [
            LocalMaskLayer(id: "ha", name: "HA", components: [LocalMaskComponent(id: "hca", payload: .raster(heavyRaster))]),
            LocalMaskLayer(id: "hb", name: "HB", components: [LocalMaskComponent(id: "hcb", payload: .raster(heavyRaster))]),
        ])
        XCTAssertTrue(heavyStack.isValid)
        XCTAssertEqual(heavyStack.duplicatingLayer(id: "ha", invert: false, copySuffix: "副本"), .failure(.stackBudgetExceeded))

        // 画笔点数超额（单层 > 16,384 点，复制后超过 32,768 上限）。
        let stroke = LocalMaskBrushStroke(points: Array(repeating: LocalMaskPoint(x: 0.5, y: 0.5), count: 512))
        let heavyBrush = LocalMaskComponent(id: "bc", payload: .brush(LocalMaskBrush(strokes: Array(repeating: stroke, count: 33))))
        let brushStack = LocalMaskStackSettings(layers: [LocalMaskLayer(id: "b1", name: "Brush", components: [heavyBrush])])
        XCTAssertTrue(brushStack.isValid)
        XCTAssertEqual(brushStack.duplicatingLayer(id: "b1", invert: false, copySuffix: "副本"), .failure(.stackBudgetExceeded))
    }

    func testIsolatingLayerKeepsOnlyTargetEnablesDisabledAndPreservesGlobalAdjustments() {
        let l1 = makeLayer(id: "l1", name: "主体", enabled: true, exposureEv: 1.0)
        let l2 = makeLayer(id: "l2", name: "背景", enabled: false, inverted: true, exposureEv: -2.0)

        var settings = Adjustments()
        settings.exposure = 0.5
        settings.contrast = 1.2
        settings.localMaskSettings = LocalMaskStackSettings(layers: [l1, l2])

        let isolated = settings.isolatingMaskLayer(id: "l2")
        XCTAssertEqual(isolated.exposure, 0.5)
        XCTAssertEqual(isolated.contrast, 1.2)
        XCTAssertEqual(isolated.localMaskSettings.layers.count, 1)
        XCTAssertEqual(isolated.localMaskSettings.layers[0].id, "l2")
        XCTAssertTrue(isolated.localMaskSettings.layers[0].enabled, "停用图层在只看这一层时必须当作启用")
        XCTAssertTrue(isolated.localMaskSettings.layers[0].inverted)
        XCTAssertEqual(isolated.localMaskSettings.layers[0].adjustments.exposureEv, -2.0)
        // 原设置不被修改。
        XCTAssertEqual(settings.localMaskSettings.layers.count, 2)
        XCTAssertFalse(settings.localMaskSettings.layers[1].enabled)

        // 不存在的图层和 HDR 模式保持原样。
        XCTAssertNil(settings.localMaskSettings.isolatingLayer(id: "unknown"))
        XCTAssertEqual(settings.isolatingMaskLayer(id: "unknown"), settings)
        var hdrSettings = settings
        var hdr = HDRSettings()
        hdr.mode = .hdr
        hdrSettings.hdr = hdr
        XCTAssertEqual(hdrSettings.isolatingMaskLayer(id: "l1"), hdrSettings)
    }
}
