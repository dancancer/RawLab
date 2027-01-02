import Foundation
import XCTest
@testable import RawLabKit

final class ToneCurveInteractionTests: XCTestCase {
    func testInsertOnCurveWithoutJumpAndRelativeMove() {
        let session = ToneCurveInputSession()
        var value = ToneCurveSettings.identity
        var selected: Int? = nil
        var begins = 0
        var ends = 0

        func configure(evalY: ((ToneCurveSettings, Double) -> Double)? = nil) {
            session.configure(.init(
                read: { value },
                selected: selected,
                scope: "photo",
                fine: false,
                enabled: true,
                evaluateY: evalY,
                isCurrent: { true },
                prepare: { true },
                begin: { begins += 1; return true },
                select: { selected = $0 },
                change: { value = $0 },
                end: { ends += 1 },
                cancel: {}
            ))
        }

        // 在 y = 0.85 的高处按下，应在当前曲线 (x = 0.4, y = 0.32) 原地加点不跳变，再按指针相对位移走。
        configure(evalY: { _, x in x * 0.8 })
        XCTAssertTrue(session.begin(x: 0.4, y: 0.85, toleranceX: 0.05, toleranceY: 0.05))
        XCTAssertEqual(value.points.count, 3)
        XCTAssertEqual(selected, 1)
        XCTAssertEqual(value.points[1].x, 0.4, accuracy: 1e-12)
        XCTAssertEqual(value.points[1].y, 0.32, accuracy: 1e-12)

        session.move(x: 0.45, y: 0.75)
        XCTAssertEqual(value.points[1].x, 0.45, accuracy: 1e-12)
        XCTAssertEqual(value.points[1].y, 0.22, accuracy: 1e-12)
        session.end()
        XCTAssertEqual(begins, 1)
        XCTAssertEqual(ends, 1)
    }

    func testMidDragSpeedSwitchDoesNotCancelOrJump() {
        let session = ToneCurveInputSession()
        var value = ToneCurveSettings.identity.inserting(x: 0.4, y: 0.4)
        var before = value
        var selected: Int? = 1
        var begins = 0
        var ends = 0
        var cancels = 0

        func configure(fine: Bool = false) {
            session.configure(.init(
                read: { value },
                selected: selected,
                scope: "photo",
                fine: fine,
                enabled: true,
                isCurrent: { true },
                prepare: { true },
                begin: { before = value; begins += 1; return true },
                select: { selected = $0 },
                change: { value = $0 },
                end: { ends += 1 },
                cancel: { value = before; cancels += 1 }
            ))
        }

        configure()
        XCTAssertTrue(session.begin(x: 0.4, y: 0.4, toleranceX: 0.05, toleranceY: 0.05, fine: false))
        session.move(x: 0.5, y: 0.6)
        XCTAssertEqual(value.points[1].x, 0.5, accuracy: 1e-12)
        XCTAssertEqual(value.points[1].y, 0.6, accuracy: 1e-12)

        // 中途按下 Option 切到 1/4 慢速：拖动不取消，当前位置一丝不跳。
        session.setFine(true)
        XCTAssertTrue(session.isActive)
        XCTAssertEqual(cancels, 0)
        XCTAssertEqual(value.points[1].x, 0.5, accuracy: 1e-12)
        XCTAssertEqual(value.points[1].y, 0.6, accuracy: 1e-12)

        session.move(x: 0.7, y: 0.8, fine: true)
        XCTAssertEqual(value.points[1].x, 0.55, accuracy: 1e-12)
        XCTAssertEqual(value.points[1].y, 0.65, accuracy: 1e-12)

        // 中途松开 Option 恢复常速：同样不取消、不跳变。
        configure(fine: false)
        session.setFine(false)
        XCTAssertTrue(session.isActive)
        XCTAssertEqual(value.points[1].x, 0.55, accuracy: 1e-12)
        XCTAssertEqual(value.points[1].y, 0.65, accuracy: 1e-12)

        session.move(x: 0.8, y: 0.9, fine: false)
        XCTAssertEqual(value.points[1].x, 0.65, accuracy: 1e-12)
        XCTAssertEqual(value.points[1].y, 0.75, accuracy: 1e-12)

        session.end()
        XCTAssertEqual(begins, 1)
        XCTAssertEqual(ends, 1)
        XCTAssertEqual(cancels, 0)
    }

