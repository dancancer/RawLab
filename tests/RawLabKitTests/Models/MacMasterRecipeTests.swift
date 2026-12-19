import Foundation
import ImageIO
import XCTest
@testable import RawLabKit
@testable import RawLabNativeTypes

final class MacMasterRecipeTests: XCTestCase {
    private var masterRecipeV4URL: URL {
        RawLabKitTestSupport.repoRoot.appendingPathComponent("Shared/fixtures/master-recipe-v4.json")
    }

    private var masterRecipesCatalogURL: URL {
        RawLabKitTestSupport.repoRoot.appendingPathComponent("Shared/master-recipes.json")
    }

    func testRefinedRecipeApplication() throws {
        let data = try Data(contentsOf: masterRecipeV4URL)
        let recipe = try JSONDecoder().decode(MasterRecipe.self, from: data)
        var state = Adjustments()
        state.blackPoint = -20; state.whitePoint = 30; state.vibrance = -25
        state.clarity = -40; state.dehaze = 20; state.toneCurve = 0.35
        state.temperature = 8000; state.sharpening = 0.75
        state.applyMasterRecipe(recipe)
        XCTAssertTrue(state.recipeSettingsVersion == 4, "Refined recipe stores version four only on explicit application")
        XCTAssertTrue(state.blackPoint == 50 && state.whitePoint == -60 && state.vibrance == 15,
              "Refined recipe replaces all visible tone controls")
        XCTAssertTrue(state.clarity == 12 && state.dehaze == -6,
              "Refined recipe replaces visible atmosphere controls")
        XCTAssertTrue(state.gradingSettings.shadows == ColorGradingWheel(hue: 210, saturation: 8) &&
              state.gradingSettings.highlights == ColorGradingWheel(hue: 50, saturation: 12),
              "Refined recipe replaces visible grading controls")
        XCTAssertTrue(state.curveSettings.mode == .custom && state.curveSettings.points.count == 5 && state.toneCurve == 0,
              "Refined recipe selects its custom curve and clears inactive legacy S curve")
        XCTAssertTrue(state.temperature == 8000 && state.sharpening == 0.75,
              "Refinement preserves independent temperature and sharpening")
        let restored = try JSONDecoder().decode(Adjustments.self, from: JSONEncoder().encode(state))
        XCTAssertTrue(restored == state && restored.recipeSettingsVersion == 4,
              "Refined recipe settings round-trip without catalog reinjection")
        for strength in [0.0, 0.5, 1.0, 2.0] {
            state.strength = strength
            XCTAssertTrue(state.renderToneSettings.blackPoint == min(100, 50 * strength) &&
                  state.renderToneSettings.whitePoint == max(-100, -60 * strength) &&
                  state.renderToneSettings.vibrance == 15 * strength &&
                  state.renderAtmosphereSettings.clarity == 12 * strength && state.renderAtmosphereSettings.dehaze == -6 * strength,
                  "V4 \(strength): current tone and atmosphere values scale with native limits")
            XCTAssertTrue(state.renderGradingSettings.shadows.hue == 210 && state.renderGradingSettings.shadows.saturation == 8 * strength,
                  "V4 \(strength): grading amount scales but hue stays fixed")
            let curve = state.renderCurveSettings
            XCTAssertTrue(curve.isValid && (strength != 0 || curve.isIdentity), "V4 \(strength): effective curve remains valid")
            XCTAssertTrue(state.blackPoint == 50 && state.curveSettings.points.count == 5,
                  "V4 \(strength): rendering does not rewrite visible controls")
        }
        state.blackPoint = 13.5; state.gradingSettings.shadows.saturation = 17.5
        let edited = try JSONDecoder().decode(Adjustments.self, from: JSONEncoder().encode(state))
        XCTAssertTrue(edited.blackPoint == 13.5 && edited.renderToneSettings.blackPoint == 27 &&
              edited.renderGradingSettings.shadows.saturation == 35,
              "Saved manual refinements are rendered without reinjecting catalog defaults")
        for version in [2, 3] {
            var legacy = state
            legacy.setTransferRecipe(recipe.id, settingsVersion: version)
            legacy.strength = 0
            XCTAssertTrue(legacy.renderToneSettings == legacy.toneSettings && legacy.renderCurveSettings == legacy.curveSettings &&
                  legacy.renderGradingSettings == legacy.gradingSettings && legacy.renderAtmosphereSettings == legacy.atmosphereSettings,
                  "Version \(version) preserves independent refinements even at zero recipe strength")
        }
        state.curveSettings = ToneCurveSettings()
        state.toneCurve = 0.30; state.strength = 0.5
        var request = sony2fuji_request()
        state.apply(to: &request)
        XCTAssertTrue(abs(request.tone_curve - 0.15) < 1e-6, "V4 manually selected legacy curve participates in strength")
    }

