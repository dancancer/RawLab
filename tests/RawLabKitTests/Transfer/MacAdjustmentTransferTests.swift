import Foundation
import XCTest
@testable import RawLabKit
@testable import RawLabNativeTypes

final class MacAdjustmentTransferTests: XCTestCase {
    private var legacyRecipe: MasterRecipe {
        let data = try! JSONEncoder().encode(MasterRecipe.recipe(for: "hamada_daylight_v2")!)
        var row = try! JSONSerialization.jsonObject(with: data) as! [String: Any]
        for key in ["settingsVersion", "tone", "atmosphere", "grading", "curve", "opticalDiffusion", "filmEmulsion"] { row.removeValue(forKey: key) }
        return try! JSONDecoder().decode(MasterRecipe.self, from: JSONSerialization.data(withJSONObject: row))
    }

    private var v5Recipe: MasterRecipe {
        let data = try! JSONEncoder().encode(MasterRecipe.recipe(for: "hamada_daylight_v2")!)
        var row = try! JSONSerialization.jsonObject(with: data) as! [String: Any]
        row["settingsVersion"] = 5
        row.removeValue(forKey: "opticalDiffusion")
        row.removeValue(forKey: "filmEmulsion")
        return try! JSONDecoder().decode(MasterRecipe.self, from: JSONSerialization.data(withJSONObject: row))
    }

    private func assertRejects(
        _ message: String,
        file: StaticString = #filePath,
        line: UInt = #line,
        _ operation: () throws -> Void
    ) {
        XCTAssertThrowsError(try operation(), message, file: file, line: line)
    }

    private func state(_ settings: Adjustments = Adjustments(), film: String = "") -> MacPhotoEditState {
        MacPhotoEditState(settings: settings, filmID: film, masterRecipeID: settings.masterRecipeID)
    }

    private var raw: MacAdjustmentTransferContext {
        MacAdjustmentTransferContext(
            identifier: "photo-A",
            isRaw: true,
            availableLookIDs: ["builtin:PROVIA.cube", "recipe:hamada_daylight_v2"]
        )
    }

    private func request(_ state: MacPhotoEditState) -> sony2fuji_request {
        var request = sony2fuji_request()
        state.settings.apply(to: &request)
        return request
    }

    private func matchesValue(_ actual: AdjustmentTransferValue?, _ expected: AdjustmentTransferValue, tolerance: Double = 1e-6) -> Bool {
        guard let actual else { return false }
        switch (actual, expected) {
        case (.null, .null): return true
        case let (.boolean(a), .boolean(b)): return a == b
        case let (.string(a), .string(b)): return a == b
        case let (.number(a), .number(b)): return abs(a - b) <= tolerance
        case let (.array(a), .array(b)):
            return a.count == b.count && zip(a, b).allSatisfy { matchesValue($0, $1, tolerance: tolerance) }
        case let (.object(a), .object(b)):
            return a.keys == b.keys && b.allSatisfy { matchesValue(a[$0.key], $0.value, tolerance: tolerance) }
        default: return false
        }
    }

    private func errorReason(_ error: Error) -> String {
        switch error as? AdjustmentTransferError {
        case .invalidPayload: return "invalid_payload"
        case .incompatible: return "incompatible"
        case .unrepresentable: return "unrepresentable"
        case .missingLook: return "missing_look"
        default: return "other"
        }
    }

    func testAtmospherePersistence() throws {
        let input = Data("{\"atmosphere\":{\"clarity\":-37.25,\"dehaze\":42.5}}".utf8)
        let settings = try JSONDecoder().decode(Adjustments.self, from: input)
        let json = try JSONSerialization.jsonObject(with: JSONEncoder().encode(settings)) as! [String: Any]
        let atmosphere = json["atmosphere"] as? [String: Double]
        XCTAssertEqual(atmosphere, ["clarity": -37.25, "dehaze": 42.5], "Atmosphere values survive a persisted edit round trip")
    }

    func testAtmosphereControls() throws {
        var source = Adjustments.newRaw
        source.clarity = -37.251234; source.dehaze = 42.5
        let restored = try JSONDecoder().decode(Adjustments.self, from: JSONEncoder().encode(source))
        XCTAssertEqual(restored, source, "Atmosphere precision survives persistence")
        let old = try JSONDecoder().decode(Adjustments.self, from: Data("{}".utf8))
        XCTAssertTrue(old.atmosphere == nil && old.atmosphereSettings.isIdentity, "Missing atmosphere extension is identity")
        let zero = try JSONDecoder().decode(Adjustments.self, from: Data("{\"atmosphere\":{\"clarity\":0,\"dehaze\":0}}".utf8))
        XCTAssertNil(zero.atmosphere, "Explicit identity atmosphere normalizes to absent storage")
        for invalid in [-100.001, 100.001] {
            for field in ["clarity", "dehaze"] {
                assertRejects("Out-of-range atmosphere is rejected on load") {
                    let json = try JSONSerialization.data(withJSONObject: ["atmosphere": ["clarity": field == "clarity" ? invalid : 0, "dehaze": field == "dehaze" ? invalid : 0]])
                    _ = try JSONDecoder().decode(Adjustments.self, from: json)
                }
            }
        }
        let fields: Set<AdjustmentTransferField> = [.clarity, .dehaze]
        let modified = try MacAdjustmentTransfer.capture(scope: .modified, snapshot: state(source), context: raw)
        XCTAssertEqual(modified.fields, fields, "Modified scope contains exactly the atmosphere changes")
        let standard = try MacAdjustmentTransfer.capture(scope: .standard, snapshot: state(source), context: raw)
        XCTAssertTrue(fields.isSubset(of: standard.fields) && fields.allSatisfy { $0.group == "effects" }, "Atmosphere belongs to standard and effects scopes")
        XCTAssertEqual(
            try MacAdjustmentTransfer.prepare(payload: modified, target: state(), context: raw).settings.atmosphereSettings,
            source.atmosphereSettings,
            "Atmosphere paste retains exact values"
        )
        var target = Adjustments(); target.clarity = 71; target.dehaze = -29
        let partial = try MacAdjustmentTransfer.capture(scope: .custom([.dehaze]), snapshot: state(source), context: raw)
        let merged = try MacAdjustmentTransfer.prepare(payload: partial, target: state(target), context: raw)
        XCTAssertTrue(merged.settings.clarity == 71 && merged.settings.dehaze == 42.5, "Partial paste preserves unselected clarity")
        let legacy = try MacAdjustmentTransfer.capture(scope: .custom([.exposure]), snapshot: state(), context: raw)
        XCTAssertEqual(
            try MacAdjustmentTransfer.prepare(payload: legacy, target: state(target), context: raw).settings.atmosphereSettings,
            target.atmosphereSettings,
            "Legacy payload preserves target atmosphere"
        )
        source.applyMasterRecipe(legacyRecipe); source.strength = 0
        target.applyMasterRecipe(legacyRecipe); target.strength = 0
        let recipe = try MacAdjustmentTransfer.capture(scope: .custom(fields), snapshot: state(source), context: raw)
        XCTAssertEqual(
            try MacAdjustmentTransfer.prepare(payload: recipe, target: state(target), context: raw).settings.atmosphereSettings,
            source.atmosphereSettings,
            "Atmosphere is independent of zero recipe strength"
        )
        var effects = Adjustments(); effects.clarity = 31; effects.dehaze = -23; effects.vibrance = 19
        let resetContext = MacEditorAdjustmentContext(isRaw: false, defaultExposureMode: .sensor, neutralFilmID: "", analogAvailable: true)
        XCTAssertTrue(MacEditorAdjustmentRules.isModified(scope: .group(.effects), snapshot: state(effects), context: resetContext), "Atmosphere-only edits mark effects group modified")
        if case .candidate(let reset) = MacEditorAdjustmentRules.prepareReset(scope: .group(.effects), snapshot: state(effects), context: resetContext) {
            XCTAssertTrue(reset.settings.atmosphereSettings.isIdentity && reset.settings.vibrance == 19, "Effects reset clears atmosphere and preserves color")
        } else {
            XCTFail("Atmosphere reset must prepare a candidate")
        }
    }

    func testToneControls() throws {
        var source = Adjustments.newRaw
        source.blackPoint = -37.25; source.whitePoint = 42.5; source.vibrance = 18.125
        let restored = try JSONDecoder().decode(Adjustments.self, from: JSONEncoder().encode(source))
        XCTAssertEqual(restored, source, "Tone controls persist as one optional object")
        let old = try JSONDecoder().decode(Adjustments.self, from: Data("{}".utf8))
        XCTAssertTrue(old.toneControls == nil && old.toneSettings.isIdentity, "Legacy missing tone object retains identity")
        for invalid in [-100.1, 100.1] {
            assertRejects("Persisted tone values outside the UI range are rejected") {
                _ = try JSONDecoder().decode(Adjustments.self, from: Data("{\"toneControls\":{\"blackPoint\":\(invalid),\"whitePoint\":0,\"vibrance\":0}}".utf8))
            }
        }
        let fields: Set<AdjustmentTransferField> = [.blackPoint, .whitePoint, .vibrance]
        let modified = try MacAdjustmentTransfer.capture(scope: .modified, snapshot: state(source), context: raw)
        XCTAssertEqual(modified.fields, fields, "Modified scope includes exactly the changed tone fields")
        let standard = try MacAdjustmentTransfer.capture(scope: .standard, snapshot: state(source), context: raw)
        XCTAssertTrue(fields.isSubset(of: standard.fields), "Standard copy includes all tone fields")
        let applied = try MacAdjustmentTransfer.prepare(payload: modified, target: state(), context: raw)
        XCTAssertEqual(applied.settings.toneSettings, source.toneSettings, "Tone transfer keeps exact UI units")
        var target = Adjustments()
        target.blackPoint = 71; target.whitePoint = -29; target.vibrance = -63
        let partial = try MacAdjustmentTransfer.capture(scope: .custom([.whitePoint]), snapshot: state(source), context: raw)
        let merged = try MacAdjustmentTransfer.prepare(payload: partial, target: state(target), context: raw)
        XCTAssertTrue(
            merged.settings.blackPoint == 71 && merged.settings.whitePoint == 42.5 && merged.settings.vibrance == -63,
            "Partial tone paste preserves unselected target fields"
        )
        let legacy = try MacAdjustmentTransfer.capture(scope: .custom([.exposure]), snapshot: state(), context: raw)
        XCTAssertEqual(
            try MacAdjustmentTransfer.prepare(payload: legacy, target: state(target), context: raw).settings.toneSettings,
            target.toneSettings,
            "Legacy payload omitting tone fields does not reset target tone"
        )
        source.applyMasterRecipe(legacyRecipe)
        source.strength = 0
        target.applyMasterRecipe(legacyRecipe)
        target.strength = 0
        let recipeCopy = try MacAdjustmentTransfer.capture(scope: .custom(fields), snapshot: state(source), context: raw)
        let recipeMerged = try MacAdjustmentTransfer.prepare(payload: recipeCopy, target: state(target), context: raw)
        XCTAssertEqual(
            recipeMerged.settings.toneSettings,
            source.toneSettings,
            "Tone controls remain independent of source and target recipe strength, including zero"
        )
        var resetSource = source
        resetSource.setTransferRecipe(nil)
        let resetContext = MacEditorAdjustmentContext(isRaw: false, defaultExposureMode: .sensor, neutralFilmID: "", analogAvailable: true)
        let snapshot = state(resetSource)
        XCTAssertTrue(
            MacEditorAdjustmentRules.isModified(scope: .group(.light), snapshot: snapshot, context: resetContext) &&
                MacEditorAdjustmentRules.isModified(scope: .tool(.vibrance), snapshot: snapshot, context: resetContext),
            "New controls participate in group and tool modified state"
        )
        if case .candidate(let reset) = MacEditorAdjustmentRules.prepareReset(scope: .group(.light), snapshot: snapshot, context: resetContext) {
            XCTAssertTrue(
                reset.settings.blackPoint == 0 && reset.settings.whitePoint == 0 && reset.settings.vibrance == 18.125,
                "Light reset clears black and white point while preserving vibrance"
            )
        } else {
            XCTFail("Tone light reset must prepare a candidate")
        }
        resetSource.reset(.color)
        XCTAssertTrue(resetSource.vibrance == 0 && resetSource.blackPoint == -37.25, "Color reset clears vibrance and preserves black point")
        XCTAssertTrue(
            AdjustmentTransferField.blackPoint.group == "light" && AdjustmentTransferField.whitePoint.group == "light" &&
                AdjustmentTransferField.vibrance.group == "color",
            "Tone controls appear in light and color copy groups"
        )
    }

