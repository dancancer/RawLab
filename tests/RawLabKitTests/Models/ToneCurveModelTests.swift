import Foundation
import XCTest
@testable import RawLabKit

final class ToneCurveModelTests: XCTestCase {
    func testToneCurveEditingEncodingValidationAndScaling() throws {
        XCTAssertTrue(ToneCurveSettings().isDefault)
        var curve = ToneCurveSettings.identity
        XCTAssertFalse(curve.isDefault)
        XCTAssertTrue(curve.isIdentity)
        XCTAssertTrue(curve.isValid)

        curve = curve.inserting(x: 0.25, y: 0.12)
        curve = curve.inserting(x: 0.75, y: 0.88)
        XCTAssertEqual(curve.points.count, 4)
        XCTAssertEqual(curve.points[1], ToneCurvePoint(x: 0.25, y: 0.12))

        let moved = curve.moving(index: 1, x: 0.9, y: 1)
        XCTAssertTrue(moved.isValid)
        XCTAssertLessThan(moved.points[1].x, moved.points[2].x)
        XCTAssertEqual(moved.points[1].y, moved.points[2].y)

        XCTAssertTrue(curve.isEndpoint(0))
        XCTAssertTrue(curve.isEndpoint(3))
        XCTAssertFalse(curve.isInterior(0))
        XCTAssertTrue(curve.canMoveX(0))
        XCTAssertTrue(curve.canMoveX(3))
        XCTAssertTrue(curve.canMoveY(0))
        XCTAssertTrue(curve.canMoveY(3))

        let liftBlack = curve.moving(index: 0, x: 0.1, y: 0.08)
        XCTAssertEqual(liftBlack.points[0], ToneCurvePoint(x: 0.1, y: 0.08))
        let clampedBlack = curve.moving(index: 0, x: 0.5, y: 0.5)
        XCTAssertLessThan(clampedBlack.points[0].x, curve.points[1].x)
        XCTAssertEqual(clampedBlack.points[0].y, curve.points[1].y)
        let dropWhite = curve.moving(index: 3, x: 0.9, y: 0.92)
        XCTAssertEqual(dropWhite.points[3], ToneCurvePoint(x: 0.9, y: 0.92))
        let clampedWhite = curve.moving(index: 3, x: 0.2, y: 0.2)
        XCTAssertGreaterThan(clampedWhite.points[3].x, curve.points[2].x)
        XCTAssertEqual(clampedWhite.points[3].y, curve.points[2].y)
        XCTAssertEqual(curve.removing(index: 3), curve)
        XCTAssertEqual(curve.removing(index: 1).points.count, 3)
        XCTAssertEqual(curve.inserting(x: 0.25, y: 0.5), curve)
        XCTAssertEqual(curve.moving(index: 1, x: .nan, y: 0), curve)

        let bytes = try JSONEncoder().encode(curve)
        XCTAssertEqual(try JSONDecoder().decode(ToneCurveSettings.self, from: bytes), curve)

        for invalid in [
            #"{"mode":"custom","points":[[-0.1,0],[1,1]]}"#,
            #"{"mode":"custom","points":[[0,0],[1.1,1]]}"#,
            #"{"mode":"custom","points":[[0,0],[0.5,0.7],[0.6,0.5],[1,1]]}"#,
            #"{"mode":"custom","points":[[0,0],[0.5,0.2],[0.5,0.7],[1,1]]}"#,
            #"{"mode":"legacy","points":[[0,0],[1,1]]}"#,
            #"{"mode":"future","points":[]}"#,
            #"{"mode":"legacy","points":[],"future":0}"#,
            #"{"mode":"custom","points":[[0,0],[1,1,1]]}"#
        ] {
            XCTAssertThrowsError(try JSONDecoder().decode(ToneCurveSettings.self, from: Data(invalid.utf8)))
        }

        var full = ToneCurveSettings.identity
        for i in 1...31 {
            full = full.inserting(x: Double(i) / 32, y: Double(i) / 32)
        }
        XCTAssertEqual(full.points.count, 33)
        XCTAssertEqual(full.inserting(x: 0.01, y: 0.01), full)

        let tiny = ToneCurveSettings(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 2e-320, y: 4e-320), .init(x: 1, y: 1)])
        XCTAssertTrue(tiny.isValid)

        let flat = ToneCurveSettings(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 0.2, y: 0.8), .init(x: 0.4, y: 0.8), .init(x: 1, y: 1)])
        for original in [curve, flat, tiny, full] {
            for strength in [0.0, 0.1, 0.5, 1, 1.5, 2] {
                let scaled = original.scaled(by: strength)
                XCTAssertTrue(scaled.isValid)
                if strength == 0 { XCTAssertTrue(scaled.isIdentity) }
                if strength == 1 { XCTAssertEqual(scaled, original) }
            }
        }

        let doubled = flat.scaled(by: 2)
        XCTAssertEqual(doubled.points.map(\.x), flat.points.map(\.x))
        XCTAssertEqual(doubled.points.map(\.y), [0, 1, 1, 1])

        let unpinned = ToneCurveSettings(
            mode: .custom,
            points: [.init(x: 0, y: 0.125), .init(x: 0.5, y: 0.55), .init(x: 1, y: 0.875)],
            applyToLuminosity: true,
            parametric: ToneCurveParametric(highlights: -10, lights: 15, darks: -5, shadows: 20, splitShadow: 0.2, splitMidtone: 0.5, splitHighlight: 0.8)
        )
        XCTAssertTrue(unpinned.isValid)
        XCTAssertTrue(unpinned.hasV2Extensions)
        XCTAssertFalse(curve.hasV2Extensions)
        XCTAssertTrue(ToneCurveSettings(mode: .custom, points: [.init(x: 0, y: 0.2), .init(x: 1, y: 1)]).hasV2Extensions)
        XCTAssertTrue(ToneCurveSettings(mode: .custom, points: [.init(x: 0.1, y: 0), .init(x: 1, y: 1)]).hasV2Extensions)
        XCTAssertTrue(ToneCurveSettings(channels: ToneCurveChannels(
            red: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 1, y: 0.9)])
        )).hasV2Extensions)
        XCTAssertTrue(ToneCurveSettings(channels: ToneCurveChannels(
            red: ToneCurveShape(mode: .custom, points: [.init(x: 0.1, y: 0), .init(x: 1, y: 1)])
        )).hasV2Extensions)
        let diagInset = ToneCurveSettings(mode: .custom, points: [.init(x: 0.1, y: 0.1), .init(x: 0.9, y: 0.9)])
        XCTAssertFalse(diagInset.isIdentity)
        XCTAssertGreaterThan(diagInset.progress, 0)
        let insertedOutside = diagInset.inserting(x: 0.05, y: 0.05).inserting(x: 0.95, y: 0.95)
        XCTAssertEqual(insertedOutside.points.first, ToneCurvePoint(x: 0.05, y: 0.05))
        XCTAssertEqual(insertedOutside.points.last, ToneCurvePoint(x: 0.95, y: 0.95))
        let encodedUnpinned = try JSONEncoder().encode(unpinned)
        XCTAssertEqual(try JSONDecoder().decode(ToneCurveSettings.self, from: encodedUnpinned), unpinned)
        XCTAssertFalse(ToneCurveParametric(splitShadow: 0.4, splitMidtone: 0.41, splitHighlight: 0.75).isValid)

        let freeX = ToneCurveSettings(mode: .custom, points: [.init(x: 0.12, y: 0.08), .init(x: 0.5, y: 0.55), .init(x: 0.88, y: 0.92)])
        let freeXHalf = freeX.scaled(by: 0.5)
        XCTAssertEqual(freeXHalf.points[0].x, 0.06, accuracy: 1e-12)
        XCTAssertEqual(freeXHalf.points[0].y, 0.04, accuracy: 1e-12)
        XCTAssertEqual(freeXHalf.points[2].x, 0.94, accuracy: 1e-12)
        XCTAssertEqual(freeXHalf.points[2].y, 0.96, accuracy: 1e-12)
        let logicalFreeX = try AdjustmentTransferRefinement.logical(freeXHalf.transferValue, field: .curve, strength: 0.5, preserving: ToneCurveSettings().transferValue)
        XCTAssertTrue(AdjustmentTransferRefinement.equivalent(logicalFreeX, freeX.transferValue, field: .curve))
        let crossingTwoPoint = ToneCurveSettings(mode: .custom, points: [.init(x: 0.4, y: 0.2), .init(x: 0.7, y: 0.9)]).scaled(by: 2.0)
        XCTAssertTrue(crossingTwoPoint.isValid)
        XCTAssertLessThan(crossingTwoPoint.points[0].x, crossingTwoPoint.points[1].x)

        let unpinnedZero = unpinned.scaled(by: 0)
        XCTAssertTrue(unpinnedZero.isIdentity)
        let unpinnedHalf = unpinned.scaled(by: 0.5)
        XCTAssertEqual(unpinnedHalf.points[0].y, 0.0625, accuracy: 1e-12)
        XCTAssertEqual(unpinnedHalf.points[2].y, 0.9375, accuracy: 1e-12)
        XCTAssertEqual(unpinnedHalf.parametric.shadows, 10, accuracy: 1e-12)
        let unpinnedDouble = unpinned.scaled(by: 2.0)
        XCTAssertEqual(unpinnedDouble.points[0].y, 0.25, accuracy: 1e-12)
        XCTAssertEqual(unpinnedDouble.points[2].y, 0.75, accuracy: 1e-12)
        XCTAssertEqual(unpinnedDouble.parametric.shadows, 40, accuracy: 1e-12)

        let scaledParam = try AdjustmentTransferRefinement.scaled(unpinned.parametric.transferValue, field: .curveParametric, by: 0.5)
        let invertedParam = try AdjustmentTransferRefinement.logical(scaledParam, field: .curveParametric, strength: 0.5, preserving: ToneCurveParametric().transferValue)
        XCTAssertTrue(AdjustmentTransferRefinement.equivalent(invertedParam, unpinned.parametric.transferValue, field: .curveParametric))
    }

    func testScaledToZeroNormalizesHuePreservingParametricAndDetachesRecipe() throws {
        let paramOnlyNew = ToneCurveSettings(
            parametric: ToneCurveParametric(highlights: -25, shadows: 40),
            algorithm: .huePreserving,
            refineSaturation: 60
        )
        let zeroScaled = paramOnlyNew.scaled(by: 0)
        XCTAssertTrue(zeroScaled.isDefault)
        XCTAssertEqual(zeroScaled.algorithm, .perChannel)
        XCTAssertEqual(zeroScaled.refineSaturation, ToneCurveSettings.defaultRefineSaturation)

        var adj = Adjustments()
        adj.resolveWhiteBalance(WhiteBalance(temperature: 5500, tint: 0))
        adj.masterRecipeID = MasterRecipe.hamadaDaylightV2.id
        adj.masterRecipeSettingsVersion = 5
        adj.strength = 0.0
        adj.curveSettings = paramOnlyNew
        let ctx = EditorAdjustmentContext(isRaw: true, defaultExposureMode: adj.exposureMode, neutralFilmID: "", analogAvailable: true)
        let detached = try adj.detachingRecipeForReset(context: ctx)
        XCTAssertTrue(detached.curveSettings.isDefault)
    }

    func testLegacyPhotosWithParametricMovedSplitsAndRedChannelStillDetachForReset() throws {
        let movedSplitParam = ToneCurveParametric(
            highlights: -25, lights: 35, darks: -15, shadows: 80,
            splitShadow: 0.18, splitMidtone: 0.46, splitHighlight: 0.82
        )
        let redShapes: [ToneCurveShape] = [
            ToneCurveShape(mode: .custom, points: [
                .init(x: 0, y: 0), .init(x: 0.25, y: 0.18), .init(x: 0.75, y: 0.86), .init(x: 1, y: 1),
            ]),
            ToneCurveShape(mode: .custom, points: [
                .init(x: 0.08, y: 0.05), .init(x: 0.50, y: 0.72), .init(x: 0.92, y: 0.95),
            ]),
        ]
        for isRaw in [true, false] {
            for version in [3, 4, 5] {
                for strength in [0.0, 0.5, 1.0, 1.5] {
                    for applyLum in [false, true] {
                        for red in redShapes {
                            var adj = Adjustments()
                            if isRaw {
                                adj.resolveWhiteBalance(WhiteBalance(temperature: 5400, tint: 4))
                            } else {
                                adj.exposureMode = .sensor
                            }
                            adj.masterRecipeID = MasterRecipe.hamadaDaylightV2.id
                            adj.masterRecipeSettingsVersion = version
                            adj.strength = strength
                            adj.toneCurve = 0.30
                            adj.curveSettings = ToneCurveSettings(
                                channels: ToneCurveChannels(red: red),
                                applyToLuminosity: applyLum,
                                parametric: movedSplitParam,
                                algorithm: .perChannel
                            )
                            let ctx = EditorAdjustmentContext(
                                isRaw: isRaw,
                                defaultExposureMode: adj.exposureMode,
                                neutralFilmID: "",
                                analogAvailable: true
                            )
                            let detached = try adj.detachingRecipeForReset(context: ctx)
                            XCTAssertEqual(detached.curveSettings.algorithm, .perChannel)
                            XCTAssertNil(detached.masterRecipeID)
                        }
                    }
                }
            }
        }
    }
}