    func testDirectRecipeRemoval() throws {
        let recipe = try JSONDecoder().decode(MasterRecipe.self, from: Data(contentsOf: masterRecipeV4URL))
        for strength in [0.0, 0.5, 2.0] {
            var source = Adjustments(); source.applyMasterRecipe(recipe)
            source.resolveWhiteBalance(WhiteBalance(temperature: 5300, tint: 8)); source.strength = strength
            var before = sony2fuji_request(); source.apply(to: &before)
            let tone = source.renderToneSettings, curve = source.renderCurveSettings
            let grading = source.renderGradingSettings, atmosphere = source.renderAtmosphereSettings
            var removed = source; removed.clearMasterRecipe()
            var after = sony2fuji_request(); removed.apply(to: &after)
            XCTAssertTrue(removed.masterRecipeID == nil && removed.toneSettings == tone && removed.curveSettings == curve &&
                  removed.gradingSettings == grading && removed.atmosphereSettings == atmosphere &&
                  removed.renderHSLSettings == source.renderHSLSettings && before.exposure_ev == after.exposure_ev &&
                  before.contrast == after.contrast && before.tint == after.tint && before.wb_mode == after.wb_mode,
                  "Direct recipe removal preserves effective controls at \(strength)")
        }
        var extreme = Adjustments(); extreme.applyMasterRecipe(recipe)
        extreme.resolveWhiteBalance(WhiteBalance(temperature: 5300, tint: 8)); extreme.exposure = 4; extreme.strength = 2
        let unchanged = extreme
        XCTAssertTrue(!extreme.clearMasterRecipe() && extreme == unchanged,
              "Unrepresentable direct removal keeps the original edit unchanged")
    }

