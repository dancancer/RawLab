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

        // New ordinary SDR RAW gets (true, 0, 10, 0).
        let rawDefaults = try Adjustments.sourceDefaults(
            for: URL(fileURLWithPath: "/tmp/sample.arw"),
            isRaw: true,
            sourceIsHDR: false,
            x3fDefaultMode: { _ in .normal }
        )
        let expectedNewRaw = WaveletDenoiseSettings(enabled: true, luma: 0, chroma: 10, coarse: 0)
        XCTAssertEqual(rawDefaults.waveletNoiseReduction, expectedNewRaw)
        XCTAssertEqual(rawDefaults.waveletNoiseReduction.preset, .custom)

        // Raster (JPG/TIFF), X3F, and HDR do NOT get default wavelet denoise.
        let jpgDefaults = try Adjustments.sourceDefaults(
            for: URL(fileURLWithPath: "/tmp/sample.jpg"), isRaw: false, sourceIsHDR: false, x3fDefaultMode: { _ in .normal }
        )
        let x3fDefaults = try Adjustments.sourceDefaults(
            for: URL(fileURLWithPath: "/tmp/sample.x3f"), isRaw: true, sourceIsHDR: false, x3fDefaultMode: { _ in .normal }
        )
        let hdrDefaults = try Adjustments.sourceDefaults(
            for: URL(fileURLWithPath: "/tmp/sample.dng"), isRaw: true, sourceIsHDR: true, x3fDefaultMode: { _ in .normal }
        )
        XCTAssertEqual(jpgDefaults.waveletNoiseReduction, legacyOff)
        XCTAssertEqual(x3fDefaults.waveletNoiseReduction, legacyOff)
        XCTAssertEqual(hdrDefaults.waveletNoiseReduction, legacyOff)

        // Build without wavelet denoise silently disables default without error.
        XCTAssertEqual(
            WaveletDenoiseSettings.initialForNewPhoto(isRaw: true, isX3f: false, isHDREditing: false, waveletAvailable: false),
            legacyOff
        )

        // Untouched new RAW is NOT marked modified; editing or turning off IS modified; reset returns to new default.
        let newRawCtx = EditorAdjustmentContext(
            isRaw: true, defaultExposureMode: rawDefaults.exposureMode, neutralFilmID: "",
            analogAvailable: true, defaultWaveletDenoise: expectedNewRaw
        )
        let untouched = PhotoEditState(settings: rawDefaults, filmID: "")
        XCTAssertFalse(EditorAdjustmentRules.isModified(scope: .tool(.denoise), snapshot: untouched, context: newRawCtx))
        XCTAssertFalse(EditorAdjustmentRules.isModified(scope: .all, snapshot: untouched, context: newRawCtx))
        XCTAssertNil(MacEditPersistence.editedRevision(for: untouched, atPath: "/tmp/sample.arw", analogAvailable: true))

        var turnedOff = untouched
        turnedOff.settings.setDenoiseEnabled(false)
        XCTAssertTrue(EditorAdjustmentRules.isModified(scope: .tool(.denoise), snapshot: turnedOff, context: newRawCtx))
        XCTAssertTrue(EditorAdjustmentRules.isModified(scope: .all, snapshot: turnedOff, context: newRawCtx))
        if case .candidate(let resetState) = EditorAdjustmentRules.prepareReset(scope: .tool(.denoise), snapshot: turnedOff, context: newRawCtx) {
            XCTAssertEqual(resetState.settings.waveletNoiseReduction, expectedNewRaw)
        } else {
            XCTFail("Resetting denoise on new RAW must restore default color noise (0, 10, 0)")
        }

        var editedExposure = untouched
        editedExposure.settings.exposure = 0.75
        if case .candidate(let resetAll) = EditorAdjustmentRules.prepareReset(scope: .all, snapshot: editedExposure, context: newRawCtx) {
            XCTAssertEqual(resetAll.settings.exposure, 0)
            XCTAssertEqual(resetAll.settings.waveletNoiseReduction, expectedNewRaw)
            XCTAssertFalse(EditorAdjustmentRules.isModified(scope: .all, snapshot: resetAll, context: newRawCtx))
        } else {
            XCTFail("Reset all on new RAW must restore default color noise (0, 10, 0)")
        }

        // Legacy saved record without wavelet field stays off and is not marked denoise-modified.
        var oldJson: [String: Any] = ["exposure": 0.5]
        let oldDecoded = try JSONDecoder().decode(Adjustments.self, from: JSONSerialization.data(withJSONObject: oldJson))
        XCTAssertEqual(oldDecoded.waveletNoiseReduction, legacyOff)
        let oldBaseline = WaveletDenoiseSettings.resolveOpenBaseline(
            isRaw: true, isX3f: false, isHDREditing: false, restored: oldDecoded.waveletNoiseReduction
        )
        XCTAssertEqual(oldBaseline, legacyOff)
        oldJson["exposure"] = 0.0
        let oldZero = try JSONDecoder().decode(Adjustments.self, from: JSONSerialization.data(withJSONObject: oldJson))
        XCTAssertEqual(oldZero.waveletNoiseReduction, legacyOff)

        // Transfer: copying modified from exposure-only new RAW omits wavelet; preset without wavelet preserves target's default.
        let transferCtx = MacAdjustmentTransferContext(
            identifier: "/tmp/sample.arw", isRaw: true, analogAvailable: true, defaultWaveletDenoise: expectedNewRaw
        )
        let payload = try AdjustmentTransfer.capture(scope: .modified, snapshot: editedExposure, context: transferCtx)
        XCTAssertNil(payload[.waveletDenoise])
        let pasted = try AdjustmentTransfer.prepare(payload: payload, target: untouched, context: transferCtx)
        XCTAssertEqual(pasted.settings.exposure, 0.75)
        XCTAssertEqual(pasted.settings.waveletNoiseReduction, expectedNewRaw)
    }
}