    func testArrowKeyStepSizesNoSelectionDeleteDoubleClickAndDragOut() {
        var clock: TimeInterval = 20.0
        let session = ToneCurveInputSession(now: { clock })
        var value = ToneCurveSettings.identity
        var before = value
        var selected: Int? = nil
        var begins = 0
        var cancels = 0
        var current = true

        func configure() {
            session.configure(.init(
                read: { value },
                selected: selected,
                scope: "photo",
                fine: false,
                enabled: true,
                isCurrent: { current },
                prepare: { true },
                begin: { before = value; begins += 1; return true },
                select: { selected = $0 },
                change: { value = $0 },
                end: {},
                cancel: { value = before; cancels += 1 }
            ))
        }

        // 未选中任何点时按 Delete 或方向键：不触发事务、不改数据。
        configure()
        session.key(remove: true)
        session.key(horizontal: 1, vertical: 1)
        XCTAssertEqual(begins, 0)
        XCTAssertEqual(value, .identity)

        // 插入控制点后验证方向键步长：普通 1/255，按住 Shift 10/255。
        value = ToneCurveSettings.identity.inserting(x: 0.5, y: 0.5)
        selected = 1
        configure()
        session.key(vertical: 1, coarse: false)
        XCTAssertEqual(value.points[1].y, 0.5 + 1.0 / 255.0, accuracy: 1e-12)

        configure()
        session.key(horizontal: -1, vertical: 1, coarse: true)
        XCTAssertEqual(value.points[1].x, 0.5 - 10.0 / 255.0, accuracy: 1e-12)
        XCTAssertEqual(value.points[1].y, 0.5 + 11.0 / 255.0, accuracy: 1e-12)

        // Delete 删除唯一中间点回到直线后，选中态必须清空为 nil；再按 Delete 无动作。
        configure()
        session.key(remove: true)
        XCTAssertEqual(value, .identity)
        XCTAssertNil(selected)
        let beginsBeforeEmptyDelete = begins
        configure()
        session.key(remove: true)
        XCTAssertEqual(begins, beginsBeforeEmptyDelete)

        // 双击已有中间点可删除，回到直线时清空选中。
        value = ToneCurveSettings.identity.inserting(x: 0.4, y: 0.6)
        selected = nil
        configure()
        XCTAssertTrue(session.begin(x: 0.4, y: 0.6, toleranceX: 0.05, toleranceY: 0.05))
        session.end()
        clock += 0.15
        configure()
        XCTAssertFalse(session.begin(x: 0.4, y: 0.6, toleranceX: 0.05, toleranceY: 0.05))
        XCTAssertEqual(value, .identity)
        XCTAssertNil(selected)

        // 拖出图外删除，拖回恢复，松手确认删除；Esc 可取消正在进行的拖动。
        value = ToneCurveSettings.identity.inserting(x: 0.35, y: 0.55)
        clock += 1.0
        configure()
        XCTAssertTrue(session.begin(x: 0.35, y: 0.55, toleranceX: 0.05, toleranceY: 0.05))
        session.move(x: 0.35, y: -0.2)
        XCTAssertEqual(value.points.count, 2)
        XCTAssertNil(selected)
        session.move(x: 0.38, y: 0.58)
        XCTAssertEqual(value.points.count, 3)
        XCTAssertEqual(selected, 1)
        session.cancel()
        XCTAssertEqual(cancels, 1)
        XCTAssertEqual(value.points[1], ToneCurvePoint(x: 0.35, y: 0.55))

        clock += 1.0
        configure()
        XCTAssertTrue(session.begin(x: 0.35, y: 0.55, toleranceX: 0.05, toleranceY: 0.05))
        session.move(x: 1.25, y: 0.55)
        session.end()
        XCTAssertEqual(value, .identity)
        XCTAssertNil(selected)

        current = false
        configure()
        XCTAssertFalse(session.begin(x: 0.5, y: 0.5, toleranceX: 0.05, toleranceY: 0.05))
    }

    func testLegacySCurveConversionUndoMergeAndStationaryClickNoOp() {
        let session = ToneCurveInputSession()
        var value = ToneCurveSettings()
        var legacy = 40.0
        var savedValue = value
        var savedLegacy = legacy
        var selected: Int? = nil
        var begins = 0
        var ends = 0

        func configure(isHDR: Bool = false) {
            session.configure(.init(
                read: { value },
                selected: selected,
                scope: "legacy-photo",
                fine: false,
                enabled: true,
                isHDR: isHDR,
                readLegacyPercent: { legacy },
                clearLegacy: { legacy = 0 },
                isCurrent: { true },
                prepare: { true },
                begin: { savedValue = value; savedLegacy = legacy; begins += 1; return true },
                select: { selected = $0 },
                change: { value = $0 },
                end: { ends += 1 },
                cancel: { value = savedValue; legacy = savedLegacy }
            ))
        }

        let expected5 = ToneCurveShape.fromLegacySCurve(percent: 40.0, isHDR: false)
        XCTAssertEqual(expected5.points.count, 5)
        XCTAssertTrue(expected5.isValid)

        // 只是点一下 5 个节点之一且不移动就松开：不换算、不记撤销。
        configure()
        let node1 = expected5.points[1]
        XCTAssertTrue(session.begin(x: node1.x, y: node1.y, toleranceX: 0.05, toleranceY: 0.05))
        session.end()
        XCTAssertEqual(value.mode, .legacy)
        XCTAssertEqual(legacy, 40.0, accuracy: 1e-12)
        XCTAssertEqual(begins, 0)
        XCTAssertEqual(ends, 0)

        // 点住该节点并拖动：换算为 5 个控制点、清零旧 S 曲线并移动该点，合并为一步撤销。
        configure()
        XCTAssertTrue(session.begin(x: node1.x, y: node1.y, toleranceX: 0.05, toleranceY: 0.05))
        session.move(x: node1.x, y: node1.y + 0.05)
        session.end()
        XCTAssertEqual(begins, 1)
        XCTAssertEqual(ends, 1)
        XCTAssertEqual(legacy, 0.0, accuracy: 1e-12)
        XCTAssertEqual(value.mode, .custom)
        XCTAssertEqual(value.points.count, 5)
        XCTAssertEqual(value.points[1].y, node1.y + 0.05, accuracy: 1e-12)

        // 模拟一步撤销（恢复事务起点）：旧 S 曲线数值与 mode == .legacy 原样恢复。
        value = savedValue
        legacy = savedLegacy
        XCTAssertEqual(value.mode, .legacy)
        XCTAssertTrue(value.points.isEmpty)
        XCTAssertEqual(legacy, 40.0, accuracy: 1e-12)

        // 在空白处按下加点：加点本身算改动，立即换算为 5+1=6 个点并清零旧 S 曲线，Esc 可完整撤回。
        configure()
        XCTAssertTrue(session.begin(x: 0.62, y: 0.2, toleranceX: 0.03, toleranceY: 0.03))
        XCTAssertEqual(value.mode, .custom)
        XCTAssertEqual(value.points.count, 6)
        XCTAssertEqual(legacy, 0.0, accuracy: 1e-12)
        session.cancel()
        XCTAssertEqual(value.mode, .legacy)
        XCTAssertEqual(legacy, 40.0, accuracy: 1e-12)

        // HDR 旧 S 曲线 5 点换算验证。
        let hdr5 = ToneCurveShape.fromLegacySCurve(percent: 80.0, isHDR: true)
        XCTAssertEqual(hdr5.points.count, 5)
        XCTAssertEqual(hdr5.points[1].y, 0.20, accuracy: 1e-12)
        XCTAssertEqual(hdr5.points[2].y, 0.50, accuracy: 1e-12)
        XCTAssertEqual(hdr5.points[3].y, 0.80, accuracy: 1e-12)
    }