    func testDefinitionCatalogResourcesAndAllRecipesScaling() throws {
        // 1. Definition and parameter verification
        let recipe = MasterRecipe.hamadaDaylightV2
        XCTAssertTrue(recipe.id == "hamada_daylight_v2", "Recipe has expected ID")
        XCTAssertTrue(recipe.name == "滨田英明", "Recipe name is 滨田英明")
        XCTAssertTrue(recipe.version == 5, "Recipe catalog is version 5 white-box parametric")
        XCTAssertTrue(recipe.exposureDelta == 0.18, "Sony exposure delta is +0.18 EV")
        XCTAssertTrue(recipe.shadowsDelta == 26.0, "Sony shadows delta is +26.0")
        XCTAssertTrue(recipe.highlightsDelta == -38.0, "Sony highlights delta is -38.0")
        XCTAssertTrue(recipe.contrastDelta == -8.0, "Refined v5 recipe contrast offset is -8.0")
        XCTAssertTrue(recipe.saturationDelta == -8.0, "Sony saturation delta is -8.0")
        XCTAssertTrue(recipe.tintDelta == 4.0, "Sony tint delta is +4.0")
        XCTAssertTrue(recipe.lutURL() == nil, "v5 white-box recipe does not require a CUBE LUT")
        XCTAssertTrue(recipe.legacyLutURL() != nil && recipe.lutURL(forSettingsVersion: 4) != nil,
                      "Legacy v2/v3/v4 CUBE URL resolves for backward compatibility")
        XCTAssertTrue(recipe.isLookAvailable(forSettingsVersion: 5) && recipe.isLookAvailable(forSettingsVersion: 4),
                      "Recipe look is available for both v5 white-box and legacy v4")

        let expectedIDs = ["hamada_daylight_v2", "takashi_yasui_zen", "takahiro_sakai_blue", "withluke_epic",
                           "daniel_casson_autumn", "billy_dinh_cinema", "rkrkrk_cyberpunk", "samalive_vintage",
                           "iwona_fairy_tale", "cinestill_800t", "wilson_lee_golden", "luizclas_portrait",
                           "ivan_ivanchenko_twilight", "jungraphy_neon"]
        XCTAssertTrue(MasterRecipe.allRecipes.map(\.id) == expectedIDs, "All fourteen recipe IDs are registered in stable order")
        if let data = try? Data(contentsOf: masterRecipesCatalogURL),
           let shared = try? JSONDecoder().decode([MasterRecipe].self, from: data) {
            XCTAssertTrue(shared == MasterRecipe.allRecipes, "All platforms share the exact fourteen recipe definitions")
        } else {
            XCTFail("Shared master recipe catalog exists and decodes")
        }
        for entry in MasterRecipe.allRecipes {
            XCTAssertTrue(entry.version == 5, "\(entry.id): settingsVersion is 5")
            XCTAssertTrue(entry.lutURL() == nil && entry.isLookAvailable(forSettingsVersion: 5),
                          "\(entry.id): v5 parametric look requires no LUT and is available")
            XCTAssertTrue(entry.legacyLutURL() != nil && entry.lutURL(forSettingsVersion: 4) != nil,
                          "\(entry.id): legacy CUBE LUT remains bundled for v2/v3/v4 records")
            if let artwork = entry.artworkURL(),
               let source = CGImageSourceCreateWithURL(artwork as CFURL, nil),
               let image = CGImageSourceCreateImageAtIndex(source, 0, nil) {
                XCTAssertTrue(image.width == 256 && image.height == 256, "\(entry.id): dedicated 256px artwork decodes")
            } else {
                XCTFail("\(entry.id): dedicated artwork resolves and decodes")
            }
            var applied = Adjustments()
            applied.exposure = 2; applied.shadows = -0.6; applied.highlights = 0.8
            applied.contrast = 1.75; applied.saturation = 1.5; applied.tint = 100
            applied.temperature = 8000; applied.sharpening = 0.75
            applied.setHSL(.saturation, channel: 5, value: -35)
            let originalHSL = applied.hslSettings
            applied.applyMasterRecipe(entry)
            XCTAssertTrue(applied.exposure == entry.exposureDelta && applied.shadows == entry.shadowsDelta / 100 &&
                  applied.highlights == -entry.highlightsDelta / 100 && applied.contrast == 1 + entry.contrastDelta / 100 &&
                  applied.saturation == 1 + entry.saturationDelta / 100 && applied.tint == entry.tintDelta,
                  "\(entry.id): preset overwrites all six corresponding controls")
            XCTAssertTrue(applied.temperature == 8000 && applied.sharpening == 0.75,
                  "\(entry.id): unrelated controls are preserved")
            XCTAssertTrue(applied.hslSettings != originalHSL,
                  "\(entry.id): preset replaces corresponding HSL controls")
            XCTAssertTrue(entry.hsl.isValid && applied.hslSettings == entry.hsl,
                  "\(entry.id): all three HSL axes use the visible preset values")
            applied.setHSL(.hue, channel: 7, value: 37)
            applied.setHSL(.saturation, channel: 5, value: -61)
            applied.setHSL(.lightness, channel: 3, value: 19)
            let editedHSL = applied.hslSettings
            for strength in [0.0, 0.5, 1.0, 2.0] {
                applied.strength = strength
                var scaled = sony2fuji_request()
                applied.apply(to: &scaled)
                XCTAssertTrue(abs(Double(scaled.exposure_ev) - entry.exposureDelta * strength) < 1e-5 &&
                      abs(Double(scaled.shadows) - entry.shadowsDelta * strength / 100) < 1e-5 &&
                      abs(Double(scaled.highlights) + entry.highlightsDelta * strength / 100) < 1e-5 &&
                      abs(Double(scaled.contrast) - (1 + entry.contrastDelta * strength / 100)) < 1e-5 &&
                      abs(Double(scaled.saturation) - (1 + entry.saturationDelta * strength / 100)) < 1e-5 &&
                      abs(Double(scaled.tint) - entry.tintDelta * strength) < 1e-5,
                      "\(entry.id): \(Int(strength * 100))% scales all six parameters")
                let renderedHSL = applied.renderHSLSettings
                for axis in HSLAxis.allCases {
                    for channel in 0..<8 {
                        let expected = min(100, max(-100, editedHSL.value(axis, channel: channel) * strength))
                        XCTAssertTrue(renderedHSL.value(axis, channel: channel) == expected,
                              "\(entry.id): \(Int(strength * 100))% scales \(axis.rawValue) channel \(channel) without rounding")
                    }
                }
                XCTAssertTrue(applied.hslSettings == editedHSL, "\(entry.id): rendering does not rewrite visible HSL")
            }
            applied.exposure = 0.63
            let restored = try JSONDecoder().decode(Adjustments.self, from: JSONEncoder().encode(applied))
            XCTAssertTrue(restored == applied && restored.masterRecipe?.id == entry.id,
                  "\(entry.id): persisted manual adjustments survive restoration")
        }

        XCTAssertTrue(MasterRecipe.recipe(for: "hamada_daylight_v2")?.name == "滨田英明", "Recipe lookup by ID succeeds")
        XCTAssertTrue(MasterRecipe.recipe(for: nil) == nil, "Lookup nil returns nil")
        XCTAssertTrue(MasterRecipe.recipe(for: "") == nil, "Lookup empty returns nil")
    }

