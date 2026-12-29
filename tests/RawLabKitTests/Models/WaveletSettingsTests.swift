import Foundation
import XCTest
@testable import RawLabKit

final class WaveletSettingsTests: XCTestCase {
    func testWaveletSettingsDefaultsPresetsClampingPersistenceResetAndLegacyMigration() throws {
        var settings = Adjustments()
        XCTAssertTrue(!settings.waveletSettings.enabled && settings.isDefault(.detail), "New controls default off")

        settings.applyDenoisePreset(.detail)
        XCTAssertTrue(
            settings.waveletSettings.enabled && settings.waveletSettings.luma == 0 &&
                settings.waveletSettings.chroma == 46 && settings.waveletSettings.coarse == 50,
            "Detail preset"
        )

        settings.setDenoiseParameter(.luma, to: 57)
        XCTAssertTrue(settings.waveletSettings.preset == .custom && settings.waveletSettings.luma == 57, "Manual edit becomes custom")

        let previous = settings.waveletSettings
        settings.setDenoiseEnabled(false)
        XCTAssertTrue(
            !settings.waveletSettings.enabled && settings.waveletSettings.luma == previous.luma &&
                settings.waveletSettings.preset == .custom && settings.isDefault(.detail),
            "Off preserves values and resets output state"
        )

        settings.setDenoiseEnabled(true)
        XCTAssertEqual(settings.waveletSettings.luma, 57, "Re-enabling restores custom values")

        settings.setDenoiseParameter(.chroma, to: 1000)
        XCTAssertEqual(settings.waveletSettings.chroma, 100, "Parameter range clamped")

        let unchanged = settings
        settings.setDenoiseParameter(.chroma, to: .nan)
        XCTAssertEqual(settings, unchanged, "Nonfinite parameter ignored")

        let roundtrip = try JSONDecoder().decode(Adjustments.self, from: JSONEncoder().encode(settings))
        XCTAssertEqual(roundtrip, settings, "All denoise values and preset persist")

        var saved = Adjustments()
        saved.waveletNoiseReduction = WaveletDenoiseSettings(enabled: true, luma: 65, chroma: 72, coarse: 100, preset: .clean)
        let restored = try JSONDecoder().decode(Adjustments.self, from: JSONEncoder().encode(saved))
        XCTAssertEqual(restored.waveletSettings.luma, 65, "Existing saved strengths are not silently rewritten by new presets")

        settings.reset(.detail)
        XCTAssertEqual(settings, Adjustments(), "Detail reset restores canonical defaults")

        for legacyMode in 0...2 {
            var old = Adjustments()
            old.rawNoiseReduction = legacyMode == 0 ? 2 : 0
            old.chromaNoiseReduction = legacyMode
            var object = try XCTUnwrap(try JSONSerialization.jsonObject(with: JSONEncoder().encode(old)) as? [String: Any])
            object.removeValue(forKey: "waveletNoiseReduction")
            settings = try JSONDecoder().decode(Adjustments.self, from: JSONSerialization.data(withJSONObject: object))
            XCTAssertTrue(
                settings.waveletNoiseReduction == WaveletDenoiseSettings() && settings.denoiseMode == old.denoiseMode,
                "Missing candidate state retains legacy algorithm \(legacyMode)"
            )
            settings.applyDenoisePreset(.clean)
            XCTAssertTrue(
                settings.rawNoiseReduction == 0 && settings.chromaNoiseReduction == 0 &&
                    settings.waveletSettings.luma == 10 && settings.waveletSettings.chroma == 72,
                "Explicit preset replaces legacy without stacking"
            )
        }

        settings.resolveRawNoiseReductionSupport(false)
        XCTAssertTrue(settings.waveletSettings.enabled, "X-Trans supports new denoise controls")
    }