    func testPointPresetDropdownDetection() {
        XCTAssertEqual(ToneCurvePointPreset.detect(shape: ToneCurveShape(), legacyPercent: 0), .linear)
        XCTAssertEqual(ToneCurvePointPreset.detect(shape: .identity, legacyPercent: 0), .linear)
        XCTAssertEqual(ToneCurvePointPreset.detect(shape: ToneCurveShape(), legacyPercent: 18), .custom)
        XCTAssertEqual(
            ToneCurvePointPreset.detect(shape: ToneCurvePointPreset.mediumContrastShape, legacyPercent: 0),
            .mediumContrast
        )
        XCTAssertEqual(
            ToneCurvePointPreset.detect(shape: ToneCurvePointPreset.strongContrastShape, legacyPercent: 0),
            .strongContrast
        )
        let nudged = ToneCurvePointPreset.mediumContrastShape.moving(
            index: 2,
            x: 64.0 / 255.0,
            y: 57.0 / 255.0
        )
        XCTAssertEqual(ToneCurvePointPreset.detect(shape: nudged, legacyPercent: 0), .custom)
        let threeCollinear = ToneCurveShape.identity.inserting(x: 0.5, y: 0.5)
        XCTAssertEqual(ToneCurvePointPreset.detect(shape: threeCollinear, legacyPercent: 0), .custom)
    }

    func testParametricBandClassificationSplitDragBoundsDoubleClickAndKeys() {
        var clock: TimeInterval = 50.0
        let session = ToneCurveParametricSession(now: { clock })
        var param = ToneCurveParametric()
        var before = param
        var selectedSplit: ToneCurveParametricSplit? = nil
        var activeBand: ToneCurveParametricBand? = nil
        var begins = 0
        var ends = 0

        XCTAssertEqual(param.band(at: 0.0), .shadows)
        XCTAssertEqual(param.band(at: 0.249), .shadows)
        XCTAssertEqual(param.band(at: 0.25), .darks)
        XCTAssertEqual(param.band(at: 0.499), .darks)
        XCTAssertEqual(param.band(at: 0.50), .lights)
        XCTAssertEqual(param.band(at: 0.749), .lights)
        XCTAssertEqual(param.band(at: 0.75), .highlights)
        XCTAssertEqual(param.band(at: 1.0), .highlights)

        func configure() {
            session.configure(.init(
                read: { param },
                selectedSplit: selectedSplit,
                scope: "param",
                fine: false,
                enabled: true,
                isCurrent: { true },
                prepare: { true },
                begin: { before = param; begins += 1; return true },
                selectSplit: { selectedSplit = $0 },
                activeBandChanged: { activeBand = $0 },
                change: { param = $0 },
                end: { ends += 1 },
                cancel: { param = before }
            ))
        }

        // 在暗部段 (x = 0.35) 上下拖动，调节 darks 到 ±100 为止，中途切慢速不跳变。
        configure()
        XCTAssertTrue(session.begin(x: 0.35, y: 0.35, toleranceX: 0.05, splitHitMaxY: 0.06))
        XCTAssertEqual(activeBand, .darks)
        session.move(x: 0.35, y: 0.35 + 0.075)
        XCTAssertEqual(param.darks, 50.0, accuracy: 1e-9)
        session.setFine(true)
        XCTAssertEqual(param.darks, 50.0, accuracy: 1e-9)
        session.move(x: 0.35, y: 0.35 + 0.075 + 0.06, fine: true)
        XCTAssertEqual(param.darks, 60.0, accuracy: 1e-9)
        session.move(x: 0.35, y: 1.5, fine: false)
        XCTAssertEqual(param.darks, 100.0, accuracy: 1e-9)
        session.end()
        XCTAssertNil(activeBand)

        // 底边分割三角拖动边界：splitShadow 上限受 min(0.45, splitMidtone - 0.02) 约束。
        param.splitMidtone = 0.36
        clock += 1.0
        configure()
        XCTAssertTrue(session.begin(x: 0.25, y: 0.02, toleranceX: 0.05, splitHitMaxY: 0.06))
        XCTAssertEqual(selectedSplit, .shadow)
        session.move(x: 0.60, y: 0.02)
        XCTAssertEqual(param.splitShadow, 0.34, accuracy: 1e-9)
        session.move(x: -0.20, y: 0.02)
        XCTAssertEqual(param.splitShadow, 0.05, accuracy: 1e-9)
        session.end()

        // 方向键微调选中的分割点（普通 1%，Shift 5%）。
        configure()
        XCTAssertTrue(session.key(horizontal: 1, coarse: false))
        XCTAssertEqual(param.splitShadow, 0.06, accuracy: 1e-9)
        configure()
        XCTAssertTrue(session.key(horizontal: 1, coarse: true))
        XCTAssertEqual(param.splitShadow, 0.11, accuracy: 1e-9)

        // 双击分割点复位为默认值 0.25。
        clock += 1.0
        configure()
        _ = session.begin(x: 0.11, y: 0.02, toleranceX: 0.05, splitHitMaxY: 0.06)
        session.end()
        clock += 0.15
        configure()
        XCTAssertFalse(session.begin(x: 0.11, y: 0.02, toleranceX: 0.05, splitHitMaxY: 0.06))
        XCTAssertEqual(param.splitShadow, 0.25, accuracy: 1e-9)
        XCTAssertGreaterThan(begins, 0)
        XCTAssertEqual(begins, ends)
    }