    func testLegacyV1AndV2RecipeMigration() throws {
        let recipe = MasterRecipe.hamadaDaylightV2
        var legacyBase = Adjustments()
        legacyBase.masterRecipeID = recipe.id
        legacyBase.exposure = 0.25; legacyBase.shadows = 0.1; legacyBase.highlights = -0.05
        legacyBase.contrast = 1.1; legacyBase.saturation = 1.03
        legacyBase.setHSL(.hue, channel: 0, value: 25)
        legacyBase.resolveWhiteBalance(WhiteBalance(temperature: 6500, tint: 10))
        let legacyEncoder = JSONEncoder()
        legacyEncoder.userInfo[Adjustments.legacyV1EncodingKey] = true
        var legacyPayload = try JSONSerialization.jsonObject(with: legacyEncoder.encode(legacyBase)) as! [String: Any]
        legacyPayload.removeValue(forKey: "masterRecipeSettingsVersion")
        legacyPayload["tint"] = 10
        let migrated = try JSONDecoder().decode(Adjustments.self, from: JSONSerialization.data(withJSONObject: legacyPayload))
        XCTAssertTrue(abs(migrated.exposure - 0.65) < 1e-6 && abs(migrated.shadows - 0.3) < 1e-6 &&
              abs(migrated.highlights - 0.1) < 1e-6 && abs(migrated.contrast - 0.95) < 1e-6 &&
              abs(migrated.saturation - 0.95) < 1e-6 && migrated.tint == 5,
              "Legacy additive recipe records fold all six preset controls without double-counting camera tint")
        XCTAssertTrue(migrated.masterRecipeID == recipe.id && migrated.strength == 1,
              "Legacy migration preserves recipe selection and strength")
        XCTAssertTrue(migrated.hslSettings == legacyBase.hslSettings,
              "Legacy recipe migration preserves independently saved HSL")
        let migratedAgain = try JSONDecoder().decode(Adjustments.self, from: JSONEncoder().encode(migrated))
        XCTAssertTrue(migratedAgain == migrated, "Migrated recipe records are not migrated a second time")
        legacyPayload["whiteBalanceMode"] = WhiteBalanceMode.custom.rawValue
        legacyPayload["temperature"] = 8000
        legacyPayload["tint"] = 50
        let customLegacy = try JSONDecoder().decode(Adjustments.self, from: JSONSerialization.data(withJSONObject: legacyPayload))
        var customRequest = sony2fuji_request()
        customLegacy.apply(to: &customRequest)
        XCTAssertTrue(customRequest.temperature == 8000 && customRequest.tint == 55 && customLegacy.tint == 45,
              "Legacy custom WB is converted from absolute tint to a camera-relative recipe offset")

        var oldHSL = Adjustments()
        oldHSL.applyMasterRecipe(recipe)
        oldHSL.setHSL(.saturation, channel: 5, value: -80)
        oldHSL.strength = 0.5
        var versionTwo = try JSONSerialization.jsonObject(with: JSONEncoder().encode(oldHSL)) as! [String: Any]
        versionTwo["masterRecipeSettingsVersion"] = 2
        let legacyHSL = try JSONDecoder().decode(Adjustments.self, from: JSONSerialization.data(withJSONObject: versionTwo))
        XCTAssertTrue(legacyHSL.hslSettings == oldHSL.hslSettings && legacyHSL.renderHSLSettings == oldHSL.hslSettings,
              "Version two records retain their independent HSL pixels and visible values")
        let legacyHSLAgain = try JSONDecoder().decode(Adjustments.self, from: JSONEncoder().encode(legacyHSL))
        XCTAssertTrue(legacyHSLAgain == legacyHSL, "Version two HSL compatibility survives save and reload")
        var legacyZero = legacyHSL
        legacyZero.strength = 0
        XCTAssertTrue(legacyZero.renderHSLSettings == oldHSL.hslSettings,
              "Old zero-strength records retain formerly independent HSL")
        legacyZero.applyMasterRecipe(recipe)
        XCTAssertTrue(legacyZero.hslSettings == recipe.hsl && legacyZero.strength == 1,
              "Explicit reapplication adopts the new HSL preset semantics")
        legacyZero.setHSL(.lightness, channel: 3, value: 80)
        legacyZero.strength = 2
        XCTAssertTrue(legacyZero.renderHSLSettings.value(.lightness, channel: 3) == 100,
              "Two hundred percent clamps HSL at the native range")
        legacyZero.resolveWhiteBalance(WhiteBalance(temperature: 6500, tint: 0))
        legacyZero.clearMasterRecipe()
        XCTAssertTrue(legacyZero.renderHSLSettings == legacyZero.hslSettings,
              "Clearing the recipe leaves visible HSL unscaled")
    }