    func testColorGrading() throws {
        var source = Adjustments.newRaw
        source.gradingSettings[.shadows] = ColorGradingWheel(hue: 231.25, saturation: 0)
        source.gradingSettings[.midtones] = ColorGradingWheel(hue: 110.125, saturation: 32.375)
        source.gradingSettings[.highlights] = ColorGradingWheel(hue: 359.999999, saturation: 99.5)
        let restored = try JSONDecoder().decode(Adjustments.self, from: JSONEncoder().encode(source))
        XCTAssertEqual(restored, source, "All grading values persist exactly, including pending hue")
        let old = try JSONDecoder().decode(Adjustments.self, from: Data("{}".utf8))
        XCTAssertTrue(old.colorGrading == nil && old.gradingSettings.isDefault, "Old settings missing grading remain default")
        let zeroJSON = try JSONSerialization.data(withJSONObject: ["colorGrading": ["shadows": ["hue": 0, "saturation": 0],
            "midtones": ["hue": 0, "saturation": 0], "highlights": ["hue": 0, "saturation": 0]]])
        XCTAssertNil(
            try JSONDecoder().decode(Adjustments.self, from: zeroJSON).colorGrading,
            "Explicit all-zero grading normalizes to the same storage default"
        )
        XCTAssertTrue(
            ColorGradingWheel.inputHue(360) == 0 && ColorGradingWheel.inputHue(-1) == nil &&
                ColorGradingWheel.inputHue(361) == nil,
            "Only the UI hue endpoint wraps; out-of-range input is rejected"
        )
        let pending = ColorGradingWheel(hue: 215, saturation: 0)
        XCTAssertTrue(
            pending.isIdentity && !pending.isDefault && pending.moving(toX: 0, y: 0) == pending,
            "Wheel center preserves pending hue without affecting pixels"
        )
        for (x, y, expected) in [(1.0, 0.0, 0.0), (0, 1, 90), (-1, 0, 180), (0, -1, 270)] {
            let wheel = pending.moving(toX: x, y: y)
            XCTAssertTrue(wheel.hue == expected && wheel.saturation == 100, "Wheel coordinates follow the shared clockwise hue convention")
        }
        let fine = ColorGradingDrag(initial: ColorGradingWheel(hue: 0, saturation: 20), originX: 0.8, originY: 0.4, fine: true)
        XCTAssertTrue(
            fine.value(x: 0.8, y: 0.4) == fine.initial && abs(fine.value(x: 1.2, y: 0.4).saturation - 30) < 1e-6,
            "Fine drag starts at the existing handle and scales pointer movement by one quarter"
        )
        XCTAssertEqual(pending.moving(toX: 1, y: -Double.leastNonzeroMagnitude).hue, 0, "Internal negative angle rounding stays canonical")
        let fields: Set<AdjustmentTransferField> = [.gradingShadows, .gradingMidtones, .gradingHighlights]
        let captured = try MacAdjustmentTransfer.capture(scope: .modified, snapshot: state(source), context: raw)
        XCTAssertEqual(captured.fields, fields, "Modified copy includes complete grading objects and pending hue")
        XCTAssertTrue(
            fields.isSubset(of: try MacAdjustmentTransfer.capture(scope: .standard, snapshot: state(source), context: raw).fields),
            "Standard copy includes all three grading zones"
        )
        let roundTrip = try JSONDecoder().decode(AdjustmentTransferPayload.self, from: JSONEncoder().encode(captured))
        XCTAssertEqual(roundTrip, captured, "Grading payload JSON round-trips exactly")
        var target = Adjustments()
        target.gradingSettings[.shadows] = ColorGradingWheel(hue: 80, saturation: 75)
        target.gradingSettings[.highlights] = ColorGradingWheel(hue: 50, saturation: 15.125)
        let partial = try MacAdjustmentTransfer.capture(scope: .custom([.gradingMidtones]), snapshot: state(source), context: raw)
        let merged = try MacAdjustmentTransfer.prepare(payload: partial, target: state(target), context: raw)
        XCTAssertTrue(
            merged.settings.gradingSettings.midtones == source.gradingSettings.midtones &&
                merged.settings.gradingSettings.shadows == target.gradingSettings.shadows &&
                merged.settings.gradingSettings.highlights == target.gradingSettings.highlights,
            "Partial grading paste preserves both unselected zones"
        )
        let legacy = try MacAdjustmentTransfer.capture(scope: .custom([.exposure]), snapshot: state(), context: raw)
        XCTAssertEqual(
            try MacAdjustmentTransfer.prepare(payload: legacy, target: state(target), context: raw).settings.gradingSettings,
            target.gradingSettings,
            "Old payloads do not reset grading"
        )
        source.applyMasterRecipe(legacyRecipe)
        target.applyMasterRecipe(legacyRecipe)
        source.strength = 0; target.strength = 0
        let recipeCopy = try MacAdjustmentTransfer.capture(scope: .custom(fields), snapshot: state(source), context: raw)
        XCTAssertEqual(
            try MacAdjustmentTransfer.prepare(payload: recipeCopy, target: state(target), context: raw).settings.gradingSettings,
            source.gradingSettings,
            "Grading is independent of recipe strength, including zero"
        )
        let valid: [String: Any] = ["shadows": ["hue": 231.25, "saturation": 0],
            "midtones": ["hue": 0, "saturation": 0], "highlights": ["hue": 0, "saturation": 0]]
        for wheel in [["hue": -0.1, "saturation": 0], ["hue": 360, "saturation": 0], ["hue": 0, "saturation": 100.01],
                      ["hue": 0], ["hue": 0, "saturation": 0, "lightness": 0]] {
            var invalid = valid; invalid["shadows"] = wheel
            assertRejects("Persisted grading rejects incomplete, unknown and out-of-range wheel fields") {
                _ = try JSONDecoder().decode(Adjustments.self, from: JSONSerialization.data(withJSONObject: ["colorGrading": invalid]))
            }
            assertRejects("Transfer rejects incomplete, unknown and out-of-range wheel fields") {
                let value = AdjustmentTransferValue.object(wheel.mapValues { .number($0) })
                _ = try AdjustmentTransferPayload(source: captured.source, values: [AdjustmentTransferField.gradingShadows.rawValue: value])
            }
        }
        var incomplete = valid; incomplete.removeValue(forKey: "midtones")
        assertRejects("Persisted grading requires all three zones when the object is present") {
            _ = try JSONDecoder().decode(Adjustments.self, from: JSONSerialization.data(withJSONObject: ["colorGrading": incomplete]))
        }
        var resetSource = Adjustments()
        resetSource.gradingSettings = source.gradingSettings
        let context = MacEditorAdjustmentContext(isRaw: false, defaultExposureMode: .sensor, neutralFilmID: "", analogAvailable: true)
        let snapshot = state(resetSource)
        if case .candidate(let reset) = MacEditorAdjustmentRules.prepareReset(scope: .gradingZone(.midtones), snapshot: snapshot, context: context) {
            XCTAssertTrue(
                reset.settings.gradingSettings.midtones.isDefault && reset.settings.gradingSettings.shadows == source.gradingSettings.shadows &&
                    reset.settings.gradingSettings.highlights == source.gradingSettings.highlights,
                "Zone reset preserves sibling precision"
            )
        } else {
            XCTFail("Expected grading zone reset")
        }
        var globalResetSource = source.gradingSettings
        globalResetSource.global = ColorGradingWheel(hue: 45, saturation: 28, luminance: -18)
        globalResetSource.blending = 72
        globalResetSource.balance = 24
        var globalAdjustments = Adjustments()
        globalAdjustments.gradingSettings = globalResetSource
        let globalSnapshot = state(globalAdjustments)
        if case .candidate(let reset) = MacEditorAdjustmentRules.prepareReset(scope: .gradingGlobal, snapshot: globalSnapshot, context: context) {
            XCTAssertTrue(
                reset.settings.gradingSettings.global.isDefault &&
                    reset.settings.gradingSettings.shadows == globalResetSource.shadows &&
                    reset.settings.gradingSettings.blending == 72 &&
                    reset.settings.gradingSettings.balance == 24,
                "Mac gradingGlobal reset clears only global wheel and retains S/M/H, blending, and balance"
            )
        } else {
            XCTFail("Expected Mac gradingGlobal reset")
        }
        for scope in [EditorResetScope.allGrading, .group(.color), .tool(.colorGrading)] {
            if case .candidate(let reset) = MacEditorAdjustmentRules.prepareReset(scope: scope, snapshot: snapshot, context: context) {
                XCTAssertTrue(reset.settings.gradingSettings.isDefault, "Tool and color-group resets clear every grading value")
            } else {
                XCTFail("Expected grading reset")
            }
        }
    }

