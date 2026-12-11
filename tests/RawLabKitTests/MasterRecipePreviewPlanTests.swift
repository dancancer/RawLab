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
        var base = Adjustments()
        base.exposureMode = .scene
        base.whiteBalanceMode = .custom
        base.temperature = 5200
        base.rawNoiseReduction = 2
        base.aiDenoiseEnabled = true
        base.waveletNoiseReduction = WaveletDenoiseSettings(luma: 40, chroma: 25, preset: .custom)
        base.chromaNoiseReduction = 2
        base.sharpening = 1.1
        base.geometry = GeometrySettings(quarterTurns: 2)
        base.lensCorrection = LensCorrectionSettings(distortion: true)
        base.spotHeal = SpotHealSettings(items: [SpotHealItem(id: "spot-1")])

        let preview = MasterRecipePreviewPlan.previewSettings(from: base, recipe: .takashiYasuiZen)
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