    func testAdjustmentsStrengthScalingAndWhiteBalanceClamping() {
        let recipe = MasterRecipe.hamadaDaylightV2
        // 2. Adjustments and strength scaling verification
        var settings = Adjustments()
        XCTAssertTrue(settings.masterRecipeID == nil, "Default adjustments have no master recipe")
        XCTAssertTrue(settings.masterRecipe == nil, "Default adjustments masterRecipe property is nil")
        XCTAssertTrue(settings.isDefault(.film), "Default adjustments report film group default")

        // Set master recipe
        settings.applyMasterRecipe(recipe)
        XCTAssertTrue(settings.masterRecipe?.id == recipe.id, "Master recipe resolved on adjustments")
        XCTAssertTrue(!settings.isDefault(.film), "Active master recipe marks film group non-default")

        var request = sony2fuji_request()

        // Test at default strength 1.0 (100%)
        settings.strength = 1.0
        settings.apply(to: &request)
        XCTAssertTrue(abs(request.exposure_ev - 0.18) < 1e-4, "Strength 1.0 applies +0.18 EV exposure")
        XCTAssertTrue(abs(request.shadows - 0.26) < 1e-4, "Strength 1.0 applies +0.26 shadows (+26)")
        XCTAssertTrue(abs(request.highlights - 0.38) < 1e-4, "Strength 1.0 applies +0.38 core highlights (-38 UI)")
        XCTAssertTrue(abs(request.contrast - 0.92) < 1e-4, "Strength 1.0 applies the v5 contrast")
        XCTAssertTrue(abs(request.saturation - 0.92) < 1e-4, "Strength 1.0 applies 0.92 saturation (-8)")
        XCTAssertTrue(abs(request.tint - 4.0) < 1e-4, "Strength 1.0 applies +4.0 tint")

        // Test at strength 0.5 (50%)
        settings.strength = 0.5
        settings.apply(to: &request)
        XCTAssertTrue(abs(request.exposure_ev - 0.09) < 1e-4, "Strength 0.5 scales exposure to +0.09 EV")
        XCTAssertTrue(abs(request.shadows - 0.13) < 1e-4, "Strength 0.5 scales shadows to +0.13")
        XCTAssertTrue(abs(request.highlights - 0.19) < 1e-4, "Strength 0.5 scales highlights to +0.19")
        XCTAssertTrue(abs(request.contrast - 0.96) < 1e-4, "Strength 0.5 scales the v5 contrast")
        XCTAssertTrue(abs(request.saturation - 0.92 - 0.04) < 1e-4, "Strength 0.5 scales saturation to 0.96")
        XCTAssertTrue(abs(request.tint - 2.0) < 1e-4, "Strength 0.5 scales tint to +2.0")

        // Test at strength 0.0 (0%) - neutral reversion
        settings.strength = 0.0
        settings.apply(to: &request)
        XCTAssertTrue(abs(request.exposure_ev - 0.0) < 1e-4, "Strength 0.0 reverts exposure to 0")
        XCTAssertTrue(abs(request.shadows - 0.0) < 1e-4, "Strength 0.0 reverts shadows to 0")
        XCTAssertTrue(abs(request.highlights - 0.0) < 1e-4, "Strength 0.0 reverts highlights to 0")
        XCTAssertTrue(abs(request.contrast - 1.0) < 1e-4, "Strength 0.0 reverts contrast to 1.0")
        XCTAssertTrue(abs(request.saturation - 1.0) < 1e-4, "Strength 0.0 reverts saturation to 1.0")
        XCTAssertTrue(abs(request.tint - 0.0) < 1e-4, "Strength 0.0 reverts tint to 0")

        // Test at strength 1.5 (150%) - boost
        settings.strength = 1.5
        settings.apply(to: &request)
        XCTAssertTrue(abs(request.exposure_ev - 0.27) < 1e-4, "Strength 1.5 scales exposure to +0.27 EV")
        XCTAssertTrue(abs(request.shadows - 0.39) < 1e-4, "Strength 1.5 scales shadows to +0.39")
        XCTAssertTrue(abs(request.highlights - 0.57) < 1e-4, "Strength 1.5 scales highlights to +0.57")

        // Test user manual adjustments on top of recipe
        settings.strength = 1.0
        settings.exposure = 0.25
        settings.shadows = 0.10
        settings.apply(to: &request)
        XCTAssertTrue(abs(request.exposure_ev - 0.25) < 1e-4, "Manual exposure replaces the preset exposure without a hidden delta")
        XCTAssertTrue(abs(request.shadows - 0.10) < 1e-4, "Manual shadows replace the preset shadows without a hidden delta")
        settings.strength = 2
        settings.apply(to: &request)
        XCTAssertTrue(abs(request.exposure_ev - 0.50) < 1e-4 && abs(request.shadows - 0.20) < 1e-4,
              "Strength scales the current preset adjustment values as a whole")

        settings.resolveWhiteBalance(WhiteBalance(temperature: 6500, tint: 0))
        settings.set(.tint, to: 150)
        for strength in [1.0, 2.0] {
            settings.strength = strength
            settings.apply(to: &request)
            XCTAssertTrue(request.tint == 150, "Recipe keeps maximum user tint within the RAW request range at strength \(strength)")
        }
        settings.resolveWhiteBalance(WhiteBalance(temperature: 6500, tint: 149))
        settings.apply(to: &request)
        XCTAssertTrue(request.tint == 150, "Recipe keeps as-shot tint within the RAW request range")
        settings.resolveWhiteBalance(WhiteBalance(temperature: 3200, tint: 10))
        settings.strength = 0
        settings.apply(to: &request)
        XCTAssertTrue(request.wb_mode == SONY2FUJI_WB_CAMERA && request.temperature == 6500 && request.tint == 0,
              "Zero-strength recipe preserves camera WB without a second relative RGB adjustment")
        settings.masterRecipeID = nil
        settings.apply(to: &request)
        XCTAssertTrue(request.wb_mode == SONY2FUJI_WB_CAMERA && request.temperature == 6500 && request.tint == 0,
              "No recipe preserves camera WB without a second relative RGB adjustment")
    }