    func testCurveTargetInteractionPointLegacyAndParametricModes() {
        let rev = HSLTargetRevision(source: 3, request: 9)
        var target = CurveTargetInteraction()
        let graySample = HSLTargetSample(
            revision: rev,
            availability: .nearGray,
            rgb: [0.38, 0.38, 0.38],
            weights: [Double](repeating: 0, count: 8),
            preview: false
        )
        let samples = (0...100).map { ToneCurvePoint(x: Double($0) / 100.0, y: Double($0) / 100.0) }

        // 点曲线目标调整（含旧 S 曲线自动换算）。
        let legacyToken = target.begin(
            before: ToneCurveSettings(),
            channel: .rgb,
            revision: rev,
            sampledCurve: samples,
            legacyPercent: 30
        )
        guard let started = target.accept(graySample, token: legacyToken, currentRevision: rev) else {
            return XCTFail("Legacy S-curve target sample should materialize 5 points plus target point")
        }
        XCTAssertTrue(target.activeConvertedLegacy)
        XCTAssertEqual(started.mode, .custom)
        XCTAssertEqual(started.points.count, 6)
        let cancelled = target.cancel()
        XCTAssertEqual(cancelled, ToneCurveSettings())
        XCTAssertFalse(target.activeConvertedLegacy)

        // 参数曲线目标调整：亮度 0.38 落在暗部段 [0.25, 0.50)，上下拖调节 darks。
        let paramToken = target.begin(
            before: .identity,
            channel: .rgb,
            revision: rev,
            sampledCurve: samples,
            isParametric: true
        )
        guard let paramStarted = target.accept(graySample, token: paramToken, currentRevision: rev) else {
            return XCTFail("Parametric target sample should succeed")
        }
        XCTAssertEqual(target.selectedParametricBand, .darks)
        XCTAssertEqual(paramStarted.parametric.darks, 0.0, accuracy: 1e-12)
        guard let paramMoved = target.move(delta: 40) else {
            return XCTFail("Parametric target move should update band")
        }
        XCTAssertEqual(paramMoved.parametric.darks, 20.0, accuracy: 1e-12)
        target.end()

        let staleToken = target.begin(before: .identity, channel: .red, revision: rev, sampledCurve: samples)
        XCTAssertNil(target.accept(graySample, token: staleToken, currentRevision: HSLTargetRevision(source: 3, request: 10)))
    }

