import XCTest
@testable import RawLabKit

final class MasterRecipePreviewPlanTests: XCTestCase {
    func testKeyReturnsNilForMissingSourceOrHDREditing() {
        var settings = Adjustments()
        XCTAssertNil(MasterRecipePreviewPlan.makeKey(sourceID: nil, settings: settings, isRaw: true))
        XCTAssertNil(MasterRecipePreviewPlan.makeKey(sourceID: "", settings: settings, isRaw: true))

        var hdr = HDRSettings()
        hdr.mode = .hdr
        settings.hdr = hdr
        XCTAssertNil(MasterRecipePreviewPlan.makeKey(sourceID: "photo-1", settings: settings, isRaw: true))

        hdr.mode = .sdr
        settings.hdr = hdr
        XCTAssertNotNil(MasterRecipePreviewPlan.makeKey(sourceID: "photo-1", settings: settings, isRaw: true))
    }

    func testKeyTracksRawDetailAndPreviewKeepsIt() {
        let on = Adjustments()
        var off = Adjustments()
        off.rawDetail = false
        XCTAssertNotEqual(MasterRecipePreviewPlan.makeKey(sourceID: "a.ARW", settings: on, isRaw: true),
                          MasterRecipePreviewPlan.makeKey(sourceID: "a.ARW", settings: off, isRaw: true),
                          "RAW detail changes the decoded baseline, so recipe thumbnails must re-render")
        XCTAssertFalse(MasterRecipePreviewPlan.previewSettings(from: off, recipe: .hamadaDaylightV2).rawDetail)
    }

    func testKeyIgnoresRecipeOwnedControlsAndTracksBaselineChanges() {
        var base = Adjustments()
        base.exposureMode = .preview
        base.whiteBalanceMode = .camera
        let initialKey = MasterRecipePreviewPlan.makeKey(sourceID: "a.ARW", settings: base, isRaw: true)
        XCTAssertNotNil(initialKey)

        // Switching recipes or editing recipe-owned controls must hit the same preview key.
        var edited = base
        edited.applyMasterRecipe(.hamadaDaylightV2)
        edited.strength = 0.45
        edited.exposure = 1.25
        edited.contrast = 1.3
        edited.saturation = 0.85
        edited.clarity = 18
        edited.setHSL(.hue, channel: 2, value: -15)
        XCTAssertEqual(
            MasterRecipePreviewPlan.makeKey(sourceID: "a.ARW", settings: edited, isRaw: true),
            initialKey,
            "Recipe selection, strength, tone, and color tweaks must not invalidate recipe thumbnail cache"
        )

        // Switching photo, custom WB temperature, geometry, lens, or exposure mode invalidates the key.
        XCTAssertNotEqual(
            MasterRecipePreviewPlan.makeKey(sourceID: "b.ARW", settings: base, isRaw: true),
            initialKey
        )

        var customWB = base
        customWB.whiteBalanceMode = .custom
        customWB.temperature = 4800
        XCTAssertNotEqual(
            MasterRecipePreviewPlan.makeKey(sourceID: "a.ARW", settings: customWB, isRaw: true),
            initialKey
        )

        var cropped = base
        cropped.geometry = GeometrySettings(quarterTurns: 1)
        XCTAssertNotEqual(
            MasterRecipePreviewPlan.makeKey(sourceID: "a.ARW", settings: cropped, isRaw: true),
            initialKey
        )

        var withLens = base
        withLens.lensCorrection = LensCorrectionSettings(distortion: true)
        XCTAssertNotEqual(
            MasterRecipePreviewPlan.makeKey(sourceID: "a.ARW", settings: withLens, isRaw: true),
            initialKey
        )

        var sceneExp = base
        sceneExp.exposureMode = .scene
        XCTAssertNotEqual(
            MasterRecipePreviewPlan.makeKey(sourceID: "a.ARW", settings: sceneExp, isRaw: true),
            initialKey
        )
    }