    func testPendingGradingHuePersistence() throws {
        let pendingHue = Data(#"{"colorGrading":{"shadows":{"hue":231.25,"saturation":0},"midtones":{"hue":0,"saturation":0},"highlights":{"hue":0,"saturation":0}}}"#.utf8)
        let gradingRestored = try JSONDecoder().decode(Adjustments.self, from: pendingHue)
        let gradingJSON = try JSONSerialization.jsonObject(with: JSONEncoder().encode(gradingRestored)) as! [String: Any]
        XCTAssertNotNil(gradingJSON["colorGrading"], "Pending grading hue survives a persisted edit even with zero saturation")
    }

    func testToneCurve() throws {
        var source = Adjustments()
        source.toneCurve = 0.65
        source.curveSettings = ToneCurveSettings.identity.inserting(x: 0.25, y: 0.12).inserting(x: 0.75, y: 0.88)
        let restored = try JSONDecoder().decode(Adjustments.self, from: JSONEncoder().encode(source))
        XCTAssertEqual(restored, source, "Curve mode, binary64 points and inactive legacy scalar persist")
        let modified = try MacAdjustmentTransfer.capture(scope: .modified, snapshot: state(source), context: raw)
        XCTAssertTrue(modified.fields.contains(.curve) && modified.fields.contains(.sCurve), "Modified scope keeps curve and inactive legacy scalar")
        let partial = try MacAdjustmentTransfer.capture(scope: .custom([.curve]), snapshot: state(source), context: raw)
        var target = Adjustments()
        target.toneCurve = -0.25
        let merged = try MacAdjustmentTransfer.prepare(payload: partial, target: state(target), context: raw)
        XCTAssertTrue(
            merged.settings.curveSettings == source.curveSettings && merged.settings.toneCurve == -0.25,
            "Pasting curve mode and points preserves unselected legacy scalar"
        )
        let scalar = try MacAdjustmentTransfer.capture(scope: .custom([.sCurve]), snapshot: state(target), context: raw)
        let legacyOnly = try MacAdjustmentTransfer.prepare(payload: scalar, target: state(source), context: raw)
        XCTAssertTrue(
            legacyOnly.settings.curveSettings == source.curveSettings && legacyOnly.settings.toneCurve == -0.25,
            "Old scalar-only payload preserves unselected custom curve mode"
        )
        let bytes = try JSONEncoder().encode(partial)
        XCTAssertEqual(try JSONDecoder().decode(AdjustmentTransferPayload.self, from: bytes), partial, "Curve payload round trip")
        var bad = source
        bad.curveSettings.points[1].x = 0
        assertRejects("Invalid native curve cannot enter a transfer") {
            _ = try MacAdjustmentTransfer.capture(scope: .custom([.curve]), snapshot: state(bad), context: raw)
        }
    }

    func testAIDenoiseBoundary() throws {
        var source = Adjustments(); source.aiDenoiseEnabled = true; source.exposure = 0.5
        assertRejects("All scope cannot silently omit active AI denoising") {
            _ = try MacAdjustmentTransfer.capture(scope: .all, snapshot: state(source), context: raw)
        }
        assertRejects("Modified scope cannot silently omit active AI denoising") {
            _ = try MacAdjustmentTransfer.capture(scope: .modified, snapshot: state(source), context: raw)
        }
        let exposure = try MacAdjustmentTransfer.capture(scope: .custom([.exposure]), snapshot: state(source), context: raw)
        var target = Adjustments(); target.aiDenoiseEnabled = true
        let result = try MacAdjustmentTransfer.prepare(payload: exposure, target: state(target), context: raw)
        XCTAssertTrue(
            result.settings.aiDenoiseEnabled && result.settings.exposure == 0.5,
            "Explicit ordinary fields preserve unselected target AI state"
        )
        let denoise = try MacAdjustmentTransfer.capture(scope: .custom([.chromaDenoise]), snapshot: state(), context: raw)
        XCTAssertEqual(
            try MacAdjustmentTransfer.prepare(payload: denoise, target: state(target), context: raw),
            state(target),
            "Neutral denoise paste preserves the AI target without creating a change"
        )
        XCTAssertEqual(
            try MacAdjustmentTransfer.prepare(payload: denoise, target: state(), context: raw),
            state(),
            "Existing AI-off denoise behavior remains unchanged"
        )
    }

    func testPostRGBCompatibility() throws {
        let key = "detail.denoise.post_rgb"
        let source = AdjustmentTransferSource(identifier: "ios-photo", isRaw: true, processingVersion: 2, recipe: nil)
        let zero = try AdjustmentTransferPayload(source: source, values: [key: .number(0)])
        let before = state()
        XCTAssertEqual(
            try MacAdjustmentTransfer.prepare(payload: zero, target: before, context: raw),
            before,
            "Post-RGB zero is representable without changing Mac denoise"
        )
        let legacy = try AdjustmentTransferPayload(source: source, values: [key: .number(0.25)])
        var ignored: [AdjustmentTransferNotice] = []
        var noticing = raw
        noticing.transferNotices = { ignored.append($0) }
        XCTAssertEqual(
            try MacAdjustmentTransfer.prepare(payload: legacy, target: before, context: noticing),
            before,
            "Post-RGB denoise is ignored on Mac SDR and never maps to RAW FBDD"
        )
        XCTAssertEqual(
            Set(ignored),
            [.ignoredPostRGBDenoise, .retainedTargetProcessingVersion],
            "Ignored post-RGB and retained processing version are each reported once"
        )
        let all = try MacAdjustmentTransfer.capture(scope: .all, snapshot: before, context: raw)
        XCTAssertEqual(all.values[key], .number(0), "Mac all scope explicitly captures supported post-RGB zero")
        assertRejects("Out-of-range post-RGB requests are rejected") {
            _ = try AdjustmentTransferPayload(source: source, values: [key: .number(1.1)])
        }
        assertRejects("Raster cannot claim an active post-RGB request") {
            _ = try AdjustmentTransferPayload(
                source: .init(identifier: "png", isRaw: false, processingVersion: 2, recipe: nil),
                values: [key: .number(0.25)]
            )
        }
    }

    func testCopyFromV4DetailOffKeepsTargetProcessingIdentity() throws {
        var source = Adjustments()
        source.processing = .v4
        source.rawDetail = false
        source.exposure = 0.4
        let payload = try MacAdjustmentTransfer.capture(scope: .all, snapshot: state(source), context: raw)
        XCTAssertEqual(payload.source.processingVersion, 4)
        XCTAssertFalse(try String(decoding: JSONEncoder().encode(payload), as: UTF8.self).contains("raw_detail"))
        var v3Target = Adjustments()
        v3Target.processing = .v3
        let pasted = try MacAdjustmentTransfer.prepare(payload: payload, target: state(v3Target), context: raw)
        XCTAssertEqual(pasted.settings.processing, .v3)
        XCTAssertTrue(pasted.settings.rawDetail)
        XCTAssertEqual(pasted.settings.exposure, 0.4)

        var v4OffTarget = Adjustments()
        v4OffTarget.processing = .v4
        v4OffTarget.rawDetail = false
        let fromV3 = try MacAdjustmentTransfer.capture(scope: .all, snapshot: state(v3Target), context: raw)
        let kept = try MacAdjustmentTransfer.prepare(payload: fromV3, target: state(v4OffTarget), context: raw)
        XCTAssertEqual(kept.settings.processing, .v4)
        XCTAssertFalse(kept.settings.rawDetail, "the target keeps its own RAW detail choice")
    }

    func testIgnoreNoticesAndVersion() throws {
        var notices = [AdjustmentTransferNotice]()
        var context = raw
        context.transferNotices = { notices.append($0) }
        var target = Adjustments()
        target.resolveRawNoiseReductionSupport(true)
        let oldSource = AdjustmentTransferSource(identifier: "old-photo", isRaw: true, processingVersion: 1, recipe: nil)
        let payload = try AdjustmentTransferPayload(source: oldSource, values: [
            "light.exposure": .number(0.33), "detail.denoise.raw_level": .number(1), "detail.denoise.post_rgb": .number(0.5)])
        let result = try MacAdjustmentTransfer.prepare(payload: payload, target: state(target), context: context)
        XCTAssertTrue(
            result.settings.exposure == 0.33 && result.settings.rawNoiseReduction == 1 &&
                result.settings.processing == .current,
            "Mac applies raw_level, ignores post_rgb and keeps the target processing version on mismatch"
        )
        XCTAssertEqual(
            notices,
            [.retainedTargetProcessingVersion, .ignoredPostRGBDenoise],
            "Mac reports the retained processing version first and the ignored post-RGB key once"
        )
        var silentNotices = [AdjustmentTransferNotice]()
        var quiet = raw
        quiet.transferNotices = { silentNotices.append($0) }
        let currentSource = AdjustmentTransferSource(identifier: "new-photo", isRaw: true, processingVersion: ProcessingIdentity.current.version, recipe: nil)
        let silent = try AdjustmentTransferPayload(source: currentSource, values: ["detail.denoise.post_rgb": .number(0)])
        _ = try MacAdjustmentTransfer.prepare(payload: silent, target: state(target), context: quiet)
        XCTAssertTrue(silentNotices.isEmpty, "Matching processing version and zero placeholders prompt nothing")
    }

    func testScopesAndFreeze() throws {
        var source = Adjustments.newRaw
        source.exposure = 1.25
        source.contrast = 1.2
        source.geometry = GeometrySettings()
        source.geometry?.straightenDegrees = 3
        source.resolveWhiteBalance(WhiteBalance(temperature: 5123, tint: 17))
        var hsl = HSLSettings()
        XCTAssertTrue(hsl.setExact(.hue, channel: 0, value: 12.375), "Exact HSL accepts valid fractional values")
        source.hsl = hsl
        let standard = try MacAdjustmentTransfer.capture(scope: .standard, snapshot: state(source), context: raw)
        XCTAssertTrue(!standard.fields.contains(.cropX) && standard.fields.isDisjoint(with: AdjustmentTransferField.lensFields), "Default excludes geometry and lens")
        let all = try MacAdjustmentTransfer.capture(scope: .all, snapshot: state(source), context: raw)
        XCTAssertTrue(
            all.payloadVersion == 1 && all.fields == AdjustmentTransferField.legacyFields,
            "Version-1 all contains exactly the legacy contract fields"
        )
        let modified = try MacAdjustmentTransfer.capture(scope: .modified, snapshot: state(source), context: raw)
        XCTAssertEqual(modified.fields, [.exposure, .contrast, .hslHueRed], "Modified uses logical defaults and excludes geometry")
        var target = Adjustments()
        target.exposure = -2; target.contrast = 0.9; target.sharpening = 0.47
        target.processing = .legacy
        target.resolveWhiteBalance(WhiteBalance(temperature: 6001, tint: -8))
        let before = state(target, film: "builtin:PROVIA.cube")
        let payload = try MacAdjustmentTransfer.capture(scope: .custom([.exposure, .hslHueRed]), snapshot: state(source), context: raw)
        source.exposure = 3
        source.hsl = nil
        let result = try MacAdjustmentTransfer.prepare(payload: payload, target: before, context: raw)
        var expected = before
        expected.settings.exposure = 1.25
        expected.settings.hsl = hsl
        XCTAssertEqual(result, expected, "Custom paste freezes source and preserves all unselected fields and target metadata")
        XCTAssertEqual(try MacAdjustmentTransfer.prepare(payload: payload, target: result, context: raw), result, "Repeated paste is idempotent")
        assertRejects("Empty modified source is not a usable clipboard") {
            _ = try MacAdjustmentTransfer.capture(scope: .modified, snapshot: state(.newRaw), context: raw)
        }
        var draft = raw; draft.hasUncommittedDraft = true
        assertRejects("Source draft requires preflight") {
            _ = try MacAdjustmentTransfer.capture(scope: .all, snapshot: state(source), context: draft)
        }
        assertRejects("Target draft requires preflight") {
            _ = try MacAdjustmentTransfer.prepare(payload: payload, target: before, context: draft)
        }
    }

    func testRecipeSourceOnHDR() throws {
        var hdrContext = raw; hdrContext.isRaw = false; hdrContext.sourceIsHDR = true
        var hdrTarget = Adjustments(); hdrTarget.hdr = HDRSettings()
        for strength in [0.5, 1.0] {
            var source = Adjustments()
            source.applyMasterRecipe(v5Recipe)
            source.exposure = 1; source.contrast = 1.4; source.strength = strength
            let payload = try MacAdjustmentTransfer.capture(scope: .custom([.exposure, .contrast]), snapshot: state(source), context: raw)
            let applied = try MacAdjustmentTransfer.prepare(payload: payload, target: state(hdrTarget), context: hdrContext).settings.hdr!
            XCTAssertTrue(
                applied.exposure == strength && abs(applied.contrast - 40 * strength) < 1e-9,
                "Legacy v5 recipe source strength is applied once on an HDR target at \(strength)"
            )
            var v6Source = Adjustments()
            v6Source.applyMasterRecipe(.hamadaDaylightV2)
            v6Source.exposure = 1; v6Source.contrast = 1.4; v6Source.strength = strength
            let v6Payload = try MacAdjustmentTransfer.capture(scope: .custom([.exposure, .contrast]), snapshot: state(v6Source), context: raw)
            let v6Applied = try MacAdjustmentTransfer.prepare(payload: v6Payload, target: state(hdrTarget), context: hdrContext).settings.hdr!
            XCTAssertTrue(
                v6Applied.exposure == 1.0 && abs(v6Applied.contrast - 40 * strength) < 1e-9,
                "v6 recipe preserves unscaled base exposure while scaling contrast on an HDR target at \(strength)"
            )
        }
    }

    func testRasterExposureBaselineOnRaw() throws {
        var raster = raw; raster.isRaw = false
        var jpeg = Adjustments(); jpeg.exposureMode = .sensor; jpeg.exposure = 0.75
        for mode in [ExposureMode.preview, .scene] {
            var target = Adjustments(); target.exposureMode = mode
            for scope in [AdjustmentTransferScope.all, .custom([.exposureMode, .exposure])] {
                let payload = try MacAdjustmentTransfer.capture(scope: scope, snapshot: state(jpeg), context: raster)
                let applied = try MacAdjustmentTransfer.prepare(payload: payload, target: state(target), context: raw)
                XCTAssertTrue(
                    payload[.exposureMode] == .string("sensor") && applied.settings.exposureMode == mode && applied.settings.exposure == 0.75,
                    "JPEG paste keeps the RAW exposure baseline \(mode)"
                )
            }
        }
        for mode in [ExposureMode.scene, .sensor] {
            var source = Adjustments(); source.exposureMode = mode
            let all = try MacAdjustmentTransfer.capture(scope: .all, snapshot: state(source), context: raw)
            XCTAssertEqual(
                try MacAdjustmentTransfer.prepare(payload: all, target: state(), context: raw).settings.exposureMode,
                mode,
                "RAW all paste still copies the exposure baseline \(mode)"
            )
        }
    }

    func testRecipeConversions() throws {
        var source = Adjustments()
        source.applyMasterRecipe(v5Recipe)
        source.exposure = 1.4; source.contrast = 1.4; source.strength = 0.5
        let selected: Set<AdjustmentTransferField> = [.exposure, .contrast]
        let payload = try MacAdjustmentTransfer.capture(scope: .custom(selected), snapshot: state(source), context: raw)
        let plain = try MacAdjustmentTransfer.prepare(payload: payload, target: state(), context: raw)
        XCTAssertTrue(
            request(plain).exposure_ev == 0.7 && request(plain).contrast == 1.2,
            "Partial recipe paste materializes source strength exactly once"
        )
        XCTAssertTrue(plain.settings.masterRecipeID == nil && (plain.filmID ?? "").isEmpty, "Partial paste does not select source look")
        var target = Adjustments()
        target.applyMasterRecipe(v5Recipe)
        target.strength = 0.5; target.saturation = 1.13; target.tint = 0
        let before = state(target)
        let merged = try MacAdjustmentTransfer.prepare(payload: payload, target: before, context: raw)
        XCTAssertTrue(
            request(merged).exposure_ev == request(plain).exposure_ev && request(merged).contrast == request(plain).contrast,
            "Representable recipe target inversely maps selected contributions"
        )
        XCTAssertTrue(
            merged.settings.saturation == target.saturation && merged.settings.strength == target.strength &&
                merged.masterRecipeID == before.masterRecipeID,
            "Recipe target keeps unselected context"
        )
        source.contrast = 1.8; source.strength = 1
        let wide = try MacAdjustmentTransfer.capture(scope: .custom([.contrast]), snapshot: state(source), context: raw)
        assertRejects("Unrepresentable recipe target is blocked without clamping") {
            _ = try MacAdjustmentTransfer.prepare(payload: wide, target: before, context: raw)
        }
        source.strength = 0
        let zero = try MacAdjustmentTransfer.capture(scope: .modified, snapshot: state(source), context: raw)
        XCTAssertTrue(zero.fields.contains(.contrast) && zero.fields.contains(.exposure), "Zero strength does not hide logical changes")
        let full = try MacAdjustmentTransfer.capture(scope: .all, snapshot: state(source), context: raw)
        let restored = try MacAdjustmentTransfer.prepare(payload: full, target: state(), context: raw)
        XCTAssertTrue(
            restored.settings.masterRecipeID == source.masterRecipeID && restored.settings.contrast == source.contrast &&
                restored.settings.strength == 0,
            "Full recipe retains zero-strength logical values"
        )
    }

    func testRefinedRecipeTransfers() throws {
        let recipeURL = RawLabKitTestSupport.repoRoot.appendingPathComponent("Shared/fixtures/master-recipe-v4.json")
        let recipe = try JSONDecoder().decode(MasterRecipe.self, from: Data(contentsOf: recipeURL))
        let fields: Set<AdjustmentTransferField> = [.blackPoint, .whitePoint, .vibrance, .clarity, .dehaze,
            .curve, .sCurve, .gradingShadows, .gradingMidtones, .gradingHighlights]
        var source = Adjustments(); source.applyMasterRecipe(recipe)
        var neutralTarget = Adjustments()
        neutralTarget.resolveWhiteBalance(WhiteBalance(temperature: 5200, tint: 10))
        for strength in [0.0, 0.5, 1, 2] {
            source.strength = strength
            let partial = try MacAdjustmentTransfer.capture(scope: .custom(fields), snapshot: state(source), context: raw)
            let plain = try MacAdjustmentTransfer.prepare(payload: partial, target: state(), context: raw).settings
            XCTAssertTrue(
                plain.masterRecipeID == nil && plain.toneSettings == source.renderToneSettings &&
                    plain.atmosphereSettings == source.renderAtmosphereSettings && plain.gradingSettings == source.renderGradingSettings &&
                    plain.curveSettings == source.renderCurveSettings,
                "V4 partial paste materializes every new group once at \(strength)"
            )
            let complete = try MacAdjustmentTransfer.capture(scope: .all, snapshot: state(source), context: raw)
            let restored = try MacAdjustmentTransfer.prepare(payload: complete, target: state(neutralTarget), context: raw).settings
            XCTAssertTrue(
                restored.recipeSettingsVersion == 4 && restored.strength == strength && restored.toneSettings == source.toneSettings &&
                    restored.curveSettings == source.curveSettings && restored.gradingSettings == source.gradingSettings,
                "Complete v4 transfer preserves logical values and version, including zero strength"
            )
        }
        source.strength = 0.5
        let incomplete = try MacAdjustmentTransfer.capture(scope: .custom(AdjustmentTransferField.recipeDependencies), snapshot: state(source), context: raw)
        let lutOnly = try MacAdjustmentTransfer.prepare(payload: incomplete, target: state(neutralTarget), context: raw)
        XCTAssertTrue(
            lutOnly.settings.masterRecipeID == nil && lutOnly.filmID == "recipe-lut:hamada_daylight_v2",
            "Old dependency selection cannot accidentally activate an incomplete v4 recipe"
        )
        var target = Adjustments(); target.applyMasterRecipe(recipe); target.strength = 2; target.tint = 0
        let partial = try MacAdjustmentTransfer.capture(scope: .custom(fields), snapshot: state(source), context: raw)
        let merged = try MacAdjustmentTransfer.prepare(payload: partial, target: state(target), context: raw).settings
        XCTAssertTrue(
            merged.masterRecipeID == target.masterRecipeID && merged.renderToneSettings == source.renderToneSettings &&
                merged.renderGradingSettings == source.renderGradingSettings,
            "V4 partial paste into a recipe inversely maps current contributions"
        )
        for (a, b) in zip(merged.renderCurveSettings.points, source.renderCurveSettings.points) {
            XCTAssertTrue(a.x == b.x && abs(a.y - b.y) < 1e-12, "Inverse curve transfer preserves effective points")
        }
        target.strength = 0
        assertRejects("Nonidentity refinements cannot enter a zero-strength recipe target") {
            _ = try MacAdjustmentTransfer.prepare(payload: partial, target: state(target), context: raw)
        }
        target.strength = 0.5; source.strength = 1
        let strengthOnly = try MacAdjustmentTransfer.capture(scope: .custom([.strength]), snapshot: state(source), context: raw)
        let changed = try MacAdjustmentTransfer.prepare(payload: strengthOnly, target: state(target), context: raw).settings
        XCTAssertTrue(
            changed.strength == 1 && changed.renderToneSettings == target.renderToneSettings &&
                changed.renderAtmosphereSettings == target.renderAtmosphereSettings && changed.renderGradingSettings == target.renderGradingSettings &&
                changed.renderCurveSettings == target.renderCurveSettings,
            "Changing recipe strength through partial paste preserves all unselected refinement effects"
        )
    }

    func testFullNeutralRecipeOnRaster() throws {
        var raster = raw; raster.isRaw = false
        var target = Adjustments().resolvedForRaster
        target.applyMasterRecipe(v5Recipe)
        var source = target; source.whiteBalanceMode = .asShot; source.tint = 0
        let complete = try MacAdjustmentTransfer.capture(scope: .standard, snapshot: state(source), context: raw)
        let applied = try MacAdjustmentTransfer.prepare(payload: complete, target: state(target), context: raster)
        XCTAssertTrue(
            applied != state(target) && applied.settings.tint == 0,
            "Full neutral RAW recipe clears previous raster recipe tint and counts as changed"
        )
        XCTAssertEqual(
            MacAdjustmentTransfer.values(applied, isRaw: false)[AdjustmentTransferField.tint.rawValue],
            .number(0),
            "Full neutral recipe exposes zero logical tint"
        )
        XCTAssertEqual(
            try MacAdjustmentTransfer.prepare(payload: complete, target: applied, context: raster),
            applied,
            "Repeating full neutral recipe is unchanged"
        )
    }

    func testBuiltinRawRecipesOnRaster() throws {
        var raster = raw; raster.isRaw = false
        raster.availableLookIDs.formUnion(MasterRecipe.selectableRecipes.map { "recipe:\($0.id)" })
        for recipe in MasterRecipe.selectableRecipes {
            for strength in [0.0, 0.5, 1.0, 2.0] {
                var source = Adjustments(); source.applyMasterRecipe(recipe)
                source.strength = strength
                var direct = Adjustments().resolvedForRaster
                direct.applyMasterRecipe(recipe); direct.strength = strength
                var previous = Adjustments().resolvedForRaster
                previous.applyMasterRecipe(.hamadaDaylightV2)
                for scope in [AdjustmentTransferScope.standard, .all] {
                    let captured = try MacAdjustmentTransfer.capture(scope: scope, snapshot: state(source), context: raw)
                    let frozen = try JSONDecoder().decode(AdjustmentTransferPayload.self, from: JSONEncoder().encode(captured))
                    let applied = try MacAdjustmentTransfer.prepare(payload: frozen, target: state(previous), context: raster)
                    XCTAssertEqual(
                        MacAdjustmentTransfer.values(applied, isRaw: false),
                        MacAdjustmentTransfer.values(state(direct), isRaw: false),
                        "Builtin RAW recipe matches direct raster application: \(recipe.id), strength \(strength)"
                    )
                    XCTAssertEqual(
                        try MacAdjustmentTransfer.prepare(payload: frozen, target: applied, context: raster),
                        applied,
                        "Repeating builtin RAW recipe is unchanged"
                    )
                }
                source.whiteBalanceMode = .custom; source.temperature = 5400; source.tint = 5
                let fixed = try MacAdjustmentTransfer.capture(scope: .standard, snapshot: state(source), context: raw)
                assertRejects("Full recipe with fixed RAW WB remains incompatible with raster") {
                    _ = try MacAdjustmentTransfer.prepare(payload: fixed, target: state(previous), context: raster)
                }
            }
        }
        var legacySource = Adjustments(); legacySource.applyMasterRecipe(v5Recipe)
        legacySource.tint = v5Recipe.tintDelta + 1
        var legacyPrevious = Adjustments().resolvedForRaster
        legacyPrevious.applyMasterRecipe(v5Recipe)
        let editedLegacy = try MacAdjustmentTransfer.capture(scope: .standard, snapshot: state(legacySource), context: raw)
        assertRejects("Manually edited legacy v5 full recipe tint remains incompatible with raster") {
            _ = try MacAdjustmentTransfer.prepare(payload: editedLegacy, target: state(legacyPrevious), context: raster)
        }
    }

    func testNeutralRawRequestsOnRaster() throws {
        var raster = raw; raster.identifier = "target.jpg"; raster.isRaw = false
        let target = state(Adjustments().resolvedForRaster)
        var source = Adjustments()
        source.resolveWhiteBalance(WhiteBalance(temperature: 5123, tint: 17))
        for mode in [ExposureMode.scene, .preview, .sensor] {
            source.exposureMode = mode
            source.exposure = 1.25
            let standard = try MacAdjustmentTransfer.capture(scope: .standard, snapshot: state(source), context: raw)
            let applied = try MacAdjustmentTransfer.prepare(payload: standard, target: target, context: raster)
            let values = MacAdjustmentTransfer.values(applied, isRaw: false)
            XCTAssertTrue(applied != target && applied.settings.exposure == 1.25, "RAW standard paste keeps other changes on JPEG")
            XCTAssertTrue(
                values[AdjustmentTransferField.whiteBalanceMode.rawValue] == .string("none") &&
                    applied.settings == applied.settings.resolvedForRaster,
                "JPEG keeps native neutral white balance and sensor exposure for every RAW exposure mode"
            )
            XCTAssertEqual(
                try MacAdjustmentTransfer.prepare(payload: standard, target: applied, context: raster),
                applied,
                "Repeating RAW standard paste on JPEG is unchanged"
            )
            source.exposure = 0
            let neutral = try MacAdjustmentTransfer.capture(scope: .standard, snapshot: state(source), context: raw)
            XCTAssertEqual(
                try MacAdjustmentTransfer.prepare(payload: neutral, target: target, context: raster),
                target,
                "Neutral RAW standard paste does not create a JPEG change"
            )
            let exposureMode = try MacAdjustmentTransfer.capture(scope: .custom([.exposureMode]), snapshot: state(source), context: raw)
            XCTAssertEqual(
                try MacAdjustmentTransfer.prepare(payload: exposureMode, target: target, context: raster),
                target,
                "RAW exposure mode alone does not create a JPEG change"
            )
        }
        for field in AdjustmentTransferField.whiteBalanceFields {
            let partial = try MacAdjustmentTransfer.capture(scope: .custom([field]), snapshot: state(source), context: raw)
            XCTAssertEqual(
                try MacAdjustmentTransfer.prepare(payload: partial, target: target, context: raster),
                target,
                "Selected neutral RAW white balance component is unchanged on JPEG"
            )
        }
        source.applyMasterRecipe(legacyRecipe); source.whiteBalanceMode = .asShot; source.tint = 0
        let recipeWB = try MacAdjustmentTransfer.capture(scope: .custom(AdjustmentTransferField.whiteBalanceFields), snapshot: state(source), context: raw)
        XCTAssertEqual(
            try MacAdjustmentTransfer.prepare(payload: recipeWB, target: target, context: raster),
            target,
            "Zero recipe-relative tint is neutral on JPEG"
        )
        for strength in [0.0, 1.0] {
            source.strength = strength; source.tint = 5
            let relative = try MacAdjustmentTransfer.capture(scope: .custom([.tint]), snapshot: state(source), context: raw)
            assertRejects("Nonzero recipe-relative tint is incompatible with JPEG even at zero strength") {
                _ = try MacAdjustmentTransfer.prepare(payload: relative, target: target, context: raster)
            }
        }
        source = Adjustments(); source.whiteBalanceMode = .custom; source.temperature = 5400; source.tint = 3.5
        for fields in [AdjustmentTransferField.whiteBalanceFields, [.temperature], [.tint]] {
            let fixed = try MacAdjustmentTransfer.capture(scope: .custom(fields), snapshot: state(source), context: raw)
            assertRejects("Fixed RAW white balance is still incompatible with JPEG") {
                _ = try MacAdjustmentTransfer.prepare(payload: fixed, target: target, context: raster)
            }
        }
        source.rawNoiseReduction = 1
        let denoise = try MacAdjustmentTransfer.capture(scope: .custom([.rawDenoise]), snapshot: state(source), context: raw)
        var notices = [AdjustmentTransferNotice]()
        raster.transferNotices = { notices.append($0) }
        XCTAssertEqual(
            try MacAdjustmentTransfer.prepare(payload: denoise, target: target, context: raster),
            target,
            "Unsupported RAW FBDD alone leaves the raster target unchanged"
        )
        XCTAssertEqual(notices, [.ignoredRawDenoise], "Unsupported raster FBDD is ignored with a notice")
    }

    func testWhiteBalanceAndCompatibility() throws {
        var source = Adjustments()
        source.resolveWhiteBalance(WhiteBalance(temperature: 4000, tint: 20))
        var target = Adjustments()
        target.resolveWhiteBalance(WhiteBalance(temperature: 6200, tint: -9))
        let payload = try MacAdjustmentTransfer.capture(scope: .custom(AdjustmentTransferField.whiteBalanceFields), snapshot: state(source), context: raw)
        let result = try MacAdjustmentTransfer.prepare(payload: payload, target: state(target), context: raw)
        XCTAssertTrue(
            result.settings.usesAsShotWhiteBalance && result.settings.asShotWhiteBalance == target.asShotWhiteBalance,
            "Camera WB resolves against target rather than copying source calibration"
        )
        source.whiteBalanceMode = .custom; source.temperature = 5400; source.tint = 3.5
        let fixed = try MacAdjustmentTransfer.capture(scope: .custom(AdjustmentTransferField.whiteBalanceFields), snapshot: state(source), context: raw)
        let custom = try MacAdjustmentTransfer.prepare(payload: fixed, target: state(target), context: raw)
        XCTAssertTrue(
            custom.settings.temperature == 5400 && custom.settings.tint == 3.5 && custom.settings.whiteBalanceMode == .custom,
            "Fixed white balance keeps absolute values"
        )
        var raster = raw; raster.isRaw = false
        let rasterMode = try MacAdjustmentTransfer.capture(scope: .custom([.exposureMode]), snapshot: state(), context: raster)
        XCTAssertEqual(
            try MacAdjustmentTransfer.prepare(payload: rasterMode, target: state(), context: raw).settings.exposureMode,
            .previewDisplay,
            "Raster sensor placeholder does not replace the RAW exposure baseline"
        )
        assertRejects("RAW white balance is explicitly incompatible with raster target") {
            _ = try MacAdjustmentTransfer.prepare(payload: fixed, target: state(), context: raster)
        }
        let look = try MacAdjustmentTransfer.capture(scope: .custom([.look]), snapshot: state(source, film: "builtin:PROVIA.cube"), context: raw)
        var missing = raw; missing.availableLookIDs = []
        assertRejects("Missing selected look blocks preparation") {
            _ = try MacAdjustmentTransfer.prepare(payload: look, target: state(), context: missing)
        }
    }

    func testSerialization() throws {
        var source = Adjustments(); source.exposure = 1
        let payload = try MacAdjustmentTransfer.capture(scope: .custom([.exposure]), snapshot: state(source), context: raw)
        let bytes = try JSONEncoder().encode(payload)
        XCTAssertEqual(try JSONDecoder().decode(AdjustmentTransferPayload.self, from: bytes), payload, "Logical payload round-trips")
        var json = try JSONSerialization.jsonObject(with: bytes) as! [String: Any]
        json["payload_version"] = 99
        assertRejects("Future payload version rejected") {
            _ = try JSONDecoder().decode(AdjustmentTransferPayload.self, from: JSONSerialization.data(withJSONObject: json))
        }
        json["payload_version"] = 1; json["unexpected"] = true
        assertRejects("Unknown root payload field rejected") {
            _ = try JSONDecoder().decode(AdjustmentTransferPayload.self, from: JSONSerialization.data(withJSONObject: json))
        }
        json.removeValue(forKey: "unexpected")
        json["values"] = ["future.parameter": 1]
        assertRejects("Unknown selected field rejected") {
            _ = try JSONDecoder().decode(AdjustmentTransferPayload.self, from: JSONSerialization.data(withJSONObject: json))
        }
        for bad: Any in [true, "1", 21, ["unexpected": 1]] {
            json["values"] = ["light.exposure": bad]
            assertRejects("Malformed or out-of-range selected scalar rejected") {
                _ = try JSONDecoder().decode(AdjustmentTransferPayload.self, from: JSONSerialization.data(withJSONObject: json))
            }
        }
    }

    func testWhiteBalanceGuards() throws {
        var recipe = Adjustments(); recipe.applyMasterRecipe(.hamadaDaylightV2)
        recipe.tint = 5; recipe.strength = 1
        let look = try MacAdjustmentTransfer.capture(scope: .custom([.look]), snapshot: state(film: "builtin:PROVIA.cube"), context: raw)
        assertRejects("Detaching target recipe cannot materialize missing camera calibration") {
            _ = try MacAdjustmentTransfer.prepare(payload: look, target: state(recipe), context: raw)
        }
        let balance = try MacAdjustmentTransfer.capture(scope: .custom(AdjustmentTransferField.whiteBalanceFields), snapshot: state(recipe), context: raw)
        var extreme = Adjustments(); extreme.resolveWhiteBalance(WhiteBalance(temperature: 6000, tint: 149))
        assertRejects("Relative WB beyond target's representable tint range is blocked") {
            _ = try MacAdjustmentTransfer.prepare(payload: balance, target: state(extreme), context: raw)
        }
        let full = try MacAdjustmentTransfer.capture(scope: .all, snapshot: state(recipe), context: raw)
        assertRejects("Full recipe requiring target WB calibration blocks until metadata is available") {
            _ = try MacAdjustmentTransfer.prepare(payload: full, target: state(), context: raw)
        }
        assertRejects("Full recipe WB checks target range before retaining identity") {
            _ = try MacAdjustmentTransfer.prepare(payload: full, target: state(extreme), context: raw)
        }
        assertRejects("RAW payload cannot declare unsupported none white balance") {
            _ = try AdjustmentTransferPayload(
                source: .init(identifier: "bad", isRaw: true, processingVersion: 2, recipe: nil),
                values: [AdjustmentTransferField.whiteBalanceMode.rawValue: .string("none"),
                    AdjustmentTransferField.temperature.rawValue: .null, AdjustmentTransferField.tint.rawValue: .null]
            )
        }
        assertRejects("Raster payload cannot smuggle fixed camera WB that would be silently discarded") {
            _ = try AdjustmentTransferPayload(
                source: .init(identifier: "bad", isRaw: false, processingVersion: 2, recipe: nil),
                values: [AdjustmentTransferField.temperature.rawValue: .number(5000)]
            )
        }
        XCTAssertTrue(AdjustmentTransferField.whiteBalanceFields.isSubset(of: AdjustmentTransferField.recipeDependencies), "Full recipe dependency set includes WB")
    }

    func testIndependentRequestFields() throws {
        let all = try MacAdjustmentTransfer.capture(scope: .all, snapshot: state(), context: raw)
        let required = ["color.white_balance.mode", "color.white_balance.temperature_kelvin", "color.white_balance.tint",
            "geometry.crop.x", "geometry.crop.y", "geometry.crop.width", "geometry.crop.height",
            "geometry.lens.distortion", "geometry.lens.tca", "geometry.lens.auto_crop", "geometry.lens.profile_id",
            "detail.denoise.raw_level", "detail.denoise.chroma_mode", "detail.denoise.wavelet"]
        XCTAssertTrue(required.allSatisfy { all.values[$0] != nil }, "Request fields follow the independent stable field catalog")
        var source = Adjustments(); source.whiteBalanceMode = .custom; source.temperature = 4100; source.tint = 12
        var target = Adjustments(); target.resolveWhiteBalance(WhiteBalance(temperature: 5200, tint: 8))
        target.whiteBalanceMode = .custom; target.temperature = 6200; target.tint = -9
        let temperature = try MacAdjustmentTransfer.capture(scope: .custom([.temperature]), snapshot: state(source), context: raw)
        let changedTemperature = try MacAdjustmentTransfer.prepare(payload: temperature, target: state(target), context: raw)
        var expected = target; expected.temperature = 4100
        XCTAssertEqual(changedTemperature, state(expected), "Temperature-only paste preserves custom tint and mode")
        let tint = try MacAdjustmentTransfer.capture(scope: .custom([.tint]), snapshot: state(source), context: raw)
        let changedTint = try MacAdjustmentTransfer.prepare(payload: tint, target: state(target), context: raw)
        expected = target; expected.tint = 12
        XCTAssertEqual(changedTint, state(expected), "Tint-only paste preserves custom Kelvin and mode")
        let mode = try MacAdjustmentTransfer.capture(scope: .custom([.whiteBalanceMode]), snapshot: state(), context: raw)
        assertRejects("Mode-only change cannot silently replace unselected fixed Kelvin") {
            _ = try MacAdjustmentTransfer.prepare(payload: mode, target: state(target), context: raw)
        }
        assertRejects("Fixed Kelvin requires an explicitly compatible target mode") {
            _ = try MacAdjustmentTransfer.prepare(payload: temperature, target: state(), context: raw)
        }
        source.applyMasterRecipe(.hamadaDaylightV2); source.tint = 5; source.strength = 0.5
        let relative = try MacAdjustmentTransfer.capture(scope: .custom([.tint]), snapshot: state(source), context: raw)
        let relativeApplied = try MacAdjustmentTransfer.prepare(payload: relative, target: state(target), context: raw)
        XCTAssertTrue(
            request(relativeApplied).temperature == 6200 && request(relativeApplied).tint == 10.5,
            "Relative tint-only paste resolves target calibration while preserving fixed Kelvin"
        )
        var recipeTarget = Adjustments(); recipeTarget.resolveWhiteBalance(WhiteBalance(temperature: 5200, tint: 8))
        recipeTarget.applyMasterRecipe(.hamadaDaylightV2); recipeTarget.strength = 0.5
        assertRejects("Fixed tint-only payload is rejected before relative math on a camera-mode recipe target") {
            _ = try MacAdjustmentTransfer.prepare(payload: tint, target: state(recipeTarget), context: raw)
        }
        let fixedModeTint = try AdjustmentTransferPayload(
            source: tint.source,
            values: [AdjustmentTransferField.whiteBalanceMode.rawValue: .string("temperature"),
                AdjustmentTransferField.tint.rawValue: tint[.tint]!]
        )
        let fixedTintResult = try MacAdjustmentTransfer.prepare(payload: fixedModeTint, target: state(recipeTarget), context: raw)
        XCTAssertTrue(
            request(fixedTintResult).tint == 12 && fixedTintResult.settings.temperature == recipeTarget.temperature,
            "Selecting mode with fixed tint preserves target Kelvin and does not add camera tint twice"
        )
        let recipeApplied = try MacAdjustmentTransfer.prepare(payload: relative, target: state(recipeTarget), context: raw)
        XCTAssertTrue(
            recipeApplied.settings.whiteBalanceMode == .asShot && request(recipeApplied).tint == 10.5,
            "Relative tint-only recipe target retains camera mode"
        )
        recipeTarget.resolveWhiteBalance(WhiteBalance(temperature: 5200, tint: 149))
        recipeTarget.whiteBalanceMode = .custom; recipeTarget.temperature = 6200; recipeTarget.strength = 1
        let clipped = try MacAdjustmentTransfer.prepare(payload: temperature, target: state(recipeTarget), context: raw)
        XCTAssertTrue(
            clipped.settings.tint == recipeTarget.tint && request(clipped).tint == 150,
            "Changing Kelvin preserves unselected native tint even when existing recipe rendering clips it"
        )
        let sameClipped = try MacAdjustmentTransfer.capture(scope: .all, snapshot: state(recipeTarget), context: raw)
        XCTAssertEqual(
            try MacAdjustmentTransfer.prepare(payload: sameClipped, target: state(recipeTarget), context: raw),
            state(recipeTarget),
            "Identical existing clipped recipe is unchanged instead of introducing a new clamp"
        )

        source = Adjustments(); source.geometry = GeometrySettings()
        source.geometry?.cropWidth = 0.6
        target = Adjustments(); target.geometry = GeometrySettings()
        target.geometry?.cropX = 0.2; target.geometry?.cropY = 0.1
        target.geometry?.cropWidth = 0.3; target.geometry?.cropHeight = 0.5
        let cropWidth = try MacAdjustmentTransfer.capture(scope: .custom([.cropWidth]), snapshot: state(source), context: raw)
        let cropped = try MacAdjustmentTransfer.prepare(payload: cropWidth, target: state(target), context: raw)
        expected = target; expected.geometry?.cropWidth = 0.6
        XCTAssertEqual(cropped, state(expected), "Crop width is independently selected and keeps position and height")
        source.geometry?.cropX = 0.8; source.geometry?.cropWidth = 0.2
        let cropX = try MacAdjustmentTransfer.capture(scope: .custom([.cropX]), snapshot: state(source), context: raw)
        assertRejects("Independently valid crop X is blocked when merged rectangle would exceed canvas") {
            _ = try MacAdjustmentTransfer.prepare(payload: cropX, target: state(target), context: raw)
        }
        var rasterContext = raw; rasterContext.isRaw = false
        for requestValues: [String: AdjustmentTransferValue] in [
            ["geometry.lens.profile_id": .string("fixture-profile")],
            ["geometry.lens.auto_crop": .boolean(false)]
        ] {
            let unsupported = try AdjustmentTransferPayload(
                source: .init(identifier: "source", isRaw: true, processingVersion: 2, recipe: nil),
                values: requestValues
            )
            assertRejects("Raster rejects selected inactive lens request instead of dropping it") {
                _ = try MacAdjustmentTransfer.prepare(payload: unsupported, target: state(), context: rasterContext)
            }
        }
        source = Adjustments(); source.lensCorrection = LensCorrectionSettings(distortion: true)
        target.lensCorrection = LensCorrectionSettings(tca: true, autoCrop: false, mode: .manual, profileID: "target-profile")
        let distortion = try MacAdjustmentTransfer.capture(scope: .custom([.lensDistortion]), snapshot: state(source), context: raw)
        assertRejects("Enabled lens request requires target calibration preflight") {
            _ = try MacAdjustmentTransfer.prepare(payload: distortion, target: state(target), context: raw)
        }
        var lensContext = raw
        lensContext.validateLensRequest = { request in
            guard request.profileID == "target-profile" else { throw AdjustmentTransferError.incompatible("missing lens profile") }
        }
        let corrected = try MacAdjustmentTransfer.prepare(payload: distortion, target: state(target), context: lensContext)
        expected = target; expected.lensCorrection?.distortion = true
        XCTAssertEqual(corrected, state(expected), "Lens distortion selection preserves TCA, auto crop and target profile request")
        for enabled in [true, false] {
            source = Adjustments(); source.lensCorrection = LensCorrectionSettings(vignetting: enabled)
            target.lensCorrection = LensCorrectionSettings(tca: true, autoCrop: false, mode: .manual,
                profileID: "target-profile", vignetting: !enabled)
            let vignetting = try MacAdjustmentTransfer.capture(scope: .custom([.lensVignetting]), snapshot: state(source), context: raw)
            let transferred = try MacAdjustmentTransfer.prepare(payload: vignetting, target: state(target), context: lensContext)
            expected = target; expected.lensCorrection?.vignetting = enabled
            XCTAssertEqual(transferred, state(expected), "Vignetting-only transfer writes \(enabled) and preserves the other lens fields")
        }
        source.rawNoiseReduction = 1
        target.resolveRawNoiseReductionSupport(true); target.rawNoiseReduction = 2; target.chromaNoiseReduction = 2
        let rawDenoise = try MacAdjustmentTransfer.capture(scope: .custom([.rawDenoise]), snapshot: state(source), context: raw)
        let denoised = try MacAdjustmentTransfer.prepare(payload: rawDenoise, target: state(target), context: raw)
        expected = target; expected.rawNoiseReduction = 1
        XCTAssertEqual(denoised, state(expected), "RAW denoise selection preserves the separate chroma request")
    }

    func testSharedFixtures() throws {
        let url = RawLabKitTestSupport.repoRoot.appendingPathComponent("Shared/fixtures/adjustment-transfer-v1.json")
        let root = try JSONSerialization.jsonObject(with: Data(contentsOf: url)) as! [String: Any]
        let vectors = root["vectors"] as! [[String: Any]]
        XCTAssertGreaterThan(vectors.count, 0, "Shared transfer vector fixture must not be empty")
        for vector in vectors {
            let id = vector["id"] as! String
            let bytes = try JSONSerialization.data(withJSONObject: vector["payload"]!)
            if vector["valid"] as! Bool {
                let payload = try JSONDecoder().decode(AdjustmentTransferPayload.self, from: bytes)
                if let expected = vector["neutral_effective"] as? [String: Double] {
                    let candidate = try MacAdjustmentTransfer.prepare(payload: payload, target: state(), context: raw)
                    let actual = AdjustmentTransfer.effectiveNumbers(candidate.settings)
                    XCTAssertTrue(
                        expected.allSatisfy { Float(actual[AdjustmentTransferField(rawValue: $0.key)!]!) == Float($0.value) },
                        "Shared effective vector: \(id)"
                    )
                }
                XCTAssertEqual(
                    try JSONDecoder().decode(AdjustmentTransferPayload.self, from: JSONEncoder().encode(payload)),
                    payload,
                    "Shared accepted vector: \(id)"
                )
            } else {
                assertRejects("Shared rejected vector: \(id)") { _ = try JSONDecoder().decode(AdjustmentTransferPayload.self, from: bytes) }
            }
        }
    }

    func testRasterPlaceholdersOnRaw() throws {
        var raster = raw; raster.identifier = "source.jpg"; raster.isRaw = false; raster.defaultExposureMode = .sensor
        var rawLens = raw; rawLens.validateLensRequest = { _ in }
        var target = Adjustments()
        target.exposureMode = .scene
        target.resolveWhiteBalance(WhiteBalance(temperature: 5200, tint: 8))
        target.whiteBalanceMode = .custom; target.temperature = 5850; target.tint = -18
        target.resolveRawNoiseReductionSupport(true); target.rawNoiseReduction = 2
        target.lensCorrection = LensCorrectionSettings(distortion: true, tca: true, autoCrop: false, mode: .manual,
            profileID: "fixture-profile", vignetting: true)
        let before = state(target)

        var jpeg = Adjustments().resolvedForRaster; jpeg.exposure = 0.75
        let all = try MacAdjustmentTransfer.capture(scope: .all, snapshot: state(jpeg), context: raster)
        let applied = try MacAdjustmentTransfer.prepare(payload: all, target: before, context: rawLens)
        XCTAssertTrue(
            applied.settings.exposure == 0.75 && applied.settings.exposureMode == .scene &&
                applied.settings.whiteBalanceMode == .custom && applied.settings.temperature == 5850 && applied.settings.tint == -18 &&
                applied.settings.rawNoiseReduction == 2 && applied.settings.lensCorrection == target.lensCorrection,
            "Raster all paste skips placeholders and preserves RAW exposure baseline, custom WB, FBDD denoise and lens"
        )

        let placeholders = Set<AdjustmentTransferField>([.exposureMode, .whiteBalanceMode, .temperature, .tint, .rawDenoise, .postRGBDenoise])
            .union(AdjustmentTransferField.lensFields)
        let placeholderOnly = try MacAdjustmentTransfer.capture(scope: .custom(placeholders), snapshot: state(Adjustments().resolvedForRaster), context: raster)
        XCTAssertEqual(
            try MacAdjustmentTransfer.prepare(payload: placeholderOnly, target: before, context: rawLens),
            before,
            "Explicitly selecting only raster placeholders is unchanged on RAW"
        )

        var recipeTarget = Adjustments()
        recipeTarget.resolveWhiteBalance(WhiteBalance(temperature: 5200, tint: 8))
        recipeTarget.applyMasterRecipe(v5Recipe); recipeTarget.strength = 1
        let lutRaster = try MacAdjustmentTransfer.capture(scope: .standard, snapshot: state(Adjustments().resolvedForRaster, film: "builtin:PROVIA.cube"), context: raster)
        let detached = try MacAdjustmentTransfer.prepare(payload: lutRaster, target: state(recipeTarget), context: rawLens)
        XCTAssertTrue(
            request(detached).temperature == 5200 && request(detached).tint == Float(8 + v5Recipe.tintDelta),
            "Detaching legacy RAW recipe with non-recipe raster paste preserves effective target WB instead of resetting to camera"
        )
    }

    func testSharedScenarioFixtures() throws {
        try sharedScenarioFixtures()
    }

    private func sharedScenarioFixtures(
        at path: String = RawLabKitTestSupport.repoRoot
            .appendingPathComponent("Shared/fixtures/adjustment-transfer-scenarios-v1.json").path
    ) throws {
        let url = URL(fileURLWithPath: path)
        let root = try JSONSerialization.jsonObject(with: Data(contentsOf: url)) as! [String: Any]
        XCTAssertEqual(root["fixture_version"] as? Int, 1, "Scenario fixture version is 1")
        let scenarios = root["scenarios"] as! [[String: Any]]
        var ids = Set<String>()
        var executedCount = 0
        for scenario in scenarios {
            let id = scenario["id"] as! String
            XCTAssertTrue(ids.insert(id).inserted, "Unique scenario ID: \(id)")
            if let platforms = scenario["platforms"] as? [String], !platforms.contains("macos") { continue }
            executedCount += 1
            let targetSpec = scenario["target"] as! [String: Any]
            let kind = targetSpec["kind"] as! String
            let asShot = (targetSpec["as_shot_wb"] as? [NSNumber])?.map(\.doubleValue)
            let lensValid = targetSpec["lens_valid"] as! Bool
            let supportsRawDenoise = targetSpec["supports_raw_denoise"] as! Bool
            let availableLooks = Set(targetSpec["available_looks"] as! [String])

            var initialSettings = kind == "sdr_raster" ? Adjustments().resolvedForRaster : Adjustments()
            initialSettings.processing = .v3
            if kind == "hdr" { initialSettings.hdr = HDRSettings() }
            if kind == "sdr_raw" {
                initialSettings.resolveRawNoiseReductionSupport(supportsRawDenoise)
                if let asShot { initialSettings.resolveWhiteBalance(WhiteBalance(temperature: asShot[0], tint: asShot[1])) }
            }
            let context = MacAdjustmentTransferContext(
                identifier: "scenario-target",
                isRaw: kind == "sdr_raw",
                sourceIsHDR: kind == "hdr",
                availableLookIDs: availableLooks,
                defaultExposureMode: kind == "sdr_raw" ? .previewDisplay : .sensor,
                validateLensRequest: lensValid ? { _ in } : nil
            )
            var targetState = state(initialSettings)
            if let seedObj = targetSpec["seed_payload"], !(seedObj is NSNull) {
                let seedPayload = try JSONDecoder().decode(AdjustmentTransferPayload.self, from: JSONSerialization.data(withJSONObject: seedObj))
                var seedContext = context
                seedContext.validateLensRequest = { _ in }
                targetState = try MacAdjustmentTransfer.prepare(payload: seedPayload, target: targetState, context: seedContext)
                if kind == "sdr_raw", let rawMode = seedPayload[.exposureMode]?.string, let seededMode = ExposureMode(rawValue: rawMode) {
                    targetState.settings.exposureMode = seededMode
                }
            }

            if targetSpec["ai_denoise_enabled"] as? Bool == true { targetState.settings.aiDenoiseEnabled = true }

            let payload = try JSONDecoder().decode(AdjustmentTransferPayload.self, from: JSONSerialization.data(withJSONObject: scenario["payload"]!))
            var scenarioNotices = [AdjustmentTransferNotice]()
            var noticeContext = context
            noticeContext.transferNotices = { scenarioNotices.append($0) }
            let expectSpec = (scenario["platform_expect"] as? [String: [String: Any]])?["macos"] ?? (scenario["expect"] as! [String: Any])
            let expectedStatus = expectSpec["status"] as! String
            if expectedStatus == "rejected" {
                do {
                    _ = try MacAdjustmentTransfer.prepare(payload: payload, target: targetState, context: context)
                    XCTFail("Scenario \(id): expected rejected")
                } catch {
                    if let expectedReason = expectSpec["reason"] as? String {
                        XCTAssertEqual(errorReason(error), expectedReason, "Scenario \(id): rejected reason \(expectedReason)")
                    }
                }
                continue
            }
            let candidate = try MacAdjustmentTransfer.prepare(payload: payload, target: targetState, context: noticeContext)
            XCTAssertEqual(candidate.settings.aiDenoiseEnabled, targetState.settings.aiDenoiseEnabled, "Scenario \(id): target AI identity is preserved")
            let actualStatus = candidate == targetState ? "unchanged" : "applied"
            XCTAssertEqual(actualStatus, expectedStatus, "Scenario \(id): status \(expectedStatus)")
            let noticesByPlatform = ((scenario["expect"] as? [String: Any])?["notices_by_platform"] as? [String: Any])?["macos"] as? [String]
            if let expectedNotices = noticesByPlatform ?? (expectSpec["notices"] as? [String]) {
                XCTAssertEqual(
                    Set(scenarioNotices.map(\.fixtureId)),
                    Set(expectedNotices),
                    "Scenario \(id): notices \(expectedNotices.sorted().joined(separator: ","))"
                )
            }
            if let valuesObj = expectSpec["values"] {
                let expectedValues = try JSONDecoder().decode([String: AdjustmentTransferValue].self, from: JSONSerialization.data(withJSONObject: valuesObj))
                let captured = candidate.settings.aiDenoiseEnabled
                    ? MacAdjustmentTransfer.values(candidate, isRaw: context.isRaw)
                    : try MacAdjustmentTransfer.capture(scope: .all, snapshot: candidate, context: context).values
                for key in expectedValues.keys.sorted() {
                    XCTAssertTrue(matchesValue(captured[key], expectedValues[key]!), "Scenario \(id): value \(key)")
                }
            }
            if let effectiveObj = expectSpec["effective"] as? [String: NSNumber] {
                let actualEffective = AdjustmentTransfer.effectiveNumbers(candidate.settings)
                for key in effectiveObj.keys.sorted() {
                    let field = AdjustmentTransferField(rawValue: key)!
                    XCTAssertLessThanOrEqual(abs(actualEffective[field]! - effectiveObj[key]!.doubleValue), 1e-6, "Scenario \(id): effective \(key)")
                }
            }
        }
        XCTAssertGreaterThan(executedCount, 0, "Scenario fixture \(path) must execute at least one macOS case")
    }

    func testDecimalFixtures() throws {
        let path = RawLabKitTestSupport.repoRoot
            .appendingPathComponent("Shared/fixtures/adjustment-transfer-decimals-v1.json").path
        try sharedScenarioFixtures(at: path)
        let root = try JSONSerialization.jsonObject(with: Data(contentsOf: URL(fileURLWithPath: path))) as! [String: Any]
        let rejectedPayloads = root["rejected_payloads"] as! [[String: Any]]
        XCTAssertGreaterThan(rejectedPayloads.count, 0, "Decimal fixture must contain rejected payloads")
        for rejected in rejectedPayloads {
            let id = rejected["id"] as! String
            let reason = rejected["reason"] as! String
            let data = try JSONSerialization.data(withJSONObject: rejected["payload"]!)
            do {
                _ = try JSONDecoder().decode(AdjustmentTransferPayload.self, from: data)
                XCTFail("Decimal rejected payload \(id): expected \(reason)")
            } catch {
                XCTAssertEqual(errorReason(error), reason, "Decimal rejected payload \(id): \(reason)")
            }
        }
    }

    func testPreservationAndLegacy() throws {
        var source = Adjustments(); source.strength = 0.7
        let strength = try MacAdjustmentTransfer.capture(scope: .custom([.strength]), snapshot: state(source), context: raw)
        var target = Adjustments()
        target.contrast = 1.1337; target.saturation = 0.8371
        target.photoEffects = PhotoEffectsSettings()
        target.hsl = HSLSettings()
        target.geometry = GeometrySettings()
        let before = state(target, film: "builtin:PROVIA.cube")
        var expected = before; expected.settings.strength = 0.7
        XCTAssertEqual(
            try MacAdjustmentTransfer.prepare(payload: strength, target: before, context: raw),
            expected,
            "Independent look strength preserves exact unselected native values"
        )
        let all = try MacAdjustmentTransfer.capture(scope: .all, snapshot: before, context: raw)
        XCTAssertEqual(
            try MacAdjustmentTransfer.prepare(payload: all, target: before, context: raw),
            before,
            "Same-content all paste does not normalize optional identity objects into a change"
        )

        source.applyMasterRecipe(.hamadaDaylightV2); source.strength = 0.5; source.tint = 5
        source.hsl = HSLSettings()
        source.hsl?.setExact(.hue, channel: 0, value: 37.25)
        source.setTransferRecipe(source.masterRecipeID, settingsVersion: 2)
        let legacy = try MacAdjustmentTransfer.capture(scope: .custom([.hslHueRed]), snapshot: state(source), context: raw)
        XCTAssertEqual(
            try MacAdjustmentTransfer.prepare(payload: legacy, target: state(), context: raw).settings.hslSettings.hue[0],
            37.25,
            "Legacy recipe HSL is not multiplied by strength"
        )
        let partialLook = try MacAdjustmentTransfer.capture(scope: .custom([.look, .contrast]), snapshot: state(source), context: raw)
        let independent = try MacAdjustmentTransfer.prepare(payload: partialLook, target: before, context: raw)
        XCTAssertTrue(
            independent.masterRecipeID == nil && independent.filmID == "recipe-lut:hamada_daylight_v2" &&
                independent.settings.saturation == target.saturation,
            "Partial recipe look becomes an independent LUT reference"
        )

        var raster = raw; raster.isRaw = false
        let style = try MacAdjustmentTransfer.capture(scope: .custom(AdjustmentTransferField.whiteBalanceFields), snapshot: state(source), context: raster)
        var cameraTarget = Adjustments(); cameraTarget.resolveWhiteBalance(WhiteBalance(temperature: 5200, tint: 8))
        let applied = try MacAdjustmentTransfer.prepare(payload: style, target: state(cameraTarget), context: raw)
        XCTAssertTrue(
            request(applied).temperature == 5200 && request(applied).tint == 10.5,
            "Raster recipe tint remains a relative style resolved against the RAW target"
        )
        let bytes = try JSONEncoder().encode(style)
        XCTAssertFalse(String(decoding: bytes, as: UTF8.self).contains("asShot"), "Payload never serializes source camera metadata")

        var recipeTarget = cameraTarget; recipeTarget.applyMasterRecipe(.hamadaDaylightV2)
        recipeTarget.strength = 0.5
        var fixed = Adjustments(); fixed.whiteBalanceMode = .custom; fixed.temperature = 5000; fixed.tint = 0
        let balance = try MacAdjustmentTransfer.capture(scope: .custom(AdjustmentTransferField.whiteBalanceFields), snapshot: state(fixed), context: raw)
        let resolved = try MacAdjustmentTransfer.prepare(payload: balance, target: state(recipeTarget), context: raw)
        XCTAssertTrue(
            request(resolved).temperature == 5000 && request(resolved).tint == 0,
            "Fixed WB inversely maps target recipe tint instead of adding it twice"
        )
        var invalid = raw; invalid.availableLookIDs = []
        assertRejects("Full recipe with missing target LUT is blocked") {
            _ = try MacAdjustmentTransfer.prepare(
                payload: MacAdjustmentTransfer.capture(scope: .all, snapshot: state(source), context: raw),
                target: state(),
                context: invalid
            )
        }
    }

    func testManualLensSelectionTransport() throws {
        var source = Adjustments()
        source.lensCorrection = LensCorrectionSettings(mode: .manual)
        for scope: AdjustmentTransferScope in [.all, .custom([.lensProfile])] {
            let payload = try MacAdjustmentTransfer.capture(scope: scope, snapshot: state(source), context: raw)
            XCTAssertEqual(payload[.lensProfile], .string(source.lensSettings.coreProfileID), "Manual lens uses reserved nonempty transport")
            let restored = try JSONDecoder().decode(AdjustmentTransferPayload.self, from: JSONEncoder().encode(payload))
            XCTAssertEqual(restored, payload, "Manual lens payload round-trips")
            let applied = try MacAdjustmentTransfer.prepare(payload: restored, target: state(), context: raw)
            XCTAssertTrue(
                applied.settings.lensSettings.mode == .manual && applied.settings.lensSettings.profileID == nil,
                "Manual lens without profile preserves selection mode and nil profile"
            )
        }
        let standard = try MacAdjustmentTransfer.capture(scope: .standard, snapshot: state(source), context: raw)
        XCTAssertTrue(standard.fields.isDisjoint(with: AdjustmentTransferField.lensFields), "Default scope excludes manual lens selection")
        source.lensCorrection = LensCorrectionSettings(distortion: true, mode: .manual)
        let enabled = try MacAdjustmentTransfer.capture(scope: .custom([.lensDistortion, .lensProfile]), snapshot: state(source), context: raw)
        var permissive = raw; var validated = false
        permissive.validateLensRequest = { _ in validated = true }
        assertRejects("Enabled manual lens without profile rejects") {
            _ = try MacAdjustmentTransfer.prepare(payload: enabled, target: state(), context: permissive)
        }
        XCTAssertFalse(validated, "Missing manual profile rejects before target validation")
    }

    func testLegacyDenoiseOverToggledTarget() throws {
        var fbddSource = Adjustments()
        fbddSource.resolveRawNoiseReductionSupport(true)
        fbddSource.rawNoiseReduction = 2

        var chromaSource = Adjustments()
        chromaSource.resolveRawNoiseReductionSupport(true)
        chromaSource.chromaNoiseReduction = 1

        func toggledOffTarget() -> Adjustments {
            var target = Adjustments()
            target.resolveRawNoiseReductionSupport(true)
            target.setDenoiseEnabled(true)
            target.setDenoiseEnabled(false)
            return target
        }

        func persistedOffTarget() -> Adjustments {
            var target = Adjustments()
            target.resolveRawNoiseReductionSupport(true)
            target.waveletNoiseReduction = WaveletDenoiseSettings()
            return target
        }

        let scopes: [AdjustmentTransferScope] = [
            .all,
            .custom(AdjustmentTransferField.denoiseFields),
            .modified
        ]

        for (label, target) in [("toggled-off", toggledOffTarget()), ("persisted-off", persistedOffTarget())] {
            for scope in scopes + [.custom([.rawDenoise])] {
                let payload = try MacAdjustmentTransfer.capture(scope: scope, snapshot: state(fbddSource), context: raw)
                let pasted = try MacAdjustmentTransfer.prepare(payload: payload, target: state(target), context: raw)
                XCTAssertTrue(
                    pasted.settings.waveletNoiseReduction == WaveletDenoiseSettings() &&
                        pasted.settings.rawNoiseReduction == 2 &&
                        pasted.settings.chromaNoiseReduction == 0 &&
                        pasted.settings.hasLegacyDenoise &&
                        pasted.settings.isDenoiseEnabled &&
                        pasted.settings.denoiseSummary == L10n.text("旧版 FBDD"),
                    "Legacy FBDD paste activates on \(label) target (\(scope))"
                )
            }
            for scope in scopes + [.custom([.chromaDenoise])] {
                let payload = try MacAdjustmentTransfer.capture(scope: scope, snapshot: state(chromaSource), context: raw)
                let pasted = try MacAdjustmentTransfer.prepare(payload: payload, target: state(target), context: raw)
                XCTAssertTrue(
                    pasted.settings.waveletNoiseReduction == WaveletDenoiseSettings() &&
                        pasted.settings.chromaNoiseReduction == 1 &&
                        pasted.settings.rawNoiseReduction == 0 &&
                        pasted.settings.hasLegacyDenoise &&
                        pasted.settings.isDenoiseEnabled,
                    "Legacy chroma paste activates on \(label) target (\(scope))"
                )
            }
        }
    }

    func testX3fModeReset() throws {
        var withoutLens = Adjustments()
        withoutLens.x3fMode = .legacy
        withoutLens.aiDenoiseEnabled = true
        withoutLens.selectX3fMode(.normal)
        XCTAssertTrue(
            withoutLens.x3fMode == .normal && !withoutLens.aiDenoiseEnabled && withoutLens.lensCorrection == nil,
            "Normal X3F switch disables AI denoise without materializing empty lens settings"
        )

        for (distortion, tca, vignetting) in [
            (true, false, false),
            (false, true, false),
            (false, false, true),
            (true, true, true),
        ] {
            var switched = Adjustments()
            switched.x3fMode = .legacy
            switched.exposure = 0.25
            switched.aiDenoiseEnabled = true
            switched.lensCorrection = LensCorrectionSettings(distortion: distortion, tca: tca,
                autoCrop: false, mode: .manual, profileID: "saved-lens-profile",
                focalLength: 35, cropFactor: 1.5, vignetting: vignetting)
            switched.selectX3fMode(.normal)
            XCTAssertTrue(
                switched.x3fMode == .normal && !switched.aiDenoiseEnabled &&
                    !switched.lensSettings.distortion && !switched.lensSettings.tca &&
                    !switched.lensSettings.vignetting && !switched.lensSettings.isEnabled,
                "Normal X3F switch clears distortion, TCA, vignetting and AI denoise in one transaction"
            )
            XCTAssertTrue(
                switched.lensSettings.profileID == "saved-lens-profile" &&
                    switched.lensSettings.focalLength == 35 &&
                    switched.lensSettings.cropFactor == 1.5 &&
                    !switched.lensSettings.autoCrop &&
                    switched.lensSettings.mode == .manual &&
                    switched.exposure == 0.25,
                "Normal X3F switch preserves non-flag lens preferences and unrelated edits"
            )
            let reopened = try JSONDecoder().decode(Adjustments.self, from: JSONEncoder().encode(switched))
            XCTAssertEqual(reopened, switched, "Normal X3F reset state survives persistence")
            switched.selectX3fMode(.legacy)
            XCTAssertTrue(
                switched.x3fMode == .legacy && !switched.aiDenoiseEnabled &&
                    !switched.lensSettings.distortion && !switched.lensSettings.tca &&
                    !switched.lensSettings.vignetting && !switched.lensSettings.isEnabled,
                "Returning to legacy X3F does not re-enable lens correction or AI denoise"
            )
        }
    }

    func testPreviewDisplayRoundTripsThroughMacTransferAndSummary() throws {
        var source = Adjustments()
        source.exposureMode = .previewDisplay
        let payload = try MacAdjustmentTransfer.capture(scope: .custom([.exposureMode]), snapshot: state(source), context: raw)
        XCTAssertEqual(payload[.exposureMode], .string("preview_display"))
        let restored = try JSONDecoder().decode(AdjustmentTransferPayload.self, from: JSONEncoder().encode(payload))
        var target = Adjustments()
        target.exposureMode = .scene
        let applied = try MacAdjustmentTransfer.prepare(payload: restored, target: state(target), context: raw)
        XCTAssertEqual(applied.settings.exposureMode, .previewDisplay)

        let summary = AdjustmentTransferSummary(payload: payload, locale: Locale(identifier: "zh-Hans"), text: { $0 })
        XCTAssertEqual(summary.valueText(for: .exposureMode, lookName: { _, _ in nil }), "匹配内嵌预览")

        var legacy = Adjustments()
        legacy.exposureMode = .preview
        let legacyPayload = try MacAdjustmentTransfer.capture(scope: .custom([.exposureMode]), snapshot: state(legacy), context: raw)
        XCTAssertEqual(legacyPayload[.exposureMode], .string("preview"))
        let legacySummary = AdjustmentTransferSummary(payload: legacyPayload, locale: Locale(identifier: "zh-Hans"), text: { $0 })
        XCTAssertEqual(legacySummary.valueText(for: .exposureMode, lookName: { _, _ in nil }), "匹配内嵌预览（旧版）")
        let appliedLegacy = try MacAdjustmentTransfer.prepare(payload: legacyPayload, target: state(source), context: raw)
        XCTAssertEqual(appliedLegacy.settings.exposureMode, .previewDisplay)

        // Modified-scope copy preview from an old preview edit omits light.exposure_mode so preview never claims it will change baseline.
        var legacyEdited = Adjustments()
        legacyEdited.exposureMode = .preview
        legacyEdited.exposure = 0.5
        let modifiedPreview = try MacAdjustmentTransfer.previewCapture(
            scope: .modified, snapshot: state(legacyEdited), committed: state(legacyEdited), context: raw
        )
        XCTAssertNil(modifiedPreview[.exposureMode])
        XCTAssertEqual(modifiedPreview[.exposure], .number(0.5))

        var legacyUntouched = Adjustments.newRaw
        legacyUntouched.exposureMode = .preview
        XCTAssertThrowsError(
            try MacAdjustmentTransfer.previewCapture(
                scope: .modified, snapshot: state(legacyUntouched), committed: state(legacyUntouched), context: raw
            )
        ) { error in
            XCTAssertEqual(error as? AdjustmentTransferError, .emptyScope)
        }

        // Undo, snapshot restore, and disk reload restore legacy preview verbatim without applying transfer normalization.
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-legacy-preview-verbatim-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        let rawURL = dir.appendingPathComponent("photo.ARW")
        try Data("RAW".utf8).write(to: rawURL)
        let store = try MacEditPersistence(directory: dir.appendingPathComponent("Edits"))
        let session = MacAdjustmentTransferSession(store: store)
        let initialRecord = try store.readState(for: rawURL)
        let savedLegacy = session.commitEdit(expected: initialRecord, state: state(legacyEdited))
        XCTAssertEqual(savedLegacy.status, .applied)
        XCTAssertEqual(savedLegacy.saved?.state?.settings.exposureMode, .preview)
        let reloaded = try store.readState(for: rawURL)
        XCTAssertEqual(reloaded.state?.settings.exposureMode, .preview)

        var modernEdited = legacyEdited
        modernEdited.exposureMode = .previewDisplay
        modernEdited.exposure = 1.0
        let savedModern = session.commitEdit(expected: reloaded, state: state(modernEdited))
        XCTAssertEqual(savedModern.saved?.state?.settings.exposureMode, .previewDisplay)

        let undone = session.undoPhoto(rawURL)
        XCTAssertEqual(undone.first?.saved?.state?.settings.exposureMode, .preview)

        let snapApplied = session.applySnapshotOperation(expected: undone.first!.saved!, state: state(legacyUntouched))
        XCTAssertEqual(snapApplied.status, .applied)
        XCTAssertEqual(snapApplied.saved?.state?.settings.exposureMode, .preview)
    }

    func testMultipleTransferNoticesLocalizeIndividuallyForStatusBar() throws {
        let macResourcesURL = URL(fileURLWithPath: #filePath)
            .deletingLastPathComponent()
            .deletingLastPathComponent()
            .deletingLastPathComponent()
            .deletingLastPathComponent()
            .appendingPathComponent("RawLabMac/Resources")
        let bundle = try XCTUnwrap(Bundle(url: macResourcesURL))
        let previous = UserDefaults.standard.string(forKey: L10n.preferenceKey)
        defer {
            if let previous { UserDefaults.standard.set(previous, forKey: L10n.preferenceKey) }
            else { UserDefaults.standard.removeObject(forKey: L10n.preferenceKey) }
        }

        let notices: [AdjustmentTransferNotice] = [.retainedTargetProcessingVersion, .ignoredRelativeWhiteBalance]
        let expected: [(lang: String, parts: [String])] = [
            ("en", ["Processing version differs from the source; the current photo's processing version is kept", "Non-RAW relative white balance ignored"]),
            ("de", ["Verarbeitungsversion unterscheidet sich von der Quelle; die Verarbeitungsversion des aktuellen Fotos wird beibehalten", "Relativer Weißabgleich für Nicht-RAW ignoriert"]),
            ("ja", ["処理バージョンがソースと異なるため、現在の写真の処理バージョンを維持しました", "非RAWの相対ホワイトバランスを無視しました"]),
            ("zh-Hans", ["处理版本与来源不同，已沿用当前照片的处理版本", "已忽略非 RAW 相对白平衡"]),
        ]
        for entry in expected {
            UserDefaults.standard.set(entry.lang, forKey: L10n.preferenceKey)
            let summary = AdjustmentTransferNotice.localizedStatusSummary(notices, bundle: bundle)
            let joined = entry.parts.joined(separator: "；")
            XCTAssertEqual(summary, joined, "Each notice must translate before joining (\(entry.lang))")
            XCTAssertEqual(L10n.text(summary, bundle: bundle), joined, "EditorModel.saveStatus L10n.text pass-through preserves localized summary (\(entry.lang))")
            if entry.lang == "en" || entry.lang == "de" {
                XCTAssertFalse(summary.contains("处理版本"), "Non-Chinese status bar summary must not leak untranslated Chinese (\(entry.lang))")
                XCTAssertFalse(summary.contains("已忽略"), "Non-Chinese status bar summary must not leak untranslated Chinese (\(entry.lang))")
            }
        }
    }
}