    func testCrossPlatformRuleSection8ExactValues() {
        // 8.1 预设点归一化坐标（8 位精度）与容差边界
        let medExpected: [(Double, Double)] = [
            (0.0, 0.0),
            (0.12549020, 0.08627451),
            (0.25098039, 0.21960784),
            (0.50196078, 0.50196078),
            (0.75294118, 0.76862745),
            (1.0, 1.0),
        ]
        let medPts = ToneCurvePointPreset.mediumContrastShape.points
        XCTAssertEqual(medPts.count, 6)
        for (actual, exp) in zip(medPts, medExpected) {
            XCTAssertEqual(actual.x, exp.0, accuracy: 1e-8)
            XCTAssertEqual(actual.y, exp.1, accuracy: 1e-8)
        }
        let nudgedBeyondTolerance = ToneCurvePointPreset.mediumContrastShape.moving(
            index: 2,
            x: medPts[2].x,
            y: 0.219609
        )
        XCTAssertEqual(ToneCurvePointPreset.detect(shape: nudgedBeyondTolerance, legacyPercent: 0), .custom)

        let strongExpected: [(Double, Double)] = [
            (0.0, 0.0),
            (0.12549020, 0.06274510),
            (0.25098039, 0.19607843),
            (0.50196078, 0.50196078),
            (0.75294118, 0.79215686),
            (1.0, 1.0),
        ]
        let strongPts = ToneCurvePointPreset.strongContrastShape.points
        XCTAssertEqual(strongPts.count, 6)
        for (actual, exp) in zip(strongPts, strongExpected) {
            XCTAssertEqual(actual.x, exp.0, accuracy: 1e-8)
            XCTAssertEqual(actual.y, exp.1, accuracy: 1e-8)
        }

        // 8.2 SDR 旧 S 曲线 5 点换算
        let sdrCases: [(Double, [Double])] = [
            (25.0, [0.0, 0.21210709, 0.50947323, 0.78789291, 1.0]),
            (50.0, [0.0, 0.16294494, 0.52176376, 0.83705506, 1.0]),
            (-40.0, [0.0, 0.31660426, 0.48334894, 0.68339574, 1.0]),
            (100.0, [0.0, 0.05000000, 0.55000000, 0.95000000, 1.0]),
        ]
        let expectedXs = [0.0, 0.25, 0.5, 0.75, 1.0]
        for (pct, ys) in sdrCases {
            let converted = ToneCurveShape.fromLegacySCurve(percent: pct, isHDR: false)
            XCTAssertEqual(converted.points.count, 5)
            for i in 0..<5 {
                XCTAssertEqual(converted.points[i].x, expectedXs[i], accuracy: 1e-12)
                XCTAssertEqual(converted.points[i].y, ys[i], accuracy: 1e-8)
            }
        }

        // 8.3 HDR 旧 S 曲线 5 点换算
        let hdrCases: [(Double, [Double])] = [
            (14.0, [0.0, 0.24125000, 0.5, 0.75875000, 1.0]),
            (-80.0, [0.0, 0.30000000, 0.5, 0.70000000, 1.0]),
        ]
        for (pct, ys) in hdrCases {
            let converted = ToneCurveShape.fromLegacySCurve(percent: pct, isHDR: true)
            XCTAssertEqual(converted.points.count, 5)
            for i in 0..<5 {
                XCTAssertEqual(converted.points[i].x, expectedXs[i], accuracy: 1e-12)
                XCTAssertEqual(converted.points[i].y, ys[i], accuracy: 1e-8)
            }
        }

        // 8.4 中途切慢速精确坐标核对
        let pointSession = ToneCurveInputSession()
        var ptCurve = ToneCurveSettings.identity.inserting(x: 0.40, y: 0.40)
        pointSession.configure(.init(
            read: { ptCurve }, selected: 1, scope: "sec8-fine", fine: false, enabled: true,
            isCurrent: { true }, prepare: { true }, begin: { true },
            select: { _ in }, change: { ptCurve = $0 }, end: {}, cancel: {}
        ))
        XCTAssertTrue(pointSession.begin(x: 0.40, y: 0.40, toleranceX: 0.05, toleranceY: 0.05, fine: false))
        pointSession.move(x: 0.50, y: 0.60, fine: false)
        XCTAssertEqual(ptCurve.points[1].x, 0.50, accuracy: 1e-12)
        XCTAssertEqual(ptCurve.points[1].y, 0.60, accuracy: 1e-12)
        pointSession.setFine(true)
        XCTAssertEqual(ptCurve.points[1].x, 0.50, accuracy: 1e-12)
        XCTAssertEqual(ptCurve.points[1].y, 0.60, accuracy: 1e-12)
        pointSession.move(x: 0.50, y: 0.80, fine: true)
        XCTAssertEqual(ptCurve.points[1].x, 0.50, accuracy: 1e-12)
        XCTAssertEqual(ptCurve.points[1].y, 0.65, accuracy: 1e-12)
        pointSession.move(x: 0.50, y: 0.75, fine: false)
        XCTAssertEqual(ptCurve.points[1].x, 0.50, accuracy: 1e-12)
        XCTAssertEqual(ptCurve.points[1].y, 0.60, accuracy: 1e-12)
        pointSession.end()

        // 8.5 方向键步进精确值核对
        var stepCurve = ToneCurveSettings.identity.inserting(x: 0.5, y: 0.5)
        func configStep() {
            pointSession.configure(.init(
                read: { stepCurve }, selected: 1, scope: "sec8-step", fine: false, enabled: true,
                isCurrent: { true }, prepare: { true }, begin: { true },
                select: { _ in }, change: { stepCurve = $0 }, end: {}, cancel: {}
            ))
        }
        configStep(); pointSession.key(vertical: 1, coarse: false)
        configStep(); pointSession.key(vertical: 1, coarse: false)
        configStep(); pointSession.key(vertical: 1, coarse: true)
        XCTAssertEqual(stepCurve.points[1].y, 0.5470588235294118, accuracy: 1e-12)
        let exact12Steps = 0.5 + 12.0 / 255.0
        XCTAssertEqual(Int((exact12Steps * 255.0).rounded()), 140)
        XCTAssertEqual(Int(((0.5 + 11.0 / 255.0) * 255.0).rounded()), 139)

        // 8.6 & 8.7 参数曲线上下拖与分割点边界精确核对
        let paramSession = ToneCurveParametricSession()
        var param = ToneCurveParametric()
        func configParam() {
            paramSession.configure(.init(
                read: { param }, selectedSplit: nil, scope: "sec8-param", fine: false, enabled: true,
                isCurrent: { true }, prepare: { true }, begin: { true },
                selectSplit: { _ in }, change: { param = $0 }, end: {}, cancel: {}
            ))
        }
        configParam()
        XCTAssertTrue(paramSession.begin(x: 0.35, y: 0.40, toleranceX: 0.05, splitHitMaxY: 0.05, fine: false))
        paramSession.move(x: 0.35, y: 0.475, fine: false)
        XCTAssertEqual(param.darks, 50.0, accuracy: 1e-9)
        paramSession.move(x: 0.35, y: 0.535, fine: true)
        XCTAssertEqual(param.darks, 60.0, accuracy: 1e-9)
        paramSession.end()

        XCTAssertEqual(ToneCurveParametric().settingSplit(.shadow, to: 0.60).splitShadow, 0.45, accuracy: 1e-12)
        var narrowMid = ToneCurveParametric()
        narrowMid.splitMidtone = 0.30
        XCTAssertEqual(narrowMid.settingSplit(.shadow, to: 0.40).splitShadow, 0.28, accuracy: 1e-12)

        // 8.8 坐标换算
        let norm186 = 186.0 / 255.0
        XCTAssertEqual(Int((norm186 * 255.0).rounded()), 186)
        XCTAssertEqual(-8.0 + 0.25 * 16.0, -4.00, accuracy: 1e-12)
        XCTAssertEqual(-8.0 + 0.50 * 16.0, 0.00, accuracy: 1e-12)
        XCTAssertEqual(-8.0 + 0.8125 * 16.0, 5.00, accuracy: 1e-12)
    }

