import Foundation
import XCTest
@testable import RawLabKit
@testable import RawLabNativeTypes

/// 模拟 0.20.0 版的曲线解码器（只允许 5 个旧键且要求纵坐标非递减），用于验证旧版遇到 v30 新记录干净报错。
private struct Release020ToneCurveSettings: Decodable {
    private struct Key: CodingKey {
        let stringValue: String
        var intValue: Int? { nil }
        init?(stringValue: String) { self.stringValue = stringValue }
        init?(intValue: Int) { nil }
    }
    enum CodingKeys: String, CodingKey {
        case mode, points, channels
        case applyToLuminosity = "apply_to_luminosity"
        case parametric
    }
    init(from decoder: Decoder) throws {
        let keys = try decoder.container(keyedBy: Key.self)
        let names = Set(keys.allKeys.map(\.stringValue))
        guard names.isSuperset(of: ["mode", "points"]),
              names.isSubset(of: ["mode", "points", "channels", "apply_to_luminosity", "parametric"]) else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "0.20.0 rejects unknown curve fields"))
        }
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let mode = try c.decode(ToneCurveMode.self, forKey: .mode)
        let pts = try c.decode([ToneCurvePoint].self, forKey: .points)
        let shape = ToneCurveShape(mode: mode, points: pts)
        guard shape.isValid(algorithm: .perChannel) else {
            throw DecodingError.dataCorruptedError(forKey: .points, in: c, debugDescription: "0.20.0 rejects decreasing points")
        }
        if c.contains(.channels) {
            _ = try c.decode(ToneCurveChannels.self, forKey: .channels)
        }
        if c.contains(.applyToLuminosity) {
            _ = try c.decode(Bool.self, forKey: .applyToLuminosity)
        }
        if c.contains(.parametric) {
            _ = try c.decode(ToneCurveParametric.self, forKey: .parametric)
        }
    }
}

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

    func testFixtureAnd25LegacyCurvesByteIdenticalRoundTrip() throws {
        let sortedEncoder = JSONEncoder()
        sortedEncoder.outputFormatting = [.sortedKeys, .withoutEscapingSlashes]
        let decoder = JSONDecoder()

        // 1. 原始 JSON 字节级往返（默认、多点、RGB 分通道、仅明度、参数曲线、内移端点）：一字节不多写。
        let rawCanonicalLegacyPayloads: [String] = [
            #"{"mode":"legacy","points":[]}"#,
            #"{"mode":"custom","points":[[0,0],[0.25,0.2],[0.75,0.85],[1,1]]}"#,
            #"{"apply_to_luminosity":true,"channels":{"blue":{"mode":"custom","points":[[0,0],[0.5,0.375],[1,1]]},"green":{"mode":"custom","points":[[0,0],[0.5,0.525],[1,1]]},"red":{"mode":"custom","points":[[0,0],[0.5,0.625],[1,1]]}},"mode":"custom","parametric":{"darks":-10,"highlights":-15,"lights":20,"shadows":25,"split_highlight":0.8,"split_midtone":0.5,"split_shadow":0.2},"points":[[0,0],[0.25,0.3],[0.75,0.8],[1,1]]}"#,
            #"{"mode":"custom","points":[[0.125,0.0625],[0.5,0.5],[0.875,0.9375]]}"#,
        ]
        for raw in rawCanonicalLegacyPayloads {
            let inputBytes = Data(raw.utf8)
            let parsed = try decoder.decode(ToneCurveSettings.self, from: inputBytes)
            XCTAssertEqual(parsed.algorithm, .perChannel)
            XCTAssertEqual(parsed.refineSaturation, 100.0)
            let outputBytes = try sortedEncoder.encode(parsed)
            XCTAssertEqual(String(decoding: outputBytes, as: UTF8.self), raw)
            XCTAssertEqual(outputBytes, inputBytes)
        }

        // 2. Shared/fixtures/edit-records-v1.json 里所有带曲线的记录（SDR 与 HDR）：读进写出逐字节一致，无新字段。
        let fixtureURL = RawLabKitTestSupport.repoRoot.appendingPathComponent("Shared/fixtures/edit-records-v1.json")
        let root = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(contentsOf: fixtureURL)) as? [String: Any])
        let records = try XCTUnwrap(root["roundtrip_records"] as? [[String: Any]])
        var checkedFixtureCurves = 0
        for rec in records {
            for sectionKey in ["sdr_values", "hdr_values"] {
                guard let vals = rec[sectionKey] as? [String: Any],
                      vals["light.curve"] != nil || vals["light.s_curve"] != nil || vals["light.curve.parametric"] != nil else {
                    continue
                }
                checkedFixtureCurves += 1
                var curve = ToneCurveSettings()
                if let cDict = vals["light.curve"] as? [String: Any] {
                    let cData = try JSONSerialization.data(withJSONObject: cDict, options: [.sortedKeys])
                    curve = try decoder.decode(ToneCurveSettings.self, from: cData)
                }
                if let lum = vals["light.curve.apply_to_luminosity"] as? Bool {
                    curve.applyToLuminosity = lum
                }
                if let pDict = vals["light.curve.parametric"] as? [String: Any] {
                    let pData = try JSONSerialization.data(withJSONObject: pDict, options: [.sortedKeys])
                    curve.parametric = try decoder.decode(ToneCurveParametric.self, from: pData)
                }
                let encoded1 = try sortedEncoder.encode(curve)
                let text1 = String(decoding: encoded1, as: UTF8.self)
                XCTAssertFalse(text1.contains("algorithm"), "Legacy fixture curve emitted algorithm: \(text1)")
                XCTAssertFalse(text1.contains("refine_saturation"), "Legacy fixture curve emitted refine_saturation: \(text1)")
                let roundTripped = try decoder.decode(ToneCurveSettings.self, from: encoded1)
                let encoded2 = try sortedEncoder.encode(roundTripped)
                XCTAssertEqual(encoded2, encoded1)
            }
        }
        XCTAssertGreaterThanOrEqual(checkedFixtureCurves, 6)

        // 3. 任务单 260 的 25 组老曲线（5 种曲线形态 × 处理版本 1..5 = 25 组），在两种总开关状态下均逐字节不变。
        let legacyShapes: [(String, Double, ToneCurveSettings)] = [
            ("white_custom", 0.0, ToneCurveSettings(
                mode: .custom,
                points: [.init(x: 0, y: 0), .init(x: 0.25, y: 0.18), .init(x: 0.75, y: 0.84), .init(x: 1, y: 1)]
            )),
            ("rgb_channels", 0.0, ToneCurveSettings(
                channels: ToneCurveChannels(
                    red: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.62), .init(x: 1, y: 1)]),
                    green: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.48), .init(x: 1, y: 1)]),
                    blue: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.38), .init(x: 1, y: 1)])
                )
            )),
            ("parametric_splits", 0.0, ToneCurveSettings(
                parametric: ToneCurveParametric(
                    highlights: -20, lights: 25, darks: -15, shadows: 30,
                    splitShadow: 0.20, splitMidtone: 0.50, splitHighlight: 0.80
                )
            )),
            ("legacy_s_curve", 0.45, ToneCurveSettings()),
            ("custom_apply_luminosity", 0.0, ToneCurveSettings(
                mode: .custom,
                points: [.init(x: 0, y: 0), .init(x: 0.3, y: 0.15), .init(x: 0.7, y: 0.88), .init(x: 1, y: 1)],
                applyToLuminosity: true
            )),
        ]

        let processingVersions: [ProcessingIdentity] = [.legacy, .c5, .v3, .v4, .v5]
        var baselines: [String: (v2: Data, v1: Data, recipe: Data, rfb1: Data)] = [:]
        for switchAlgo in [ToneCurveAlgorithm.perChannel, .huePreserving] {
            try RawLabCoreBackends.withDefaultNewToneCurveAlgorithm(switchAlgo) {
                for proc in processingVersions {
                    let pv = proc.version
                    for (name, sCurve, curve) in legacyShapes {
                        var adj = Adjustments()
                        adj.processing = proc
                        adj.exposureMode = .sensor
                        adj.toneCurve = sCurve
                        adj.curveSettings = curve

                        let v2Data = try EditRecordCodec.encoder(legacyV1: false).encode(adj)
                        let v2Reloaded = try EditRecordCodec.decoder(flavor: .mac).decode(Adjustments.self, from: v2Data)
                        let v2ReEncoded = try EditRecordCodec.encoder(legacyV1: false).encode(v2Reloaded)
                        XCTAssertEqual(v2ReEncoded, v2Data)
                        XCTAssertFalse(String(decoding: v2Data, as: UTF8.self).contains("hue_preserving"))
                        XCTAssertFalse(String(decoding: v2Data, as: UTF8.self).contains("refine_saturation"))

                        let v1Data = try EditRecordCodec.encoder(legacyV1: true).encode(adj)
                        let v1Reloaded = try EditRecordCodec.decoder(flavor: .mac).decode(Adjustments.self, from: v1Data)
                        let v1ReEncoded = try EditRecordCodec.encoder(legacyV1: true).encode(v1Reloaded)
                        XCTAssertEqual(v1ReEncoded, v1Data)

                        let recipeJSON = try adj.sdrSessionStateJSON(isRaster: true)
                        let recipeData = Data(recipeJSON.utf8)
                        XCTAssertFalse(recipeJSON.contains("\"schema_version\":30"))
                        XCTAssertFalse(recipeJSON.contains("algorithm"))
                        XCTAssertFalse(recipeJSON.contains("refine_saturation"))

                        let rfb1 = RFB1ParamEncoder.encodeFullSnapshot(try RFB1Snapshot.sdr(adj, isRaster: true))
                        let key = "\(pv)-\(name)"
                        if let expected = baselines[key] {
                            XCTAssertEqual(v2Data, expected.v2)
                            XCTAssertEqual(v1Data, expected.v1)
                            XCTAssertEqual(recipeData, expected.recipe)
                            XCTAssertEqual(rfb1, expected.rfb1)
                        } else {
                            baselines[key] = (v2Data, v1Data, recipeData, rfb1)
                        }
                    }
                }
            }
        }
        XCTAssertEqual(baselines.count, 25)
    }

    func testRelease020SwiftDecoderCleanlyRejectsNewRecordsAndPreservesRawBytes() throws {
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.sortedKeys]
        let decoder = JSONDecoder()

        let v30Variants: [ToneCurveSettings] = [
            ToneCurveSettings(
                mode: .custom,
                points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.65), .init(x: 1, y: 1)],
                algorithm: .huePreserving
            ),
            ToneCurveSettings(
                mode: .custom,
                points: [.init(x: 0, y: 0), .init(x: 0.35, y: 0.8), .init(x: 0.65, y: 0.2), .init(x: 1, y: 1)],
                algorithm: .huePreserving,
                refineSaturation: 60
            ),
            ToneCurveSettings(
                parametric: ToneCurveParametric(shadows: 35),
                algorithm: .huePreserving
            ),
        ]
        for variant in v30Variants {
            let bytes = try encoder.encode(variant)
            XCTAssertEqual(try decoder.decode(ToneCurveSettings.self, from: bytes), variant)
            XCTAssertThrowsError(try decoder.decode(Release020ToneCurveSettings.self, from: bytes)) { error in
                guard case DecodingError.dataCorrupted = error else {
                    return XCTFail("Expected DecodingError.dataCorrupted from 0.20.0 decoder, got \(error)")
                }
            }
        }

        // 验证存储隔离：某条记录因未识别的曲线新键被解码器拒绝时，干净报 UnusableEditRecordError，且改同库其他照片绝不丢字段覆写。
        let tempRoot = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-020-reject-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: tempRoot, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: tempRoot) }

        let macDir = tempRoot.appendingPathComponent("mac-edits", isDirectory: true)
        try FileManager.default.createDirectory(at: macDir, withIntermediateDirectories: true)
        let photoDir = tempRoot.appendingPathComponent("photos", isDirectory: true)
        try FileManager.default.createDirectory(at: photoDir, withIntermediateDirectories: true)
        let healthyPhoto = photoDir.appendingPathComponent("healthy.ARW")
        let futurePhoto = photoDir.appendingPathComponent("future.ARW")
        try Data("raw-healthy".utf8).write(to: healthyPhoto)
        try Data("raw-future".utf8).write(to: futurePhoto)

        let macStore = try MacEditPersistence(directory: macDir)
        try macStore.save([healthyPhoto, futurePhoto], state: MacPhotoEditState(settings: Adjustments(), filmID: ""))

        let macEditsFile = macDir.appendingPathComponent("edits.json")
        var macDoc = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(contentsOf: macEditsFile)) as? [String: Any])
        var macRecords = try XCTUnwrap(macDoc["records"] as? [String: Any])
        let futureKey = try OriginalFileIdentity(futurePhoto).path
        var futureEntry = try XCTUnwrap(macRecords[futureKey] as? [String: Any])
        var futureState = try XCTUnwrap(futureEntry["state"] as? [String: Any])
        var futureSettings = try XCTUnwrap(futureState["settings"] as? [String: Any])
        // 对齐 0.20.0 遇到未知曲线子键（algorithm / refine_saturation）的情形：注入封闭对象未知键验证隔离与零覆写。
        futureSettings["toneCurveConfig"] = [
            "mode": "custom",
            "points": [[0.0, 0.0], [0.35, 0.8], [0.65, 0.2], [1.0, 1.0]],
            "algorithm": "hue_preserving",
            "refine_saturation": 55.0,
            "future_v31_curve_key": true,
        ]
        futureState["settings"] = futureSettings
        futureEntry["state"] = futureState
        macRecords[futureKey] = futureEntry
        macDoc["records"] = macRecords
        try JSONSerialization.data(withJSONObject: macDoc, options: [.sortedKeys]).write(to: macEditsFile)

        let reloadedStore = try MacEditPersistence(directory: macDir)
        XCTAssertThrowsError(try reloadedStore.readState(for: futurePhoto)) { err in
            XCTAssertTrue(err is UnusableEditRecordError)
        }
        var editedHealthy = Adjustments()
        editedHealthy.exposure = 0.75
        try reloadedStore.save(healthyPhoto, state: MacPhotoEditState(settings: editedHealthy, filmID: ""))

        let afterDoc = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(contentsOf: macEditsFile)) as? [String: Any])
        let afterFuture = try XCTUnwrap((afterDoc["records"] as? [String: Any])?[futureKey] as? [String: Any])
        let afterTC = try XCTUnwrap(((afterFuture["state"] as? [String: Any])?["settings"] as? [String: Any])?["toneCurveConfig"] as? [String: Any])
        XCTAssertEqual(afterTC["algorithm"] as? String, "hue_preserving")
        XCTAssertEqual(afterTC["refine_saturation"] as? Double, 55.0)
    }

    func testRefinementScaleCurveParityAndRFB1BinaryWireFormat() throws {
        // 1. 规则文档第 8 组核对向量：Refinement::scaleCurve(0.6) 与核心一致。
        let rawPoints: [ToneCurvePoint] = [
            .init(x: 0.08, y: 0.20),
            .init(x: 0.35, y: 0.80),
            .init(x: 0.65, y: 0.20),
            .init(x: 0.92, y: 0.85),
        ]
        let hpCurve = ToneCurveSettings(
            mode: .custom,
            points: rawPoints,
            algorithm: .huePreserving,
            refineSaturation: 50
        )
        let hpScaled = hpCurve.scaled(by: 0.6)
        XCTAssertEqual(hpScaled.algorithm, .huePreserving)
        XCTAssertEqual(hpScaled.refineSaturation, 50, accuracy: 1e-12)
        let expectedHP: [(Double, Double)] = [(0.048, 0.12), (0.35, 0.62), (0.65, 0.38), (0.952, 0.91)]
        for (pt, exp) in zip(hpScaled.points, expectedHP) {
            XCTAssertEqual(pt.x, exp.0, accuracy: 1e-12)
            XCTAssertEqual(pt.y, exp.1, accuracy: 1e-12)
        }
        let hpScaledVal = try AdjustmentTransferRefinement.scaled(hpCurve.transferValue, field: .curve, by: 0.6)
        let hpLogical = try AdjustmentTransferRefinement.logical(
            hpScaledVal,
            field: .curve,
            strength: 0.6,
            preserving: ToneCurveSettings().transferValue
        )
        XCTAssertTrue(AdjustmentTransferRefinement.equivalent(hpLogical, hpCurve.transferValue, field: .curve))

        // 老算法下若第 3 点缩后低于第 2 点则必须非递减夹平。
        let pcMonotone = ToneCurveShape(mode: .custom, points: [
            .init(x: 0.08, y: 0.20), .init(x: 0.35, y: 0.80), .init(x: 0.65, y: 0.80), .init(x: 0.92, y: 0.85),
        ])
        let pcScaled = pcMonotone.scaled(by: 1.5, algorithm: .perChannel)
        XCTAssertTrue(pcScaled.isValid(algorithm: .perChannel))

        // 2. RFB1 二进制标签检查：0x0210 必须是 U32（valueType == 1，4 字节小端），0x0211 是 F32（valueType == 3，4 字节）。
        struct ParsedTLV {
            let type: UInt8
            let flags: UInt8
            let bytes: [UInt8]
        }
        func parseRFB1(_ frame: Data) -> [UInt16: ParsedTLV] {
            let bytes = [UInt8](frame)
            guard bytes.count >= 16 else { return [:] }
            let count = UInt32(bytes[8]) | (UInt32(bytes[9]) << 8) | (UInt32(bytes[10]) << 16) | (UInt32(bytes[11]) << 24)
            var off = 16
            var map: [UInt16: ParsedTLV] = [:]
            for _ in 0..<count {
                guard off + 8 <= bytes.count else { break }
                let tag = UInt16(bytes[off]) | (UInt16(bytes[off + 1]) << 8)
                let vType = bytes[off + 2]
                let flags = bytes[off + 3]
                let vLen = Int(UInt32(bytes[off + 4]) | (UInt32(bytes[off + 5]) << 8) | (UInt32(bytes[off + 6]) << 16) | (UInt32(bytes[off + 7]) << 24))
                off += 8
                guard off + vLen <= bytes.count else { break }
                map[tag] = ParsedTLV(type: vType, flags: flags, bytes: Array(bytes[off..<(off + vLen)]))
                off += vLen
            }
            return map
        }

        var legacyAdj = Adjustments()
        legacyAdj.curveSettings = ToneCurveSettings(
            mode: .custom,
            points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.6), .init(x: 1, y: 1)]
        )
        let legacySnap = try RFB1Snapshot.sdr(legacyAdj, isRaster: true)
        let legacyTags = parseRFB1(RFB1ParamEncoder.encodeFullSnapshot(legacySnap))
        XCTAssertNil(legacyTags[0x0210])
        XCTAssertNil(legacyTags[0x0211])

        var hp100Adj = Adjustments()
        hp100Adj.curveSettings = ToneCurveSettings(
            mode: .custom,
            points: rawPoints,
            algorithm: .huePreserving,
            refineSaturation: 100
        )
        let hp100Snap = try RFB1Snapshot.sdr(hp100Adj, isRaster: true)
        XCTAssertEqual(hp100Snap.schemaVersion, 30)
        let hp100Tags = parseRFB1(RFB1ParamEncoder.encodeFullSnapshot(hp100Snap))
        let algTag100 = try XCTUnwrap(hp100Tags[0x0210])
        XCTAssertEqual(algTag100.type, RFB1ValueType.u32.rawValue)
        XCTAssertEqual(algTag100.bytes, [1, 0, 0, 0])
        XCTAssertNil(hp100Tags[0x0211])

        var hp42Adj = hp100Adj
        hp42Adj.curveSettings.refineSaturation = 42.5
        let hp42Snap = try RFB1Snapshot.sdr(hp42Adj, isRaster: true)
        let hp42Tags = parseRFB1(RFB1ParamEncoder.encodeFullSnapshot(hp42Snap))
        XCTAssertEqual(hp42Tags[0x0210]?.bytes, [1, 0, 0, 0])
        let satTag = try XCTUnwrap(hp42Tags[0x0211])
        XCTAssertEqual(satTag.type, RFB1ValueType.f32.rawValue)
        XCTAssertEqual(satTag.bytes.count, 4)

        let patchBackToLegacy = try XCTUnwrap(RFB1ParamEncoder.encodePatch(from: hp42Snap, to: legacySnap))
        let patchTags = parseRFB1(patchBackToLegacy)
        XCTAssertEqual(patchTags[0x0210]?.type, RFB1ValueType.u32.rawValue)
        XCTAssertEqual(patchTags[0x0210]?.bytes, [0, 0, 0, 0])
        XCTAssertNil(patchTags[0x0211])
    }
}
