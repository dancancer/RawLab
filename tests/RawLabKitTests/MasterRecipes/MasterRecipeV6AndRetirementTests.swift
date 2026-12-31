import Foundation
import XCTest
@testable import RawLabKit
@testable import RawLabNativeTypes

final class MasterRecipeV6AndRetirementTests: XCTestCase {
    private let cameraWB = WhiteBalance(temperature: 5300, tint: 6)

    // MARK: - Task 65: CineStill 800T Retirement

    func testRetiredCinestillCatalogAndLookupSeparation() throws {
        XCTAssertEqual(MasterRecipe.allRecipes.count, 14, "Catalog retains all 14 entries for legacy lookup")
        XCTAssertEqual(MasterRecipe.selectableRecipes.count, 13, "Selectable catalog excludes retired cinestill_800t")
        XCTAssertFalse(MasterRecipe.selectableRecipes.contains(where: { $0.id == "cinestill_800t" }))

        let retired = try XCTUnwrap(MasterRecipe.recipe(for: "cinestill_800t"))
        XCTAssertTrue(retired.isRetired)
        XCTAssertEqual(retired.version, 5)
        XCTAssertNotNil(retired.legacyLutFileName)

        for active in MasterRecipe.selectableRecipes {
            XCTAssertFalse(active.isRetired, "\(active.id) must remain selectable")
            XCTAssertEqual(active.version, 6, "\(active.id) must be settingsVersion 6")
        }

        var state = Adjustments()
        state.exposure = 0.4
        let applied = state.applyMasterRecipe(retired, fromOriginal: false, isRaw: true)
        XCTAssertFalse(applied, "Applying a retired recipe must be refused")
        XCTAssertNil(state.masterRecipeID)
        XCTAssertNil(state.recipeOverlay)
        XCTAssertEqual(state.exposure, 0.4)
    }