    func testCurveTargetLegacySCurveReturnToZeroKeepsFivePointsWhileUntouchedZeroStaysLegacy() {
        var target = CurveTargetInteraction()
        let rev = HSLTargetRevision(source: 7, request: 1)
        let expectedShape = ToneCurveShape.fromLegacySCurve(percent: 45, isHDR: false)
        let p1 = expectedShape.points[1].y
        let nodeSample = HSLTargetSample(
            revision: rev,
            availability: .nearGray,
            rgb: [p1, p1, p1],
            weights: Array(repeating: 0, count: 8),
            preview: true
        )
        let legacySamples = (0...100).map { idx -> ToneCurvePoint in
            let x = Double(idx) / 100.0
            return ToneCurvePoint(x: x, y: ToneCurveShape.evaluateSDRLegacySCurve(at: x, percent: 45))
        }

        // 1) 从未离开过 0 就松手：不换算、完全保持旧 S 曲线模式。
        let idleToken = target.begin(
            before: ToneCurveSettings(),
            channel: .rgb,
            revision: rev,
            sampledCurve: legacySamples,
            legacyPercent: 45
        )
        let idleAccepted = target.accept(nodeSample, token: idleToken, currentRevision: rev)
        XCTAssertFalse(target.activeConvertedLegacy)
        XCTAssertEqual(idleAccepted, ToneCurveSettings())
        let idleZero = target.move(delta: 0)
        XCTAssertFalse(target.activeConvertedLegacy)
        XCTAssertEqual(idleZero, ToneCurveSettings())
        target.end()

        // 2) 命中 5 节点之一后 move(5) 再拖回 move(0)：必须保持已换算的 5 个控制点，不能退回空点 legacy。
        let dragToken = target.begin(
            before: ToneCurveSettings(),
            channel: .rgb,
            revision: rev,
            sampledCurve: legacySamples,
            legacyPercent: 45
        )
        _ = target.accept(nodeSample, token: dragToken, currentRevision: rev)
        XCTAssertEqual(target.selectedPointIndex, 1)
        guard let movedAway = target.move(delta: 5) else {
            return XCTFail("Expected non-nil curve on move(5)")
        }
        XCTAssertTrue(target.activeConvertedLegacy)
        XCTAssertEqual(movedAway.mode, .custom)
        XCTAssertEqual(movedAway.points.count, 5)
        XCTAssertEqual(movedAway.points[1].y, p1 + 5.0 / 200.0, accuracy: 1e-12)

        guard let movedBackToZero = target.move(delta: 0) else {
            return XCTFail("Expected non-nil curve on move(0)")
        }
        XCTAssertTrue(target.activeConvertedLegacy)
        XCTAssertEqual(movedBackToZero.mode, .custom)
        XCTAssertEqual(movedBackToZero.points, expectedShape.points)
        target.end()

        // 3) 取样返回前已发生非零拖动（accept 时 delta != 0），随后拖回 move(0)：同样保持 5 个换算点。
        let preMovedToken = target.begin(
            before: ToneCurveSettings(),
            channel: .rgb,
            revision: rev,
            sampledCurve: legacySamples,
            legacyPercent: 45
        )
        XCTAssertNil(target.move(delta: 5))
        guard let acceptedWithDelta = target.accept(nodeSample, token: preMovedToken, currentRevision: rev) else {
            return XCTFail("Expected non-nil curve on accept with pre-accumulated delta")
        }
        XCTAssertTrue(target.activeConvertedLegacy)
        XCTAssertEqual(acceptedWithDelta.points[1].y, p1 + 5.0 / 200.0, accuracy: 1e-12)
        guard let preMovedBackToZero = target.move(delta: 0) else {
            return XCTFail("Expected non-nil curve on move(0) after pre-moved accept")
        }
        XCTAssertTrue(target.activeConvertedLegacy)
        XCTAssertEqual(preMovedBackToZero.mode, .custom)
        XCTAssertEqual(preMovedBackToZero.points, expectedShape.points)
        target.end()
    }