    func testPreviewSettingsStripsHeavyStagesAndPreservesRawBaseline() {
        var cleanBase = Adjustments()
        cleanBase.exposureMode = .scene
        cleanBase.whiteBalanceMode = .custom
        cleanBase.temperature = 5200
        cleanBase.rawNoiseReduction = 2
        cleanBase.geometry = GeometrySettings(quarterTurns: 2)
        cleanBase.lensCorrection = LensCorrectionSettings(distortion: true)

        var base = cleanBase
        base.aiDenoiseEnabled = true
        base.waveletNoiseReduction = WaveletDenoiseSettings(luma: 40, chroma: 25, preset: .custom)
        base.chromaNoiseReduction = 2
        base.sharpening = 1.1
        base.toneCurve = 0.45
        base.toneCurveConfig = ToneCurveSettings(mode: .custom, points: [
            ToneCurvePoint(x: 0, y: 0),
            ToneCurvePoint(x: 0.3, y: 0.4),
            ToneCurvePoint(x: 1, y: 1)
        ])
        base.toneControls = ToneControlsSettings(blackPoint: -15, whitePoint: 20, vibrance: 18)
        base.atmosphere = AtmosphereSettings(clarity: 30, dehaze: 20, texture: 15)
        base.colorGrading = ColorGradingSettings(shadows: ColorGradingWheel(hue: 210, saturation: 20))
        base.cameraCalibration = CameraCalibrationSettings(shadowTint: 12, redHue: -10, blueSaturation: 18)
        base.selectiveColor = SelectiveColorSettings(
            method: .absolute,
            bands: SelectiveColorBands(reds: SelectiveColorBand(cyan: 12, yellow: -14))
        )
        base.filmOptics = FilmOpticsSettings(halationAmount: 55, bloomAmount: 35)
        base.opticalDiffusion = OpticalDiffusionSettings(enabled: true)
        base.filmEmulsion = FilmEmulsionSettings(enabled: true)
        base.photoEffects = PhotoEffectsSettings(vignetteAmount: -25, grainAmount: 30)
        base.pointColor = PointColorSettings(swatches: [PointColorSwatch(srcHue: 30, hueShift: 12)])
        base.bwMixer = BwMixerSettings(enabled: true, mixer: BwMixerChannelWeights(red: 25))
        base.spotHeal = SpotHealSettings(items: [SpotHealItem(id: "spot-1")])
        base.localMasks = LocalMaskStackSettings(layers: [LocalMaskLayer(id: "m1", name: "Sky")])

        let preview = MasterRecipePreviewPlan.previewSettings(from: base, recipe: .takashiYasuiZen)
        let expected = MasterRecipePreviewPlan.previewSettings(from: cleanBase, recipe: .takashiYasuiZen)
        XCTAssertEqual(
            MasterRecipePreviewPlan.makeKey(sourceID: "a.ARW", settings: base, isRaw: true),
            MasterRecipePreviewPlan.makeKey(sourceID: "a.ARW", settings: cleanBase, isRaw: true),
            "Non-baseline edits must keep the preview key identical"
        )
        XCTAssertEqual(
            preview,
            expected,
            "previewSettings must strip cameraCalibration, selectiveColor, filmOptics, and other non-baseline stages identically to a clean baseline"
        )
        XCTAssertEqual(preview.masterRecipeID, MasterRecipe.takashiYasuiZen.id)
        XCTAssertEqual(preview.strength, 1.0)
        XCTAssertEqual(preview.temperature, 5200)
        XCTAssertEqual(preview.exposureMode, .scene)
        XCTAssertEqual(preview.rawNoiseReduction, 2)
        XCTAssertEqual(preview.geometrySettings, base.geometrySettings)
        XCTAssertEqual(preview.lensSettings, base.lensSettings)
        XCTAssertFalse(preview.aiDenoiseEnabled)
        XCTAssertEqual(preview.waveletNoiseReduction, WaveletDenoiseSettings())
        XCTAssertEqual(preview.chromaNoiseReduction, 0)
        XCTAssertEqual(preview.sharpening, 0)
        XCTAssertEqual(preview.calibrationSettings, MasterRecipe.takashiYasuiZen.calibration ?? CameraCalibrationSettings())
        XCTAssertEqual(preview.selectiveColorSettings, MasterRecipe.takashiYasuiZen.selectiveColor ?? SelectiveColorSettings())
        XCTAssertEqual(preview.filmOpticsSettings, MasterRecipe.takashiYasuiZen.filmOptics ?? FilmOpticsSettings())
        XCTAssertEqual(preview.effectSettings.vignetteAmount, 0)
        XCTAssertEqual(preview.effectSettings.grainAmount, MasterRecipe.takashiYasuiZen.grain?.amount ?? 0)
        XCTAssertNil(preview.opticalDiffusion)
        XCTAssertNil(preview.filmEmulsion)
        XCTAssertNil(preview.spotHeal)
        XCTAssertNil(preview.localMasks)
    }

    func testCacheLifecycleClearsOnSwitchAndMemoryPressureAndDropsStaleCompletions() {
        var cache = MasterRecipePreviewCache<String>()
        let keyA = MasterRecipePreviewPlan.makeKey(sourceID: "a.ARW", settings: Adjustments(), isRaw: true)!
        let keyB = MasterRecipePreviewPlan.makeKey(sourceID: "b.ARW", settings: Adjustments(), isRaw: true)!

        let batchA = cache.prepare(for: keyA)!
        XCTAssertEqual(batchA.pending.count, MasterRecipe.allRecipes.count)
        for recipe in batchA.pending {
            XCTAssertTrue(cache.accept("img-\(recipe.id)", for: recipe.id, generation: batchA.generation, key: keyA))
        }
        XCTAssertEqual(cache.images.count, 14)
        XCTAssertNil(cache.prepare(for: keyA), "Warm cache needs no re-render for same baseline key")

        // Photo switch clears immediately and rejects stale completions from batchA.
        let batchB = cache.prepare(for: keyB)!
        XCTAssertTrue(cache.images.isEmpty, "Switching photo immediately clears prior thumbnails to fall back to static artwork")
        XCTAssertFalse(cache.accept("stale", for: "hamada_daylight_v2", generation: batchA.generation, key: keyA))
        XCTAssertTrue(cache.accept("fresh-b", for: "hamada_daylight_v2", generation: batchB.generation, key: keyB))
        XCTAssertEqual(cache.images["hamada_daylight_v2"], "fresh-b")

        // Memory pressure / HDR clear empties cache and invalidates in-flight batchB.
        cache.clear()
        XCTAssertTrue(cache.images.isEmpty)
        XCTAssertFalse(cache.accept("late-b", for: "takashi_yasui_zen", generation: batchB.generation, key: keyB))
    }
}