    func testLegacyCinestillRecordRendersResetsCopiesAndDisablesApplyFromOriginal() throws {
        let retired = try XCTUnwrap(MasterRecipe.recipe(for: "cinestill_800t"))
        var legacy = Adjustments()
        legacy.resolveWhiteBalance(cameraWB)
        legacy.masterRecipeID = retired.id
        legacy.masterRecipeSettingsVersion = 5
        legacy.recipeOverlay = nil
        legacy.exposure = retired.exposureDelta
        legacy.highlights = -retired.highlightsDelta / 100
        legacy.shadows = retired.shadowsDelta / 100
        legacy.contrast = 1 + retired.contrastDelta / 100
        legacy.saturation = 1 + retired.saturationDelta / 100
        legacy.tint = retired.tintDelta
        legacy.hsl = retired.hsl
        legacy.strength = 0.75

        XCTAssertTrue(legacy.hasLegacyRecipeTint)
        XCTAssertFalse(legacy.hasActiveRecipeOverlay)
        XCTAssertFalse(legacy.canApplyRecipeFromOriginal(isRaw: true),
                       "Apply from original must be disabled when the active recipe is retired")

        let jsonStr = try legacy.sdrSessionStateJSON(isRaster: false)
        let json = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(jsonStr.utf8)) as? [String: Any])
        let edits = try XCTUnwrap(json["edits"] as? [String: Any])
        let mr = try XCTUnwrap(edits["master_recipe"] as? [String: Any])
        XCTAssertNil(mr["stacks_base"], "Legacy retired recipe must not enable stacks_base")
        XCTAssertEqual((edits["exposure"] as? [String: Any])?["ev"] as? Double ?? 0,
                       retired.exposureDelta * 0.75, accuracy: 1e-5)

        let snap = try RFB1Snapshot.sdr(legacy, isRaster: false)
        XCTAssertFalse(snap.masterRecipeOverlay.stacksBase)
        XCTAssertTrue(snap.masterRecipeActive)

        var cleared = legacy
        XCTAssertTrue(cleared.clearMasterRecipe(isRaw: true), "Legacy retired recipe still detaches cleanly")
        XCTAssertNil(cleared.masterRecipeID)

        let ctx = MacAdjustmentTransferContext(
            identifier: "legacy-cs",
            isRaw: true,
            availableLookIDs: ["recipe:cinestill_800t"]
        )
        let payload = try MacAdjustmentTransfer.capture(
            scope: .all,
            snapshot: MacPhotoEditState(settings: legacy, filmID: "", masterRecipeID: retired.id),
            context: ctx
        )
        var target = Adjustments()
        target.resolveWhiteBalance(cameraWB)
        let pasted = try MacAdjustmentTransfer.prepare(
            payload: payload,
            target: MacPhotoEditState(settings: target, filmID: "", masterRecipeID: nil),
            context: ctx
        )
        XCTAssertEqual(pasted.masterRecipeID, "cinestill_800t")
        XCTAssertEqual(pasted.settings.recipeSettingsVersion, 5)
        XCTAssertNil(pasted.settings.recipeOverlay)
    }

    // MARK: - Task 60 Rules 1, 2, 3, 4: Sliders, Apply, Cancel, Apply from Original

    func testRule1To3BaseSlidersPreservedAcrossApplySwitchStrengthAndCancel() throws {
        var s = Adjustments()
        s.resolveWhiteBalance(cameraWB)
        s.exposure = 0.65
        s.highlights = -0.25
        s.shadows = 0.30
        s.whiteBalanceMode = .custom
        s.temperature = 6100
        s.tint = -9
        s.setEffect(.vignetteAmount, to: -20)

        let hamada = MasterRecipe.hamadaDaylightV2
        let casson = MasterRecipe.danielCassonAutumn
        XCTAssertTrue(s.applyMasterRecipe(hamada, fromOriginal: false, isRaw: true))
        XCTAssertEqual(s.masterRecipeID, hamada.id)
        XCTAssertEqual(s.masterRecipeSettingsVersion, 6)
        XCTAssertEqual(s.recipeOverlay, hamada.overlay)
        XCTAssertTrue(s.hasActiveRecipeOverlay)
        XCTAssertFalse(s.hasLegacyRecipeTint)

        // Rule 1 & 2: 5 base values untouched
        XCTAssertEqual(s.exposure, 0.65)
        XCTAssertEqual(s.highlights, -0.25)
        XCTAssertEqual(s.shadows, 0.30)
        XCTAssertEqual(s.whiteBalanceMode, .custom)
        XCTAssertEqual(s.temperature, 6100)
        XCTAssertEqual(s.tint, -9)

        // Consecutive recipe switches never accumulate
        XCTAssertTrue(s.applyMasterRecipe(casson, fromOriginal: false, isRaw: true))
        XCTAssertEqual(s.masterRecipeID, casson.id)
        XCTAssertEqual(s.recipeOverlay, casson.overlay)
        XCTAssertEqual(s.exposure, 0.65)
        XCTAssertEqual(s.highlights, -0.25)
        XCTAssertEqual(s.shadows, 0.30)
        XCTAssertEqual(s.temperature, 6100)
        XCTAssertEqual(s.tint, -9)
        XCTAssertEqual(s.contrast, 1 + casson.contrastDelta / 100, accuracy: 1e-9)

        // Rule 1: at 0% strength, raw base exposure still passes through unchanged to lutools
        s.strength = 0
        s.exposure = 1.1
        let zeroJSON = try s.sdrSessionStateJSON(isRaster: false)
        let zeroObj = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(zeroJSON.utf8)) as? [String: Any])
        let zeroEdits = try XCTUnwrap(zeroObj["edits"] as? [String: Any])
        XCTAssertEqual((zeroEdits["exposure"] as? [String: Any])?["ev"] as? Double ?? 0, 1.1, accuracy: 1e-5)
        let zeroMR = try XCTUnwrap(zeroEdits["master_recipe"] as? [String: Any])
        XCTAssertEqual(zeroMR["stacks_base"] as? Bool, true)
        XCTAssertEqual(zeroMR["strength"] as? Double ?? -1, 0, accuracy: 1e-6)
        XCTAssertEqual(zeroMR["exposure_delta_ev"] as? Double ?? 0, casson.overlay.exposure, accuracy: 1e-6)

        // Rule 3: Double-click single base slider reset keeps recipe intact
        let rawCtx = EditorAdjustmentContext(isRaw: true, defaultExposureMode: .previewDisplay, neutralFilmID: "", analogAvailable: true)
        guard case .candidate(let expReset) = EditorAdjustmentRules.prepareReset(
            scope: .tool(.exposure),
            snapshot: PhotoEditState(settings: s, filmID: "", masterRecipeID: casson.id),
            context: rawCtx
        ) else {
            return XCTFail("Expected single exposure reset candidate")
        }
        XCTAssertEqual(expReset.settings.exposure, 0)
        XCTAssertEqual(expReset.settings.masterRecipeID, casson.id)
        XCTAssertEqual(expReset.settings.recipeOverlay, casson.overlay)
        XCTAssertEqual(expReset.settings.highlights, -0.25)

        // Rule 3: Cancelling v6 recipe preserves 5 base values, clears recipe/overlay/style, requires no camera WB
        s.strength = 0.8
        let noCamCtx = EditorAdjustmentContext(isRaw: true, defaultExposureMode: .previewDisplay, cameraTemperature: nil, cameraTint: nil, analogAvailable: true)
        let cancelRes = EditorAdjustmentRules.prepareReset(
            .tool(.recipe),
            snapshot: PhotoEditState(settings: s, filmID: "", masterRecipeID: casson.id),
            context: noCamCtx
        )
        guard case .candidate(let cancelled, let requiresConfirm) = cancelRes else {
            return XCTFail("v6 recipe cancel must not block without camera WB")
        }
        XCTAssertFalse(requiresConfirm, "v6 cancel does not materialize fields so needs no confirmation")
        XCTAssertNil(cancelled.settings.masterRecipeID)
        XCTAssertNil(cancelled.settings.recipeOverlay)
        XCTAssertEqual(cancelled.settings.exposure, 1.1)
        XCTAssertEqual(cancelled.settings.highlights, -0.25)
        XCTAssertEqual(cancelled.settings.shadows, 0.30)
        XCTAssertEqual(cancelled.settings.temperature, 6100)
        XCTAssertEqual(cancelled.settings.tint, -9)
        XCTAssertEqual(cancelled.settings.contrast, 1.0)
        XCTAssertEqual(cancelled.settings.saturation, 1.0)
        XCTAssertTrue(cancelled.settings.hslSettings.isIdentity)
        XCTAssertEqual(cancelled.settings.effectSettings.vignetteAmount, -20, "User vignette survives recipe cancel")

        // Rule 3: Reset all clears everything
        guard case .candidate(let allReset) = EditorAdjustmentRules.prepareReset(
            scope: .all,
            snapshot: PhotoEditState(settings: s, filmID: "", masterRecipeID: casson.id),
            context: rawCtx
        ) else {
            return XCTFail("Expected full reset candidate")
        }
        XCTAssertNil(allReset.settings.masterRecipeID)
        XCTAssertNil(allReset.settings.recipeOverlay)
        XCTAssertEqual(allReset.settings.exposure, 0)
        XCTAssertEqual(allReset.settings.highlights, 0)
        XCTAssertEqual(allReset.settings.shadows, 0)
        XCTAssertEqual(allReset.settings.whiteBalanceMode, .camera)
    }

    func testRule4ApplyFromOriginalEnabledStatesAndAction() {
        var s = Adjustments()
        s.resolveWhiteBalance(cameraWB)
        XCTAssertFalse(s.canApplyRecipeFromOriginal(isRaw: true), "Disabled when no recipe is selected")

        s.applyMasterRecipe(.hamadaDaylightV2)
        XCTAssertFalse(s.canApplyRecipeFromOriginal(isRaw: true), "Disabled when 5 base values are already original")

        s.exposure = 0.5
        s.highlights = -0.2
        s.shadows = 0.15
        s.whiteBalanceMode = .custom
        s.temperature = 6200
        s.tint = 12
        s.strength = 0.6
        XCTAssertTrue(s.canApplyRecipeFromOriginal(isRaw: true))

        XCTAssertTrue(s.applyCurrentRecipeFromOriginal(isRaw: true))
        XCTAssertEqual(s.masterRecipeID, MasterRecipe.hamadaDaylightV2.id)
        XCTAssertEqual(s.recipeOverlay, MasterRecipe.hamadaDaylightV2.overlay)
        XCTAssertEqual(s.exposure, 0)
        XCTAssertEqual(s.highlights, 0)
        XCTAssertEqual(s.shadows, 0)
        XCTAssertEqual(s.whiteBalanceMode, .camera)
        XCTAssertEqual(s.temperature, cameraWB.temperature)
        XCTAssertEqual(s.tint, cameraWB.tint)
        XCTAssertEqual(s.strength, 1.0)
        XCTAssertFalse(s.canApplyRecipeFromOriginal(isRaw: true), "Disabled immediately after applying from original")

        // Raster variant
        var jpg = Adjustments()
        jpg.applyMasterRecipe(.hamadaDaylightV2, fromOriginal: false, isRaw: false)
        XCTAssertFalse(jpg.canApplyRecipeFromOriginal(isRaw: false))
        jpg.temperature = 7200
        jpg.tint = -8
        XCTAssertTrue(jpg.canApplyRecipeFromOriginal(isRaw: false))
        XCTAssertTrue(jpg.applyCurrentRecipeFromOriginal(isRaw: false))
        XCTAssertEqual(jpg.temperature, 6500)
        XCTAssertEqual(jpg.tint, 0)
        XCTAssertFalse(jpg.canApplyRecipeFromOriginal(isRaw: false))

        // Shared L10n keys exist
        XCTAssertFalse(L10n.text("从原片套用").isEmpty)
        XCTAssertFalse(L10n.text("把曝光、色温、色调、高光和阴影恢复到原片，再套用当前配方").isEmpty)
    }

    // MARK: - Task 60 Rules 5, 6, 10: Raster WB, Legacy Switch, JSON/RFB1/Export

    func testRule5And10RasterWBUnlockedAndSentWithRFB1AndJSONOverlay() throws {
        var jpg = Adjustments()
        jpg.temperature = 7100
        jpg.tint = -11
        jpg.exposure = -0.35
        jpg.highlights = 0.2
        jpg.shadows = 0.15
        XCTAssertTrue(jpg.applyMasterRecipe(.hamadaDaylightV2, fromOriginal: false, isRaw: false))
        jpg.strength = 0.8

        let resolved = jpg.resolvedForRaster
        XCTAssertEqual(resolved.temperature, 7100, "v6 resolvedForRaster must preserve raster relative temperature")
        XCTAssertEqual(resolved.tint, -11, "v6 resolvedForRaster must preserve raster relative tint")
        XCTAssertEqual(resolved.recipeOverlay, MasterRecipe.hamadaDaylightV2.overlay)

        let jsonStr = try jpg.sdrSessionStateJSON(isRaster: true)
        let json = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(jsonStr.utf8)) as? [String: Any])
        let edits = try XCTUnwrap(json["edits"] as? [String: Any])
        let wb = try XCTUnwrap(edits["white_balance"] as? [String: Any])
        XCTAssertEqual(wb["mode"] as? String, "relative")
        XCTAssertEqual(wb["relative_temperature"] as? Double ?? 0, 7100, accuracy: 1e-6)
        XCTAssertEqual(wb["relative_tint"] as? Double ?? 0, -11, accuracy: 1e-6)
        let mr = try XCTUnwrap(edits["master_recipe"] as? [String: Any])
        XCTAssertEqual(mr["active"] as? Bool, true)
        XCTAssertEqual(mr["stacks_base"] as? Bool, true)
        XCTAssertEqual(mr["strength"] as? Double ?? 0, 0.8, accuracy: 1e-6)
        XCTAssertEqual(mr["exposure_delta_ev"] as? Double ?? 0, MasterRecipe.hamadaDaylightV2.overlay.exposure, accuracy: 1e-6)
        XCTAssertEqual(mr["tint_delta"] as? Double ?? 0, MasterRecipe.hamadaDaylightV2.overlay.tint, accuracy: 1e-6)

        // RFB1 binary TLV encodes raw base + overlay tags on raster too
        let snap = try RFB1Snapshot.sdr(jpg, isRaster: true)
        XCTAssertTrue(snap.masterRecipeActive)
        XCTAssertTrue(snap.masterRecipeOverlay.stacksBase)
        XCTAssertEqual(snap.exposureEv, Float(-0.35), accuracy: 1e-6)
        XCTAssertEqual(snap.wbMode, 4, "Relative WB mode on raster")
        XCTAssertEqual(snap.wbTempKelvin, 7100, accuracy: 1e-3)
        XCTAssertEqual(snap.wbTint, -11, accuracy: 1e-3)
        XCTAssertEqual(snap.masterRecipeOverlay.exposureDeltaEv, Float(MasterRecipe.hamadaDaylightV2.overlay.exposure), accuracy: 1e-6)

        let fullFrame = RFB1ParamEncoder.encodeFullSnapshot(snap)
        XCTAssertGreaterThan(fullFrame.count, 16)
        var switched = jpg
        switched.applyMasterRecipe(.danielCassonAutumn, fromOriginal: false, isRaw: true)
        let snap2 = try RFB1Snapshot.sdr(switched, isRaster: true)
        let patch = RFB1ParamEncoder.encodePatch(from: snap, to: snap2)
        XCTAssertNotNil(patch, "Switching v6 overlay must emit incremental RFB1 patch")
        XCTAssertEqual(BatchJournalVersionKey.masterRecipeSettings.maxSupportedVersion, 6)
    }

    func testRule6LegacyZeroChangeMismatchedOverlayDropAndLegacyToV6Switch() throws {
        // Mismatched recipeOverlay.id is silently dropped on decode -> legacy semantics
        let mismatchedJSON = """
        {
            "settingsVersion": 2,
            "processing": {"family": "rawlab", "version": 5, "quality": "standard"},
            "x3fMode": "normal-v1",
            "exposureMode": "preview_display",
            "exposure": 0.4,
            "temperature": 5400,
            "tint": 4,
            "whiteBalanceMode": "custom",
            "strength": 0.5,
            "contrast": 1.0,
            "highlights": 0.2,
            "shadows": 0.1,
            "toneCurve": 0.0,
            "saturation": 1.0,
            "sharpening": 0.0,
            "rawNoiseReduction": 0.0,
            "chromaNoiseReduction": 0,
            "waveletNoiseReduction": {"enabled": false, "luma": 0, "chroma": 46, "coarse": 50, "preset": "detail"},
            "aiDenoiseEnabled": false,
            "supportsRawNoiseReduction": false,
            "masterRecipeID": "hamada_daylight_v2",
            "masterRecipeSettingsVersion": 6,
            "recipeOverlay": {"id": "daniel_casson_autumn", "exposure": 0.1, "highlights": 0.1, "shadows": 0.1, "tint": 1.0}
        }
        """.data(using: .utf8)!
        let decoded = try JSONDecoder().decode(Adjustments.self, from: mismatchedJSON)
        XCTAssertNil(decoded.recipeOverlay, "Mismatched recipeOverlay must be dropped on decode")
        XCTAssertTrue(decoded.hasLegacyRecipeTint)
        XCTAssertFalse(decoded.hasActiveRecipeOverlay)
        XCTAssertEqual(decoded.resolvedRenderValues().exposureEV, Float(0.2), accuracy: 1e-5,
                       "Legacy fallback retains exposure * strength")

        // Switching legacy record to a v6 recipe resets exp/hl/sh/tint to 0 while preserving custom RAW temperature
        var switching = decoded
        XCTAssertTrue(switching.applyMasterRecipe(.danielCassonAutumn, fromOriginal: false, isRaw: true))
        XCTAssertEqual(switching.exposure, 0)
        XCTAssertEqual(switching.highlights, 0)
        XCTAssertEqual(switching.shadows, 0)
        XCTAssertEqual(switching.whiteBalanceMode, .custom)
        XCTAssertEqual(switching.temperature, 5400, "Custom RAW temperature preserved on legacy->v6 switch")
        XCTAssertEqual(switching.tint, 0, "Legacy recipe tint reset to 0 on legacy->v6 switch")
        XCTAssertEqual(switching.recipeOverlay, MasterRecipe.danielCassonAutumn.overlay)
    }

    // MARK: - Task 60 Rules 7, 8, 11: Preview Key, Transfer, Analog Scaling

    func testRule7PreviewKeyTracksAllFiveBaseValuesAndDefaultsTo13SelectableRecipes() {
        let base = Adjustments()
        let key0 = MasterRecipePreviewPlan.makeKey(sourceID: "photo.ARW", settings: base, isRaw: true)!

        var withExp = base; withExp.exposure = 0.4
        var withHi = base; withHi.highlights = -0.3
        var withSh = base; withSh.shadows = 0.25
        var withTemp = base; withTemp.whiteBalanceMode = .custom; withTemp.temperature = 4800
        var withTint = base; withTint.whiteBalanceMode = .custom; withTint.tint = 12
        for variant in [withExp, withHi, withSh, withTemp, withTint] {
            XCTAssertNotEqual(MasterRecipePreviewPlan.makeKey(sourceID: "photo.ARW", settings: variant, isRaw: true), key0)
        }

        // Switching recipes & dragging strength does NOT invalidate thumbnail key
        var withRecipe = withExp
        withRecipe.applyMasterRecipe(.hamadaDaylightV2)
        withRecipe.strength = 0.5
        let keyExp = MasterRecipePreviewPlan.makeKey(sourceID: "photo.ARW", settings: withExp, isRaw: true)!
        XCTAssertEqual(MasterRecipePreviewPlan.makeKey(sourceID: "photo.ARW", settings: withRecipe, isRaw: true), keyExp)

        // Default cache renders 13 selectable recipes
        var cache = MasterRecipePreviewCache<String>()
        let batch = cache.prepare(for: keyExp)!
        XCTAssertEqual(batch.pending.count, 13)
        XCTAssertFalse(batch.pending.contains(where: { $0.id == "cinestill_800t" }))
    }

    func testRule8LooksOnlyV6TransferPreservesTargetBaseValuesAndCarriesOverlay() throws {
        let recipe = MasterRecipe.iwonaFairyTale
        var src = Adjustments()
        src.resolveWhiteBalance(cameraWB)
        src.exposure = 0.8
        src.highlights = -0.3
        src.shadows = 0.2
        src.whiteBalanceMode = .custom
        src.temperature = 6400
        src.tint = -10
        src.applyMasterRecipe(recipe)
        src.strength = 0.85

        let ctx = MacAdjustmentTransferContext(
            identifier: "src.ARW",
            isRaw: true,
            availableLookIDs: ["recipe:\(recipe.id)"]
        )
        let styleFields = AdjustmentTransferField.recipeDependencies(version: 6).union([.opticalDiffusion, .filmEmulsion])
        XCTAssertFalse(styleFields.contains(.exposure))
        XCTAssertFalse(styleFields.contains(.highlights))
        XCTAssertFalse(styleFields.contains(.shadows))
        XCTAssertTrue(styleFields.isDisjoint(with: AdjustmentTransferField.whiteBalanceFields))

        let payload = try MacAdjustmentTransfer.capture(
            scope: .custom(styleFields),
            snapshot: MacPhotoEditState(settings: src, filmID: "", masterRecipeID: recipe.id),
            context: ctx
        )
        XCTAssertEqual(payload.source.recipe?.settingsVersion, 6)
        XCTAssertEqual(payload.source.recipe?.recipeOverlay, recipe.overlay)

        // Target RAW keeps all 5 base values and gets full v6 recipe
        var rawDst = Adjustments()
        rawDst.resolveWhiteBalance(cameraWB)
        rawDst.exposure = -0.45
        rawDst.highlights = 0.22
        rawDst.shadows = 0.18
        rawDst.whiteBalanceMode = .custom
        rawDst.temperature = 5800
        rawDst.tint = 7
        let pastedRaw = try MacAdjustmentTransfer.prepare(
            payload: payload,
            target: MacPhotoEditState(settings: rawDst, filmID: "", masterRecipeID: nil),
            context: ctx
        )
        XCTAssertEqual(pastedRaw.masterRecipeID, recipe.id)
        XCTAssertEqual(pastedRaw.settings.recipeOverlay, recipe.overlay)
        XCTAssertEqual(pastedRaw.settings.exposure, -0.45)
        XCTAssertEqual(pastedRaw.settings.highlights, 0.22)
        XCTAssertEqual(pastedRaw.settings.shadows, 0.18)
        XCTAssertEqual(pastedRaw.settings.temperature, 5800)
        XCTAssertEqual(pastedRaw.settings.tint, 7)

        // Target raster keeps relative WB and base values
        var jpgDst = Adjustments()
        jpgDst.exposure = -0.25
        jpgDst.temperature = 5600
        jpgDst.tint = 9
        let jpgCtx = MacAdjustmentTransferContext(identifier: "dst.JPG", isRaw: false, availableLookIDs: ["recipe:\(recipe.id)"])
        let pastedJpg = try MacAdjustmentTransfer.prepare(
            payload: payload,
            target: MacPhotoEditState(settings: jpgDst, filmID: "", masterRecipeID: nil),
            context: jpgCtx
        )
        XCTAssertEqual(pastedJpg.masterRecipeID, recipe.id)
        XCTAssertEqual(pastedJpg.settings.recipeOverlay, recipe.overlay)
        XCTAssertEqual(pastedJpg.settings.exposure, -0.25)
        XCTAssertEqual(pastedJpg.settings.temperature, 5600)
        XCTAssertEqual(pastedJpg.settings.tint, 9)
    }

    func testRule11AnalogOpticalDiffusionAndFilmEmulsionApplyAndScale() throws {
        let withAnalog = try XCTUnwrap(
            MasterRecipe.selectableRecipes.first(where: { $0.opticalDiffusion?.enabled == true || $0.filmEmulsion?.enabled == true })
        )
        var s = Adjustments()
        s.applyMasterRecipe(withAnalog)
        if let diff = withAnalog.opticalDiffusion {
            XCTAssertEqual(s.opticalDiffusionSettings, diff)
            s.strength = 0.5
            XCTAssertEqual(s.renderOpticalDiffusionSettings.intensity, diff.intensity * 0.5, accuracy: 1e-6)
            XCTAssertTrue(s.renderOpticalDiffusionSettings.enabled)
            s.strength = 0.0
            XCTAssertFalse(s.renderOpticalDiffusionSettings.enabled)
            XCTAssertEqual(s.renderOpticalDiffusionSettings.intensity, 0.0)
        }
        if let film = withAnalog.filmEmulsion {
            XCTAssertEqual(s.filmEmulsionSettings, film)
            s.strength = 0.5
            XCTAssertEqual(s.renderFilmEmulsionSettings.strength, min(1.0, film.strength * 0.5), accuracy: 1e-6)
            XCTAssertEqual(s.renderFilmEmulsionSettings.exposureEV, film.exposureEV, "exposure_ev must not scale")
            XCTAssertEqual(s.renderFilmEmulsionSettings.halation, film.halation, "halation must not scale")
            XCTAssertEqual(s.renderFilmEmulsionSettings.grain, film.grain, "grain must not scale")
            s.strength = 2.0
            XCTAssertEqual(s.renderFilmEmulsionSettings.strength, min(1.0, film.strength * 2.0), accuracy: 1e-6)
            s.strength = 0.0
            XCTAssertFalse(s.renderFilmEmulsionSettings.enabled)
            XCTAssertEqual(s.renderFilmEmulsionSettings.strength, 0.0)
        }

        // EditRecordCodec merging preserves/clears recipeOverlay/opticalDiffusion/filmEmulsion properly
        var withOverlay = Adjustments()
        withOverlay.applyMasterRecipe(withAnalog)
        let savedData = try JSONEncoder().encode(PhotoEditState(settings: withOverlay, filmID: "", masterRecipeID: withAnalog.id))
        var cleared = withOverlay
        cleared.clearMasterRecipeV6()
        let clearedData = try JSONEncoder().encode(PhotoEditState(settings: cleared, filmID: "", masterRecipeID: nil))
        let merged = EditRecordCodec.mergingUnknownFields(from: savedData, into: clearedData, hasIdentityWrapper: false)
        let decoded = try JSONDecoder().decode(PhotoEditState.self, from: merged)
        XCTAssertNil(decoded.settings.recipeOverlay, "Clearing recipeOverlay must not be resurrected by unknown-field merge")
        XCTAssertNil(decoded.settings.opticalDiffusion, "Clearing opticalDiffusion must not be resurrected")
        XCTAssertNil(decoded.settings.filmEmulsion, "Clearing filmEmulsion must not be resurrected")
    }

    func testRasterRelativeWhiteBalanceCrossPlatformInteropAndLegacyCompat() throws {
        let fixtureURL = RawLabKitTestSupport.repoRoot
            .appendingPathComponent("lutools/tests/store/raster-relative-wb-v6-interop.json")
        let fixtureData = try Data(contentsOf: fixtureURL)
        let fixture = try XCTUnwrap(JSONSerialization.jsonObject(with: fixtureData) as? [String: Any])
        let expected = try XCTUnwrap(fixture["expected"] as? [String: Any])
        let expTemp = try XCTUnwrap(expected["temperature"] as? Double)
        let expTint = try XCTUnwrap(expected["tint"] as? Double)

        func assertRasterRecordPreservesWb(_ stateObj: [String: Any], label: String) throws {
            let data = try JSONSerialization.data(withJSONObject: stateObj)
            let decoded = try JSONDecoder().decode(PhotoEditState.self, from: data)
            XCTAssertEqual(decoded.settings.whiteBalanceMode, .camera, "\(label): mode must decode as .camera")
            let resolved = decoded.settings.resolvedForRaster
            XCTAssertEqual(resolved.temperature, expTemp, accuracy: 1e-6, "\(label): raster temp preserved")
            XCTAssertEqual(resolved.tint, expTint, accuracy: 1e-6, "\(label): raster tint preserved")
            let wireStr = try decoded.settings.sdrSessionStateJSON(isRaster: true)
            let wire = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(wireStr.utf8)) as? [String: Any])
            let wb = try XCTUnwrap((wire["edits"] as? [String: Any])?["white_balance"] as? [String: Any])
            XCTAssertEqual(wb["mode"] as? String, "relative", "\(label): wire mode must be relative")
            XCTAssertEqual(wb["relative_temperature"] as? Double ?? 0, expTemp, accuracy: 1e-6)
            XCTAssertEqual(wb["relative_tint"] as? Double ?? 0, expTint, accuracy: 1e-6)
        }

        // 1. Unified Mac/MCP/Linux v1 record ("拍摄时设置") and canonical v2 record ("camera")
        let macRecord = try XCTUnwrap(fixture["mac_mcp_and_linux_record"] as? [String: Any])
        let macState = try XCTUnwrap(macRecord["state"] as? [String: Any])
        try assertRasterRecordPreservesWb(macState, label: "mac_mcp_and_linux_record")

        let canonicalState = try XCTUnwrap(fixture["canonical_record"] as? [String: Any])
        try assertRasterRecordPreservesWb(canonicalState, label: "canonical_record")

        // 2. Backwards-compatibility decoding for previously written "relative" / "none" values
        let legacyModes = try XCTUnwrap(fixture["legacy_relative_wb_modes"] as? [String])
        for mode in legacyModes {
            var compat = canonicalState
            var settings = try XCTUnwrap(compat["settings"] as? [String: Any])
            settings["whiteBalanceMode"] = mode
            compat["settings"] = settings
            try assertRasterRecordPreservesWb(compat, label: "compat-\(mode)")

            // Also verify plain JPG without recipe preserves relative WB
            var plain = compat
            plain["masterRecipeID"] = NSNull()
            var plainSettings = try XCTUnwrap(plain["settings"] as? [String: Any])
            plainSettings.removeValue(forKey: "masterRecipeID")
            plainSettings.removeValue(forKey: "recipeOverlay")
            plainSettings["masterRecipeSettingsVersion"] = 3
            plain["settings"] = plainSettings
            try assertRasterRecordPreservesWb(plain, label: "plain-\(mode)")
        }

        // 3. Re-encoding still writes original values ("camera" for v2, "拍摄时设置" for v1)
        let compatV2Data = try JSONEncoder().encode(WhiteBalanceMode.camera)
        XCTAssertEqual(String(data: compatV2Data, encoding: .utf8), "\"camera\"")
        let v1Encoder = JSONEncoder()
        v1Encoder.userInfo[Adjustments.legacyV1EncodingKey] = true
        let compatV1Data = try v1Encoder.encode(WhiteBalanceMode.camera)
        XCTAssertEqual(String(data: compatV1Data, encoding: .utf8), "\"拍摄时设置\"")
    }
}
