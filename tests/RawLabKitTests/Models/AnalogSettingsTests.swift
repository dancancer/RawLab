import Foundation
import XCTest
@testable import RawLabKit

final class AnalogSettingsTests: XCTestCase {
    func testAdjustmentsRoundTripAndSchemaVersionGating() throws {
        var settings = Adjustments()
        XCTAssertTrue(settings.isDefault)
        XCTAssertTrue(settings.isAnalogDefault)
        XCTAssertFalse(settings.isAnalogActive)

        // Inactive Analog keeps canonical schema_version unchanged (<= 20).
        let defaultJSON = try settings.sdrSessionStateJSON(isRaster: false)
        let defaultObj = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(defaultJSON.utf8)) as? [String: Any])
        XCTAssertEqual(defaultObj["schema_version"] as? Int, 17)
        let defaultEdits = try XCTUnwrap(defaultObj["edits"] as? [String: Any])
        XCTAssertNil(defaultEdits["optical_diffusion"])
        XCTAssertNil(defaultEdits["film_emulsion"])

        // Enable both Optical Diffusion and Film Emulsion (Scheme A).
        var diff = OpticalDiffusionSettings()
        diff.enabled = true
        diff.family = "Black Pro-Mist"
        diff.preset = "Quarter"
        diff.intensity = 1.25
        diff.focalMm = 85.0
        diff.highlightBoostEV = 0.75
        diff.highlightRecovery.enabled = true
        settings.opticalDiffusionSettings = diff

        var film = FilmEmulsionSettings()
        film.enabled = true
        film.stock = "Portra 400"
        film.format = .f120
        film.strength = 0.9
        film.exposureEV = 0.25
        film.halation.enabled = true
        film.halation.amount = 0.8
        film.grain.enabled = true
        film.grain.amount = 1.15
        film.grain.isoOverride = 800
        film.lab.vibrance = 0.3
        film.acutance.enabled = true
        settings.filmEmulsionSettings = film

        XCTAssertFalse(settings.isDefault)
        XCTAssertTrue(settings.isAnalogActive)
        XCTAssertTrue(settings.filmEmulsionSettings.usesProAdvanced)

        // Adjustments Codable round-trip preserves every field identically.
        let encoded = try JSONEncoder().encode(settings)
        let decoded = try JSONDecoder().decode(Adjustments.self, from: encoded)
        XCTAssertEqual(decoded.opticalDiffusionSettings, diff)
        XCTAssertEqual(decoded.filmEmulsionSettings, film)
        XCTAssertEqual(decoded, settings)

        // CanonicalEditRecipe emits schema_version 21 with snake_case optical_diffusion & film_emulsion.
        let sessionJSON = try decoded.sdrSessionStateJSON(isRaster: false)
        let sessionObj = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(sessionJSON.utf8)) as? [String: Any])
        XCTAssertEqual(sessionObj["schema_version"] as? Int, 21)
        let edits = try XCTUnwrap(sessionObj["edits"] as? [String: Any])
        let diffObj = try XCTUnwrap(edits["optical_diffusion"] as? [String: Any])
        XCTAssertEqual(diffObj["family"] as? String, "Black Pro-Mist")
        XCTAssertEqual(diffObj["preset"] as? String, "Quarter")
        XCTAssertEqual(diffObj["focal_mm"] as? Double, 85.0)
        XCTAssertEqual(diffObj["highlight_boost_ev"] as? Double, 0.75)

        let filmObj = try XCTUnwrap(edits["film_emulsion"] as? [String: Any])
        XCTAssertEqual(filmObj["stock"] as? String, "Portra 400")
        XCTAssertEqual(filmObj["format"] as? String, "120")
        XCTAssertEqual(filmObj["print_profile"] as? String, "auto")
        let grainObj = try XCTUnwrap(filmObj["grain"] as? [String: Any])
        XCTAssertEqual(grainObj["iso"] as? Double, 800.0)

        // EditorAdjustmentRules recognizes Analog modifications for Reset All and .group(.looks).
        let snap = PhotoEditState(settings: settings, filmID: nil)
        let ctx = EditorAdjustmentContext(isRaw: true, defaultExposureMode: .preview, neutralFilmID: "", analogAvailable: true)
        XCTAssertTrue(EditorAdjustmentRules.isModified(.all, snapshot: snap, context: ctx))
        XCTAssertTrue(EditorAdjustmentRules.isModified(.group(.looks), snapshot: snap, context: ctx))
        if case let .candidate(looksReset, _) = EditorAdjustmentRules.prepareReset(.group(.looks), snapshot: snap, context: ctx) {
            XCTAssertTrue(looksReset.settings.isAnalogDefault)
            XCTAssertNil(looksReset.settings.opticalDiffusion)
            XCTAssertNil(looksReset.settings.filmEmulsion)
        } else {
            XCTFail("Expected Reset Looks group to clear Analog settings")
        }
        if case let .candidate(resetSnap, _) = EditorAdjustmentRules.prepareReset(.all, snapshot: snap, context: ctx) {
            XCTAssertTrue(resetSnap.settings.isAnalogDefault)
            XCTAssertNil(resetSnap.settings.opticalDiffusion)
            XCTAssertNil(resetSnap.settings.filmEmulsion)
        } else {
            XCTFail("Expected Reset All to clear Analog settings")
        }
    }

    func testAllV21FormatsAndZeroIsoDecodeCleanly() throws {
        let allFormats = ["8mm", "16mm", "35mm", "135", "120", "645", "65mm", "6x7", "4x5"]
        for rawFmt in allFormats {
            let json = """
            {
              "enabled": true,
              "stock": "Portra 160",
              "format": "\(rawFmt)",
              "grain": { "enabled": true, "amount": 1.0, "iso": 0.0, "exposure_coupling": 1.0 }
            }
            """
            let decoded = try JSONDecoder().decode(FilmEmulsionSettings.self, from: Data(json.utf8))
            XCTAssertEqual(decoded.format.rawValue, rawFmt)
            XCTAssertEqual(decoded.grain.isoOverride, 0.0)
            XCTAssertTrue(decoded.isValid)
        }
    }

    func testInvalidAnalogSettingsRejected() {
        var badDiff = OpticalDiffusionSettings()
        badDiff.enabled = true
        badDiff.intensity = 99.0
        XCTAssertFalse(badDiff.isValid)

        var badFilm = FilmEmulsionSettings()
        badFilm.enabled = true
        badFilm.strength = -0.5
        XCTAssertFalse(badFilm.isValid)

        let state1 = CanonicalEditRecipe.State(opticalDiffusion: badDiff)
        XCTAssertThrowsError(try CanonicalEditRecipe.encode(state1)) { error in
            XCTAssertEqual(error as? CanonicalEditRecipeError, .invalidOpticalDiffusion)
        }

        let state2 = CanonicalEditRecipe.State(filmEmulsion: badFilm)
        XCTAssertThrowsError(try CanonicalEditRecipe.encode(state2)) { error in
            XCTAssertEqual(error as? CanonicalEditRecipeError, .invalidFilmEmulsion)
        }
    }

    func testGrainDefaultFalseOmittedGrainTransferAndDisabledNormalization() throws {
        // Engine contract: AnalogGrainSettings.enabled defaults to false across all clients.
        XCTAssertFalse(AnalogGrainSettings().enabled)
        XCTAssertFalse(FilmEmulsionSettings().grain.enabled)

        // Omitting `grain` in a film_emulsion payload must decode & transfer with grain.enabled == false.
        let omittedGrainJSON = """
        { "enabled": true, "stock": "Portra 400", "format": "35mm", "strength": 0.85 }
        """
        let decodedFilm = try JSONDecoder().decode(FilmEmulsionSettings.self, from: Data(omittedGrainJSON.utf8))
        XCTAssertTrue(decodedFilm.enabled)
        XCTAssertFalse(decodedFilm.grain.enabled)

        let source = AdjustmentTransferSource(identifier: "omitted-grain.ARW", isRaw: true, processingVersion: 3, recipe: nil)
        let transferPayload = try AdjustmentTransferPayload(source: source, values: [
            AdjustmentTransferField.filmEmulsion.rawValue: .object([
                "enabled": .boolean(true),
                "stock": .string("Portra 400"),
                "format": .string("35mm"),
                "strength": .number(0.85)
            ])
        ])
        let ctx = AdjustmentTransferContext(identifier: "target.ARW", isRaw: true)
        let applied = try MacAdjustmentTransfer.prepare(payload: transferPayload, target: PhotoEditState(settings: Adjustments()), context: ctx)
        XCTAssertEqual(applied.settings.filmEmulsion?.stock, "Portra 400")
        XCTAssertEqual(applied.settings.filmEmulsion?.grain.enabled, false)

        // Applying disabled default objects (including Android/Windows-serialized iso: 0.0) must normalize to nil
        // and leave Modified capture empty rather than flagging default Analog fields as modified.
        let disabledPayload = try AdjustmentTransferPayload(source: source, values: [
            AdjustmentTransferField.opticalDiffusion.rawValue: .object(["enabled": .boolean(false)]),
            AdjustmentTransferField.filmEmulsion.rawValue: .object([
                "enabled": .boolean(false),
                "grain": .object(["enabled": .boolean(false), "iso": .number(0.0)])
            ])
        ])
        let normalized = try MacAdjustmentTransfer.prepare(payload: disabledPayload, target: applied, context: ctx)
        XCTAssertNil(normalized.settings.opticalDiffusion)
        XCTAssertNil(normalized.settings.filmEmulsion)
        XCTAssertThrowsError(try MacAdjustmentTransfer.capture(scope: .modified, snapshot: normalized, context: ctx)) { error in
            XCTAssertEqual(error as? AdjustmentTransferError, .emptyScope)
        }
    }

    func testNegativeScanV26EncodingAndDefaultPrintElision() throws {
        var printFilm = FilmEmulsionSettings()
        printFilm.enabled = true
        printFilm.stock = "Portra 400"
        let printJson = try CanonicalEditRecipe.encode(CanonicalEditRecipe.State(filmEmulsion: printFilm))
        let printObj = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(printJson.utf8)) as? [String: Any])
        XCTAssertEqual(printObj["schema_version"] as? Int, 21)
        let printFilmObj = try XCTUnwrap((printObj["edits"] as? [String: Any])?["film_emulsion"] as? [String: Any])
        XCTAssertNil(printFilmObj["output_mode"])
        XCTAssertNil(printFilmObj["negative_scan"])

        var scanFilm = printFilm
        scanFilm.outputMode = .negativeScan
        scanFilm.negativeScan = AnalogNegativeScanSettings(
            redNm: 660, greenNm: 540, blueNm: 445, bandwidthNm: 35,
            autoWb: .smallerCast, exposureEV: 0.4, contrast: 1.2,
            cyan: 0.1, magenta: -0.1, yellow: 0.2
        )
        let scanJson = try CanonicalEditRecipe.encode(CanonicalEditRecipe.State(filmEmulsion: scanFilm))
        let scanObj = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(scanJson.utf8)) as? [String: Any])
        XCTAssertEqual(scanObj["schema_version"] as? Int, 26)
        let scanFilmObj = try XCTUnwrap((scanObj["edits"] as? [String: Any])?["film_emulsion"] as? [String: Any])
        XCTAssertEqual(scanFilmObj["output_mode"] as? String, "negative_scan")

        let source = AdjustmentTransferSource(identifier: "scan.ARW", isRaw: true, processingVersion: 4, recipe: nil)
        let transferPayload = try AdjustmentTransferPayload(source: source, values: [
            AdjustmentTransferField.filmEmulsion.rawValue: scanFilm.transferValue
        ])
        let ctx = AdjustmentTransferContext(identifier: "dst.ARW", isRaw: true)
        let prepared = try MacAdjustmentTransfer.prepare(payload: transferPayload, target: PhotoEditState(settings: Adjustments()), context: ctx)
        XCTAssertEqual(prepared.settings.filmEmulsion, scanFilm)
    }

    func testNegativeScanEightPresetsAndCustomFallback() {
        XCTAssertEqual(AnalogNegativeScanPreset.allCases.count, 8)
        for preset in AnalogNegativeScanPreset.allCases {
            XCTAssertEqual(AnalogNegativeScanPreset.matching(preset.settings), preset)
            XCTAssertEqual(AnalogNegativeScanPreset.selectionID(for: preset.settings), preset.id)
        }
        // Within 1e-4 tolerance matches preset
        var within = AnalogNegativeScanPreset.exposurePlus07.settings
        within.exposureEV += 5e-5
        XCTAssertEqual(AnalogNegativeScanPreset.matching(within), .exposurePlus07)
        // Beyond 1e-4 falls back to Custom
        var custom = AnalogNegativeScanPreset.exposurePlus07.settings
        custom.exposureEV += 2e-4
        XCTAssertNil(AnalogNegativeScanPreset.matching(custom))
        XCTAssertEqual(AnalogNegativeScanPreset.selectionID(for: custom), AnalogNegativeScanPreset.customID)
    }

    func testStockCatalogDecodesDisplayNameAndHalationDefaults() throws {
        let json = """
        [
          {
            "name": "CineStill 800T",
            "display_name": "800T Halation-Free",
            "system": "PhotoColor",
            "default_print": "photocolor_std",
            "monochrome": false,
            "reversal": false,
            "unbacked_halation": true,
            "halation_default_amount": 1.35,
            "halation_default_amber": 0.22,
            "native_iso": 800,
            "grain_factor": 1.06,
            "tier": "pro"
          },
          {
            "name": "Portra 160",
            "system": "PhotoColor",
            "default_print": "photocolor_std",
            "monochrome": false,
            "reversal": false,
            "native_iso": 160,
            "grain_factor": 0.87,
            "tier": "free"
          }
        ]
        """
        let items = try JSONDecoder().decode([AnalogStockCatalogItem].self, from: Data(json.utf8))
        XCTAssertEqual(items.count, 2)
        XCTAssertEqual(items[0].name, "CineStill 800T")
        XCTAssertEqual(items[0].displayName, "800T Halation-Free")
        XCTAssertTrue(items[0].unbackedHalation)
        XCTAssertEqual(items[0].halationDefaultAmount, 1.35, accuracy: 1e-6)
        XCTAssertEqual(items[0].halationDefaultAmber, 0.22, accuracy: 1e-6)

        XCTAssertEqual(items[1].name, "Portra 160")
        XCTAssertEqual(items[1].displayName, "Portra 160")
        XCTAssertFalse(items[1].unbackedHalation)
        XCTAssertEqual(items[1].halationDefaultAmount, 0.65, accuracy: 1e-6)
        XCTAssertEqual(items[1].halationDefaultAmber, 0.26, accuracy: 1e-6)
    }
}