    func testResolveAlgorithmSwitchMatrixAndResetRequery() {
        // 向量 #1：开关 = 0 时默认新画走 per_channel。
        RawLabCoreBackends.withDefaultNewToneCurveAlgorithm(.perChannel) {
            XCTAssertEqual(
                ToneCurveSettings.resolveAlgorithmForInteraction(before: ToneCurveSettings()),
                .perChannel
            )
        }

        // 向量 #2–#5：开关 = 1 时默认新画走 hue_preserving；已有任何老曲线/旧 S 曲线/HDR/局部蒙版保持 per_channel；重置后再画重查开关。
        RawLabCoreBackends.withDefaultNewToneCurveAlgorithm(.huePreserving) {
            XCTAssertEqual(
                ToneCurveSettings.resolveAlgorithmForInteraction(before: ToneCurveSettings()),
                .huePreserving
            )
            XCTAssertEqual(
                ToneCurveSettings.resolveAlgorithmForInteraction(before: ToneCurveSettings(), legacySCurve: 0.25),
                .perChannel
            )
            let legacyRed = ToneCurveSettings(
                channels: ToneCurveChannels(red: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.6), .init(x: 1, y: 1)]))
            )
            XCTAssertEqual(
                ToneCurveSettings.resolveAlgorithmForInteraction(before: legacyRed),
                .perChannel
            )
            let legacyParam = ToneCurveSettings(parametric: ToneCurveParametric(shadows: 15))
            XCTAssertEqual(
                ToneCurveSettings.resolveAlgorithmForInteraction(before: legacyParam),
                .perChannel
            )
            let legacyLum = ToneCurveSettings(applyToLuminosity: true)
            XCTAssertEqual(
                ToneCurveSettings.resolveAlgorithmForInteraction(before: legacyLum),
                .perChannel
            )
            XCTAssertEqual(
                ToneCurveSettings.resolveAlgorithmForInteraction(before: ToneCurveSettings(), isHDR: true),
                .perChannel
            )
            XCTAssertEqual(
                ToneCurveSettings.resolveAlgorithmForInteraction(before: ToneCurveSettings(), isLocalMask: true),
                .perChannel
            )

            // 老曲线重置回默认后 normalized 清掉新字段，再次编辑重新查总开关得 hue_preserving。
            var curve = ToneCurveSettings(
                mode: .custom,
                points: [.init(x: 0, y: 0), .init(x: 0.4, y: 0.8), .init(x: 0.7, y: 0.2), .init(x: 1, y: 1)],
                algorithm: .huePreserving,
                refineSaturation: 45
            )
            curve.master = ToneCurveShape()
            let resetClean = curve.normalized()
            XCTAssertTrue(resetClean.isDefault)
            XCTAssertEqual(resetClean.algorithm, .perChannel)
            XCTAssertEqual(resetClean.refineSaturation, 100)
            XCTAssertEqual(
                ToneCurveSettings.resolveAlgorithmForInteraction(before: resetClean),
                .huePreserving
            )
        }
    }

    func testHuePreservingDecreasingPointDragMidDragLinearReturnAndParametricAmplitudes() {
        // 向量 #7：下降点移动与方向键越过邻点 y，hue_preserving 原样保留，per_channel 夹住邻点 y。
        let basePoints: [ToneCurvePoint] = [
            .init(x: 0, y: 0), .init(x: 0.30, y: 0.80), .init(x: 0.70, y: 0.50), .init(x: 1, y: 1),
        ]
        let hpShape = ToneCurveShape(mode: .custom, points: basePoints)
        XCTAssertTrue(hpShape.isValid(algorithm: .huePreserving))
        XCTAssertFalse(hpShape.isValid(algorithm: .perChannel))
        let hpMoved = hpShape.moving(index: 2, x: 0.70, y: 0.20, algorithm: .huePreserving)
        XCTAssertEqual(hpMoved.points[2], ToneCurvePoint(x: 0.70, y: 0.20))

        let pcBase = ToneCurveShape(mode: .custom, points: [
            .init(x: 0, y: 0), .init(x: 0.30, y: 0.80), .init(x: 0.70, y: 0.85), .init(x: 1, y: 1),
        ])
        let pcMoved = pcBase.moving(index: 2, x: 0.70, y: 0.20, algorithm: .perChannel)
        XCTAssertEqual(pcMoved.points[2].y, 0.80, accuracy: 1e-12)

        RawLabCoreBackends.withDefaultNewToneCurveAlgorithm(.huePreserving) {
            // 点曲线一次拖动中途回到直线 (0.5, 0.5) 又拉到下降位置 (0.5, 0.15)：结果与直接拉到 (0.5, 0.15) 完全一致。
            func runPointDrag(viaLinearMidpoint: Bool) -> ToneCurveSettings {
                let session = ToneCurveInputSession()
                var value = ToneCurveSettings()
                var selected: Int? = nil
                session.configure(.init(
                    read: { value },
                    selected: selected,
                    scope: "hp-point-drag",
                    fine: false,
                    enabled: true,
                    isCurrent: { true },
                    prepare: { true },
                    begin: { true },
                    select: { selected = $0 },
                    change: { value = $0.normalized() },
                    end: {},
                    cancel: {}
                ))
                XCTAssertTrue(session.begin(x: 0.5, y: 0.5, toleranceX: 0.04, toleranceY: 0.04))
                if viaLinearMidpoint {
                    session.move(x: 0.5, y: 0.8)
                    session.move(x: 0.5, y: 0.5)
                }
                session.move(x: 0.5, y: 0.15)
                session.end()
                return value
            }
            let viaLinear = runPointDrag(viaLinearMidpoint: true)
            let direct = runPointDrag(viaLinearMidpoint: false)
            XCTAssertEqual(viaLinear, direct)
            XCTAssertEqual(viaLinear.algorithm, .huePreserving)
            XCTAssertEqual(viaLinear.points[1].y, 0.15, accuracy: 1e-12)

            // 方向键把第 2 点拉低到比第 1 点（端点抬高到 0.30）更低的位置。
            let keySession = ToneCurveInputSession()
            var keyCurve = ToneCurveSettings(
                mode: .custom,
                points: [.init(x: 0, y: 0.30), .init(x: 0.5, y: 0.31), .init(x: 1, y: 1)],
                algorithm: .huePreserving
            )
            keySession.configure(.init(
                read: { keyCurve },
                selected: 1,
                scope: "hp-key",
                fine: false,
                enabled: true,
                isCurrent: { true },
                prepare: { true },
                begin: { true },
                select: { _ in },
                change: { keyCurve = $0 },
                end: {},
                cancel: {}
            ))
            keySession.key(vertical: -1, coarse: true)
            XCTAssertLessThan(keyCurve.points[1].y, keyCurve.points[0].y)

            // 向量 #6 & #9：参数曲线新跟手常数 0.125 / 0.23 / 0.25 / 0.14，且中途 0 -> +30 -> 0 -> -30 保持新算法。
            XCTAssertEqual(ToneCurveParametricBand.shadows.nominalAmplitude(for: .huePreserving), 0.125, accuracy: 1e-12)
            XCTAssertEqual(ToneCurveParametricBand.darks.nominalAmplitude(for: .huePreserving), 0.23, accuracy: 1e-12)
            XCTAssertEqual(ToneCurveParametricBand.lights.nominalAmplitude(for: .huePreserving), 0.25, accuracy: 1e-12)
            XCTAssertEqual(ToneCurveParametricBand.highlights.nominalAmplitude(for: .huePreserving), 0.14, accuracy: 1e-12)

            var blockCurve = ToneCurveSettings()
            let pSession = ToneCurveParametricSession()
            func configParam() {
                pSession.configure(.init(
                    read: { blockCurve.parametric },
                    selectedSplit: nil,
                    scope: "hp-param",
                    fine: false,
                    enabled: true,
                    readBlockSettings: { blockCurve },
                    isCurrent: { true },
                    prepare: { true },
                    begin: { true },
                    selectSplit: { _ in },
                    activeBandChanged: { _ in },
                    change: { blockCurve.parametric = $0 },
                    changeWithAlgorithm: { nextParam, algo in
                        blockCurve.algorithm = algo
                        blockCurve.parametric = nextParam
                        blockCurve = blockCurve.normalized()
                    },
                    end: {},
                    cancel: {}
                ))
            }
            configParam()
            XCTAssertTrue(pSession.begin(x: 0.35, y: 0.40, toleranceX: 0.05, splitHitMaxY: 0.06))
            pSession.move(x: 0.35, y: 0.40 + 0.23 * 0.30)
            XCTAssertEqual(blockCurve.parametric.darks, 30.0, accuracy: 1e-9)
            XCTAssertEqual(blockCurve.algorithm, .huePreserving)
            // 拖回 0（整块曲线短暂回到默认 normalized），未松手继续往下拉到 -30：必须维持 hue_preserving 与 A = 0.23！
            pSession.move(x: 0.35, y: 0.40)
            XCTAssertTrue(blockCurve.isDefault)
            pSession.move(x: 0.35, y: 0.40 - 0.23 * 0.30)
            pSession.end()
            XCTAssertEqual(blockCurve.parametric.darks, -30.0, accuracy: 1e-9)
            XCTAssertEqual(blockCurve.algorithm, .huePreserving)

            // 核对四段位移公式向量 #9。
            let vector9: [(Double, Double, KeyPath<ToneCurveParametric, Double>, Double)] = [
                (0.10, -0.0625, \.shadows, -50.0),
                (0.35, +0.1150, \.darks, +50.0),
                (0.60, -0.1000, \.lights, -40.0),
                (0.85, +0.0700, \.highlights, +50.0),
            ]
            for (px, dy, kp, expected) in vector9 {
                blockCurve = ToneCurveSettings()
                configParam()
                XCTAssertTrue(pSession.begin(x: px, y: 0.50, toleranceX: 0.05, splitHitMaxY: 0.06))
                pSession.move(x: px, y: 0.50 + dy)
                pSession.end()
                XCTAssertEqual(blockCurve.parametric[keyPath: kp], expected, accuracy: 1e-9)
                XCTAssertEqual(blockCurve.algorithm, .huePreserving)
            }
        }
    }

    func testTargetToolLeftmostRootOnNonMonotoneCurveAndSwitchResolution() {
        // 向量 #10：非单调采样折线 [(0,0),(0.30,0.75),(0.60,0.25),(1,1)] 在 yOut = 0.50 处有 3 个解 [0.20, 0.45, 0.7333]，必须取最左解 0.20。
        let nonMonoSamples: [ToneCurvePoint] = [
            .init(x: 0.00, y: 0.00),
            .init(x: 0.30, y: 0.75),
            .init(x: 0.60, y: 0.25),
            .init(x: 1.00, y: 1.00),
        ]
        let rev = HSLTargetRevision(source: 11, request: 2)
        let midGray = HSLTargetSample(
            revision: rev,
            availability: .nearGray,
            rgb: [0.50, 0.50, 0.50],
            weights: Array(repeating: 0, count: 8),
            preview: false
        )
        let beforeHP = ToneCurveSettings(
            mode: .custom,
            points: nonMonoSamples,
            algorithm: .huePreserving
        )
        var target = CurveTargetInteraction()
        let tok = target.begin(before: beforeHP, channel: .rgb, revision: rev, sampledCurve: nonMonoSamples)
        guard let accepted = target.accept(midGray, token: tok, currentRevision: rev),
              let selIdx = target.selectedPointIndex else {
            return XCTFail("Non-monotone target sample must succeed")
        }
        XCTAssertEqual(accepted.points[selIdx].x, 0.20, accuracy: 1e-9)
        XCTAssertEqual(accepted.algorithm, .huePreserving)
        // 可往下拖低到比右边点甚至左边点更低（不夹邻点 y）
        guard let draggedLow = target.move(delta: -120) else {
            return XCTFail("Target drag on hue_preserving curve must succeed")
        }
        XCTAssertEqual(draggedLow.points[selIdx].y, 0.0, accuracy: 1e-9)
        target.end()

        // 开关 = 1 时，全新照片用目标工具拖点自动采用 hue_preserving；带旧 S 曲线的照片保持 per_channel。
        RawLabCoreBackends.withDefaultNewToneCurveAlgorithm(.huePreserving) {
            let linearSamples = [ToneCurvePoint(x: 0, y: 0), ToneCurvePoint(x: 1, y: 1)]
            var freshTarget = CurveTargetInteraction()
            let freshTok = freshTarget.begin(before: ToneCurveSettings(), channel: .rgb, revision: rev, sampledCurve: linearSamples)
            let freshAccepted = freshTarget.accept(midGray, token: freshTok, currentRevision: rev)
            XCTAssertEqual(freshAccepted?.algorithm, .huePreserving)
            freshTarget.end()

            var legacySTarget = CurveTargetInteraction()
            let sTok = legacySTarget.begin(
                before: ToneCurveSettings(),
                channel: .rgb,
                revision: rev,
                sampledCurve: linearSamples,
                legacyPercent: 25
            )
            _ = legacySTarget.accept(midGray, token: sTok, currentRevision: rev)
            let sMoved = legacySTarget.move(delta: 10)
            XCTAssertEqual(sMoved?.algorithm, .perChannel)
            legacySTarget.end()
        }
    }
}