    func testNewRawDefaultColorNoiseBaselineResetTransferAndLegacyRoundtrip() throws {
        // Struct default remains unchanged so legacy records keep old meaning.
        let legacyOff = WaveletDenoiseSettings()
        XCTAssertFalse(legacyOff.enabled)
        XCTAssertEqual(legacyOff.luma, 0)
        XCTAssertEqual(legacyOff.chroma, 46)
        XCTAssertEqual(legacyOff.coarse, 50)
        XCTAssertEqual(legacyOff.preset, .detail)
        let expectedV5Raw = WaveletDenoiseSettings(enabled: true, luma: 0, chroma: 10, coarse: 0)

        // Version 1..4 photos (including new v4 RAW) NEVER get default wavelet denoise.
        for v in [1, 2, 3, 4] {
            XCTAssertEqual(WaveletDenoiseSettings.baseline(forProcessingVersion: v, isRaw: true, isX3f: false, isHDREditing: false, waveletAvailable: true), legacyOff)
        }
        let v4RawDefaults = try Adjustments.sourceDefaults(
            for: URL(fileURLWithPath: "/tmp/sample.arw"), isRaw: true, sourceIsHDR: false, x3fDefaultMode: { _ in .normal }
        )
        XCTAssertEqual(v4RawDefaults.processing.version, 4)
        XCTAssertEqual(v4RawDefaults.waveletNoiseReduction, legacyOff)

        // Version 5 ordinary SDR RAW gets (true, 0, 10, 0); JPG/TIFF/X3F/HDR/unavailable get legacyOff.
        XCTAssertEqual(WaveletDenoiseSettings.baseline(forProcessingVersion: 5, isRaw: true, isX3f: false, isHDREditing: false, waveletAvailable: true), expectedV5Raw)
        XCTAssertEqual(WaveletDenoiseSettings.baseline(forProcessingVersion: 5, isRaw: false, isX3f: false, isHDREditing: false, waveletAvailable: true), legacyOff)
        XCTAssertEqual(WaveletDenoiseSettings.baseline(forProcessingVersion: 5, isRaw: true, isX3f: true, isHDREditing: false, waveletAvailable: true), legacyOff)
        XCTAssertEqual(WaveletDenoiseSettings.baseline(forProcessingVersion: 5, isRaw: true, isX3f: false, isHDREditing: true, waveletAvailable: true), legacyOff)
        XCTAssertEqual(WaveletDenoiseSettings.baseline(forProcessingVersion: 5, isRaw: true, isX3f: false, isHDREditing: false, waveletAvailable: false), legacyOff)

        var v5RawDefaults = v4RawDefaults
        v5RawDefaults.processing = .v5
        v5RawDefaults.waveletNoiseReduction = WaveletDenoiseSettings.baseline(forProcessingVersion: 5, isRaw: true, isX3f: false, isHDREditing: false)
        XCTAssertEqual(v5RawDefaults.waveletNoiseReduction, expectedV5Raw)

        // Untouched v5 RAW is NOT modified (does not write record).
        let rawCtx = EditorAdjustmentContext(isRaw: true, defaultExposureMode: v5RawDefaults.exposureMode, neutralFilmID: "", analogAvailable: true)
        let untouchedV5 = PhotoEditState(settings: v5RawDefaults, filmID: "")
        XCTAssertFalse(EditorAdjustmentRules.isModified(scope: .tool(.denoise), snapshot: untouchedV5, context: rawCtx))
        XCTAssertFalse(EditorAdjustmentRules.isModified(scope: .all, snapshot: untouchedV5, context: rawCtx))
        XCTAssertNil(MacEditPersistence.editedRevision(for: untouchedV5, atPath: "/tmp/sample.arw", analogAvailable: true))

        // Select "detail" preset then turn OFF -> exact struct default (false, 0, 46, 50) on v5:
        // must be marked edited, serialize all 4 fields, reopen OFF, survive exposure->0 roundtrip, reset to (true, 0, 10, 0), and copy in modified transfer.
        var v5DetailThenOff = untouchedV5
        v5DetailThenOff.settings.applyDenoisePreset(.detail)
        v5DetailThenOff.settings.setDenoiseEnabled(false)
        XCTAssertEqual(v5DetailThenOff.settings.waveletNoiseReduction, legacyOff)
        XCTAssertTrue(EditorAdjustmentRules.isModified(scope: .tool(.denoise), snapshot: v5DetailThenOff, context: rawCtx))
        XCTAssertTrue(EditorAdjustmentRules.isModified(scope: .all, snapshot: v5DetailThenOff, context: rawCtx))
        XCTAssertNotNil(MacEditPersistence.editedRevision(for: v5DetailThenOff, atPath: "/tmp/sample.arw", analogAvailable: true))

        // Adjust exposure and drag back to 0: must still stay modified (record not deleted).
        v5DetailThenOff.settings.exposure = 0.5
        v5DetailThenOff.settings.exposure = 0.0
        XCTAssertTrue(EditorAdjustmentRules.isModified(scope: .all, snapshot: v5DetailThenOff, context: rawCtx))
        XCTAssertNotNil(MacEditPersistence.editedRevision(for: v5DetailThenOff, atPath: "/tmp/sample.arw", analogAvailable: true))

        // v5 serialization writes all 4 wavelet fields even when equal to struct default OFF; reopens OFF.
        let encodedV5 = try JSONEncoder().encode(v5DetailThenOff.settings)
        let encodedObj = try XCTUnwrap(JSONSerialization.jsonObject(with: encodedV5) as? [String: Any])
        let wavObj = try XCTUnwrap(encodedObj["waveletNoiseReduction"] as? [String: Any])
        XCTAssertEqual(wavObj["enabled"] as? Bool, false)
        XCTAssertEqual(wavObj["luma"] as? Double, 0)
        XCTAssertEqual(wavObj["chroma"] as? Double, 46)
        XCTAssertEqual(wavObj["coarse"] as? Double, 50)
        let reopenedV5 = try JSONDecoder().decode(Adjustments.self, from: encodedV5)
        XCTAssertEqual(reopenedV5.waveletNoiseReduction, legacyOff)

        // v5 record missing waveletNoiseReduction key still reads as OFF.
        let v5MissingKeyJson: [String: Any] = ["processing": ["family": "rawlab", "version": 5, "quality": "standard"]]
        let v5MissingDecoded = try JSONDecoder().decode(Adjustments.self, from: JSONSerialization.data(withJSONObject: v5MissingKeyJson))
        XCTAssertEqual(v5MissingDecoded.waveletNoiseReduction, legacyOff)

        // Reset (tool, detail group, all) on v5 returns to (true, 0, 10, 0).
        if case .candidate(let resetTool) = EditorAdjustmentRules.prepareReset(scope: .tool(.denoise), snapshot: v5DetailThenOff, context: rawCtx) {
            XCTAssertEqual(resetTool.settings.waveletNoiseReduction, expectedV5Raw)
        } else { XCTFail("Tool reset on v5 must restore (true, 0, 10, 0)") }
        if case .candidate(let resetGroup) = EditorAdjustmentRules.prepareReset(scope: .group(.detail), snapshot: v5DetailThenOff, context: rawCtx) {
            XCTAssertEqual(resetGroup.settings.waveletNoiseReduction, expectedV5Raw)
        } else { XCTFail("Detail group reset on v5 must restore (true, 0, 10, 0)") }
        if case .candidate(let resetAll) = EditorAdjustmentRules.prepareReset(scope: .all, snapshot: v5DetailThenOff, context: rawCtx) {
            XCTAssertEqual(resetAll.settings.waveletNoiseReduction, expectedV5Raw)
            XCTAssertFalse(EditorAdjustmentRules.isModified(scope: .all, snapshot: resetAll, context: rawCtx))
        } else { XCTFail("Reset all on v5 must restore (true, 0, 10, 0)") }

        // v4 -> v5 upgrade keeps existing OFF value (no visual jump), subsequent reset goes to v5 baseline; switching back to v4 uses legacyOff.
        var upgraded = PhotoEditState(settings: v4RawDefaults, filmID: "")
        upgraded.settings.processing = .v5
        XCTAssertEqual(upgraded.settings.waveletNoiseReduction, legacyOff)
        if case .candidate(let afterUpgradeReset) = EditorAdjustmentRules.prepareReset(scope: .tool(.denoise), snapshot: upgraded, context: rawCtx) {
            XCTAssertEqual(afterUpgradeReset.settings.waveletNoiseReduction, expectedV5Raw)
        } else { XCTFail("Reset after v4->v5 upgrade must use v5 baseline") }
        upgraded.settings.processing = .v4
        XCTAssertFalse(EditorAdjustmentRules.isModified(scope: .tool(.denoise), snapshot: upgraded, context: rawCtx))

        // Transfer: modified capture from v5 exposure-only RAW omits baseline wavelet; modified capture from v5 OFF RAW includes OFF.
        let transferCtx = MacAdjustmentTransferContext(identifier: "/tmp/sample.arw", isRaw: true, analogAvailable: true)
        var editedExposure = untouchedV5; editedExposure.settings.exposure = 0.75
        let expPayload = try AdjustmentTransfer.capture(scope: .modified, snapshot: editedExposure, context: transferCtx)
        XCTAssertNil(expPayload[.waveletDenoise])
        let pasted = try AdjustmentTransfer.prepare(payload: expPayload, target: untouchedV5, context: transferCtx)
        XCTAssertEqual(pasted.settings.exposure, 0.75)
        XCTAssertEqual(pasted.settings.waveletNoiseReduction, expectedV5Raw)

        let offPayload = try AdjustmentTransfer.capture(scope: .modified, snapshot: v5DetailThenOff, context: transferCtx)
        XCTAssertNotNil(offPayload[.waveletDenoise])
        let pastedOff = try AdjustmentTransfer.prepare(payload: offPayload, target: untouchedV5, context: transferCtx)
        XCTAssertEqual(pastedOff.settings.waveletNoiseReduction, legacyOff)
    }