    func testResetPersistenceAndMutualExclusivity() throws {
        let recipe = MasterRecipe.hamadaDaylightV2
        var settings = Adjustments()
        settings.masterRecipeID = recipe.id

        // 3. Reset behavior
        settings.reset(.film)
        XCTAssertTrue(settings.masterRecipeID == nil, "Film group reset clears masterRecipeID")
        XCTAssertTrue(settings.strength == 1.0, "Film group reset restores 100% strength")

        settings.masterRecipeID = recipe.id
        settings.resetAll()
        XCTAssertTrue(settings.masterRecipeID == nil, "Reset all clears masterRecipeID")

        // 4. Persistence & Serialization
        let state = MacPhotoEditState(settings: settings, filmID: "some_film", masterRecipeID: recipe.id)
        let data = try JSONEncoder().encode(state)
        let restored = try JSONDecoder().decode(MacPhotoEditState.self, from: data)
        XCTAssertTrue(restored.masterRecipeID == recipe.id, "PhotoEditState encodes and decodes masterRecipeID")
        XCTAssertTrue(restored.filmID == "some_film", "PhotoEditState preserves filmID")

        // Backwards compatibility with legacy JSON lacking masterRecipeID
        let legacyJSON = """
        {
            "settings": {
                "exposure": 0.5,
                "exposureMode": "标准显影",
                "temperature": 6500.0,
                "tint": 0.0,
                "whiteBalanceMode": "拍摄时设置",
                "strength": 1.0,
                "contrast": 0.0,
                "highlights": 0.0,
                "shadows": 0.0,
                "toneCurve": 0.0,
                "saturation": 0.0,
                "sharpening": 0.0,
                "rawNoiseReduction": 0.0,
                "supportsRawNoiseReduction": false
            },
            "filmID": "provia"
        }
        """.data(using: .utf8)!
        let legacyRestored = try JSONDecoder().decode(MacPhotoEditState.self, from: legacyJSON)
        XCTAssertTrue(legacyRestored.masterRecipeID == nil, "Legacy JSON decodes with masterRecipeID == nil")
        XCTAssertTrue(legacyRestored.filmID == "provia", "Legacy JSON preserves filmID")

        // 5. Mutual exclusivity simulation
        var simSelectedFilmID = "PROVIA"
        var simMasterRecipeID: String? = nil

        func selectRecipe(_ r: MasterRecipe?) {
            simMasterRecipeID = r?.id
            if r != nil { simSelectedFilmID = "" }
        }
        func selectFilm(_ f: String) {
            simSelectedFilmID = f
            if !f.isEmpty { simMasterRecipeID = nil }
        }

        selectRecipe(recipe)
        XCTAssertTrue(simMasterRecipeID == recipe.id && simSelectedFilmID.isEmpty,
              "Selecting master recipe clears film ID to empty (neutral)")

        selectFilm("CLASSIC_CHROME")
        XCTAssertTrue(simSelectedFilmID == "CLASSIC_CHROME" && simMasterRecipeID == nil,
              "Selecting film simulation clears master recipe ID")

        selectRecipe(nil)
        XCTAssertTrue(simMasterRecipeID == nil, "Deselecting master recipe leaves it nil")
    }

    func testV5WhiteBoxRecipeScalingDetachmentAndVignettePreservation() throws {
        let v5URL = RawLabKitTestSupport.repoRoot.appendingPathComponent("Shared/fixtures/master-recipe-v5.json")
        let v5Recipe = try JSONDecoder().decode(MasterRecipe.self, from: Data(contentsOf: v5URL))
        XCTAssertTrue(v5Recipe.isValid && v5Recipe.version == 5 && v5Recipe.lutFileName == nil)
        XCTAssertTrue(v5Recipe.legacyLutFileName != nil)
        var hybridV5Obj = try XCTUnwrap(try JSONSerialization.jsonObject(with: Data(contentsOf: v5URL)) as? [String: Any])
        hybridV5Obj["lutFileName"] = "takashi_yasui_zen.cube"
        let hybridV5 = try JSONDecoder().decode(MasterRecipe.self, from: try JSONSerialization.data(withJSONObject: hybridV5Obj))
        XCTAssertFalse(hybridV5.isValid, "Version 5 master recipes must remain pure white-box (lutFileName == nil)")

        var state = Adjustments()
        state.temperature = 7800
        state.sharpening = 0.65
        state.setEffect(.vignetteAmount, to: -45)
        state.setEffect(.vignetteFeather, to: 72)
        state.applyMasterRecipe(v5Recipe)

        XCTAssertEqual(state.recipeSettingsVersion, 5)
        XCTAssertTrue(state.hasLook && !state.requiresLUTFile)
        XCTAssertEqual(state.temperature, 7800)
        XCTAssertEqual(state.sharpening, 0.65)
        XCTAssertEqual(state.effectSettings.vignetteAmount, -45, "v5 apply preserves user vignette amount")
        XCTAssertEqual(state.effectSettings.vignetteFeather, 72, "v5 apply preserves user vignette feather")
        XCTAssertEqual(state.texture, v5Recipe.atmosphere?.texture ?? 0)
        XCTAssertEqual(state.calibrationSettings, v5Recipe.calibration ?? CameraCalibrationSettings())
        XCTAssertEqual(state.selectiveColorSettings, v5Recipe.selectiveColor ?? SelectiveColorSettings())
        XCTAssertEqual(state.filmOpticsSettings, v5Recipe.filmOptics ?? FilmOpticsSettings())
        XCTAssertEqual(state.effectSettings.grainAmount, v5Recipe.grain?.amount ?? 0)

        let roundTripped = try JSONDecoder().decode(Adjustments.self, from: JSONEncoder().encode(state))
        XCTAssertEqual(roundTripped, state)
        XCTAssertEqual(roundTripped.recipeSettingsVersion, 5)

        for strength in [0.0, 0.5, 1.0, 1.5, 2.0] {
            state.strength = strength
            XCTAssertEqual(state.renderAtmosphereSettings.texture,
                           min(100, max(-100, (v5Recipe.atmosphere?.texture ?? 0) * strength)))
            XCTAssertEqual(state.renderCalibrationSettings,
                           (v5Recipe.calibration ?? CameraCalibrationSettings()).scaled(by: strength))
            XCTAssertEqual(state.renderSelectiveColorSettings,
                           (v5Recipe.selectiveColor ?? SelectiveColorSettings()).scaled(by: strength))
            XCTAssertEqual(state.renderSelectiveColorSettings.method,
                           v5Recipe.selectiveColor?.method ?? .relative)
            XCTAssertEqual(state.renderFilmOpticsSettings,
                           (v5Recipe.filmOptics ?? FilmOpticsSettings()).scaled(by: strength))
            XCTAssertEqual(state.renderEffectSettings.grainAmount,
                           min(100, max(0, (v5Recipe.grain?.amount ?? 0) * strength)))
            XCTAssertEqual(state.renderEffectSettings.grainSize, state.effectSettings.grainSize)
            XCTAssertEqual(state.renderEffectSettings.grainRoughness, state.effectSettings.grainRoughness)
            XCTAssertEqual(state.renderEffectSettings.vignetteAmount, -45, "v5 scaling never scales vignette")
            XCTAssertEqual(state.renderEffectSettings.vignetteFeather, 72)
        }

        // Switching from a halation/grain recipe to one without halation resets halation cleanly
        var switched = Adjustments()
        switched.setEffect(.vignetteAmount, to: -30)
        switched.applyMasterRecipe(.cinestill800t)
        XCTAssertGreaterThan(switched.filmOpticsSettings.halationAmount, 0)
        XCTAssertGreaterThan(switched.effectSettings.grainAmount, 0)
        switched.applyMasterRecipe(.withlukeEpic)
        XCTAssertEqual(switched.filmOpticsSettings.halationAmount, 0, "switching v5 recipe resets prior halation")
        XCTAssertEqual(switched.effectSettings.vignetteAmount, -30, "switching v5 recipe keeps user vignette")

        // Lossless direct recipe removal preserves scaled v5 controls and vignette
        for strength in [0.0, 0.5, 1.5] {
            var source = Adjustments()
            source.setEffect(.vignetteAmount, to: -25)
            source.applyMasterRecipe(v5Recipe)
            source.resolveWhiteBalance(WhiteBalance(temperature: 5400, tint: 6))
            source.strength = strength
            let expectedAtmo = source.renderAtmosphereSettings
            let expectedCal = source.renderCalibrationSettings
            let expectedSel = source.renderSelectiveColorSettings
            let expectedOptics = source.renderFilmOpticsSettings
            let expectedEffects = source.renderEffectSettings
            var removed = source
            XCTAssertTrue(removed.clearMasterRecipe(), "v5 direct removal succeeds at \(strength)")
            XCTAssertNil(removed.masterRecipeID)
            XCTAssertEqual(removed.atmosphereSettings, expectedAtmo)
            XCTAssertEqual(removed.calibrationSettings, expectedCal)
            XCTAssertEqual(removed.selectiveColorSettings, expectedSel)
            XCTAssertEqual(removed.filmOpticsSettings, expectedOptics)
            XCTAssertEqual(removed.effectSettings, expectedEffects)
            XCTAssertEqual(removed.effectSettings.vignetteAmount, -25)
        }

        // Legacy v4 records must NOT scale texture, calibration, selectiveColor, filmOptics, or grain
        let v4Recipe = try JSONDecoder().decode(MasterRecipe.self, from: Data(contentsOf: masterRecipeV4URL))
        var legacyV4 = Adjustments()
        legacyV4.applyMasterRecipe(v4Recipe)
        legacyV4.texture = 22
        legacyV4.cameraCalibration = CameraCalibrationSettings(redHue: 14)
        legacyV4.selectiveColor = SelectiveColorSettings(bands: SelectiveColorBands(reds: SelectiveColorBand(cyan: -18)))
        legacyV4.filmOptics = FilmOpticsSettings(halationAmount: 30, bloomAmount: 20)
        legacyV4.setEffect(.grainAmount, to: 25)
        legacyV4.strength = 0
        XCTAssertEqual(legacyV4.renderAtmosphereSettings.texture, 22, "v4 preserves independent texture at 0%")
        XCTAssertEqual(legacyV4.renderCalibrationSettings.redHue, 14, "v4 preserves independent calibration at 0%")
        XCTAssertEqual(legacyV4.renderSelectiveColorSettings.bands.reds.cyan, -18, "v4 preserves independent selective color at 0%")
        XCTAssertEqual(legacyV4.renderFilmOpticsSettings.halationAmount, 30, "v4 preserves independent film optics at 0%")
        XCTAssertEqual(legacyV4.renderEffectSettings.grainAmount, 25, "v4 preserves independent grain at 0%")
    }
}