    func testLightDenoiseDisplayPresetWireCustomAndSummary() throws {
        // Selecting Light preset enables denoise with spec new_raw_default values, displays Light, and serializes as "custom".
        var adj = Adjustments()
        adj.applyDenoiseDisplayPreset(.light)
        XCTAssertTrue(adj.waveletNoiseReduction.enabled)
        XCTAssertEqual(adj.waveletNoiseReduction.luma, AdjustmentFieldSpec.SubFields.WaveletDenoise.newRawDefaultLuma)
        XCTAssertEqual(adj.waveletNoiseReduction.chroma, AdjustmentFieldSpec.SubFields.WaveletDenoise.newRawDefaultChroma)
        XCTAssertEqual(adj.waveletNoiseReduction.coarse, AdjustmentFieldSpec.SubFields.WaveletDenoise.newRawDefaultCoarse)
        XCTAssertEqual(adj.waveletNoiseReduction.displayPreset, .light)
        XCTAssertEqual(adj.waveletNoiseReduction.preset, .custom)
        XCTAssertEqual(WaveletDenoiseSettings.computedPreset(luma: 0, chroma: 10, coarse: 0), .custom)

        // Encoded JSON and transfer payload keep wire preset = "custom"; reopening still displays Light.
        let encoded = try JSONEncoder().encode(adj)
        let obj = try XCTUnwrap(JSONSerialization.jsonObject(with: encoded) as? [String: Any])
        let wavObj = try XCTUnwrap(obj["waveletNoiseReduction"] as? [String: Any])
        XCTAssertEqual(wavObj["preset"] as? String, "custom")
        let reopened = try JSONDecoder().decode(Adjustments.self, from: encoded)
        XCTAssertEqual(reopened.waveletNoiseReduction.preset, .custom)
        XCTAssertEqual(reopened.waveletNoiseReduction.displayPreset, .light)

        // Transfer capture + prepare (including iOS storesLookOnSettings computedPreset check) + summary display.
        let ctx = AdjustmentTransferContext(identifier: "/tmp/sample.arw", isRaw: true, storesLookOnSettings: true)
        let payload = try AdjustmentTransfer.capture(scope: .custom([.waveletDenoise]), snapshot: PhotoEditState(settings: adj), context: ctx)
        XCTAssertEqual(payload[.waveletDenoise]?.object?["preset"]?.string, "custom")
        let pasted = try AdjustmentTransfer.prepare(payload: payload, target: PhotoEditState(settings: Adjustments()), context: ctx)
        XCTAssertEqual(pasted.settings.waveletNoiseReduction.displayPreset, .light)
        let summaryZh = AdjustmentTransferSummary(payload: payload, locale: Locale(identifier: "zh-Hans"), text: { $0 })
        let waveletLine = summaryZh.valueText(for: .waveletDenoise, lookName: { _, _ in nil })
        XCTAssertTrue(waveletLine.hasSuffix("轻微"), "Expected Light display label, got: \(waveletLine)")

        // Adjusting any slider turns displayPreset into .custom; detail and clean remain unchanged.
        var tweakedLuma = adj.waveletNoiseReduction; tweakedLuma.luma = 1
        XCTAssertEqual(tweakedLuma.displayPreset, .custom)
        var tweakedChroma = adj.waveletNoiseReduction; tweakedChroma.chroma = 11
        XCTAssertEqual(tweakedChroma.displayPreset, .custom)
        var tweakedCoarse = adj.waveletNoiseReduction; tweakedCoarse.coarse = 1
        XCTAssertEqual(tweakedCoarse.displayPreset, .custom)

        var detail = WaveletDenoiseSettings(); detail.applyDisplayPreset(.detail)
        XCTAssertEqual(detail.displayPreset, .detail)
        XCTAssertEqual(detail.preset, .detail)
        var clean = WaveletDenoiseSettings(); clean.applyDisplayPreset(.clean)
        XCTAssertEqual(clean.displayPreset, .clean)
        XCTAssertEqual(clean.preset, .clean)
    }
}
