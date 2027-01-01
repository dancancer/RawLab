import RawLabKit
import Foundation

@main
struct EditorPresentationTests {
    static func check(_ condition: Bool, _ message: String) {
        guard condition else { fatalError(message) }
        print("PASS: \(message)")
    }

    static func checkBadgeMatchesParameterRow() {
        for language in ["de", "en"] {
            UserDefaults.standard.register(defaults: [L10n.preferenceKey: language])
            for kind in AdjustmentKind.badgeKinds {
                for value in [kind.value(from: .default), kind.range.lowerBound, kind.range.upperBound, kind.step * 7] {
                    check(kind.badge(for: value) == kind.formatted(value),
                          "\(language) \(kind.rawValue) badge \(kind.badge(for: value) ?? "nil") matches the parameter row \(kind.formatted(value))")
                }
            }
        }
        let signedDefaults = AdjustmentKind.allCases.filter { $0.formatted($0.value(from: .default)).hasPrefix("-") }
        check(signedDefaults.isEmpty, "every default value is shown without a sign: \(signedDefaults)")
        check(AdjustmentKind.highlights.formatted(-0.0) == "0", "negative zero is shown as 0")
        UserDefaults.standard.register(defaults: [L10n.preferenceKey: "de"])
        let caption = AdjustmentKind.asShotCaption(temperature: 4928, tint: 13)
        check(caption.contains(AdjustmentKind.temperature.formatted(4928)) && caption.contains("+13"),
              "as-shot caption \(caption) uses the temperature value format \(AdjustmentKind.temperature.formatted(4928))")
        var asShot = RawSettings.default
        asShot.whiteBalanceMode = .camera
        check(AdjustmentKind.asShotNote(for: asShot, cameraTemperature: 4928, cameraTint: 13) == nil,
              "camera white balance does not repeat the as-shot values the controls already show")
        var custom = asShot
        custom.whiteBalanceMode = .custom
        check(AdjustmentKind.asShotNote(for: custom, cameraTemperature: 4928, cameraTint: 13) == caption,
              "custom white balance keeps the as-shot values as a reference")
        var recipe = asShot
        recipe.masterRecipeID = MasterRecipe.allRecipes[0].id
        check(AdjustmentKind.asShotNote(for: recipe, cameraTemperature: 4928, cameraTint: 13) == caption,
              "a recipe tint offset keeps the as-shot tint as a reference")
        UserDefaults.standard.register(defaults: [L10n.preferenceKey: "system"])
        check(AdjustmentKind.hsl.badge(for: 10) == nil && AdjustmentKind.temperature.badge(for: 5000) == nil,
              "multi-parameter tools keep their glyph instead of a badge")
    }

    static func main() throws {
        var settings = RawSettings.default
        checkBadgeMatchesParameterRow()
        check(AdjustmentKind.contrast.range == -100...100 && AdjustmentKind.sharpening.range == 0...200,
              "iOS contrast and sharpening expose the full Mac ranges")
        AdjustmentKind.highlights.setValue(25, in: &settings)
        check(settings.highlights == -0.25 && AdjustmentKind.highlights.value(from: settings) == 25,
              "positive iOS highlights brighten with unchanged native storage")
        settings = .default
        check(MasterRecipe.allRecipes.count == 14 && MasterRecipe.selectableRecipes.count == 13 &&
              MasterRecipe.recipe(for: "cinestill_800t")?.isRetired == true,
              "All 14 shared master recipes load with 13 selectable and cinestill_800t retired")
        for recipe in MasterRecipe.selectableRecipes {
            var preset = RawSettings.default
            preset.exposure = 0.4; preset.highlights = -0.2; preset.shadows = 0.15
            preset.temperature = 8000; preset.tint = 6; preset.sharpening = 0.75
            preset.hslSettings.set(.hue, channel: 7, value: 90)
            preset.applyMasterRecipe(recipe)
            check(preset.hslSettings == recipe.hsl &&
                  preset.contrast == 1 + recipe.contrastDelta / 100 &&
                  preset.recipeOverlay == recipe.overlay &&
                  preset.exposure == 0.4 && preset.highlights == -0.2 && preset.shadows == 0.15 &&
                  preset.temperature == 8000 && preset.tint == 6 && preset.sharpening == 0.75,
                  "\(recipe.id): v6 preset writes recipeOverlay and style while preserving base values and sharpening")
            preset.hslSettings.set(.hue, channel: 7, value: 37)
            preset.hslSettings.set(.saturation, channel: 5, value: -80)
            for strength in [0.0, 0.5, 1.0, 2.0] {
                preset.lutStrength = strength
                let effective = preset.renderedRecipe(cameraTemperature: 5000, cameraTint: 8)
                check(effective.exposure == preset.exposure && effective.highlights == preset.highlights &&
                      effective.hslSettings.hue[7] == 37 * strength && effective.hslSettings.saturation[5] == max(-100, -80 * strength),
                      "v6 recipe scales style controls and fractional HSL while leaving base values untouched")
                let restored = try! JSONDecoder().decode(RawSettings.self, from: JSONEncoder().encode(preset))
                check(restored == preset && restored.renderedRecipe(cameraTemperature: 5000, cameraTint: 8) == effective,
                      "v6 recipe overlay and manual HSL edits survive restoration")
            }
        }
        check(AdjustmentKind.exposure.step == 0.05 && AdjustmentKind.temperature.step == 10 &&
              AdjustmentKind.shadows.step == 1 && AdjustmentKind.saturation.step == 1, "iOS steps match Mac")
        check(AdjustmentKind.allCases.contains(.temperature) && AdjustmentKind.allCases.contains(.tint) &&
              AdjustmentKind.temperature.title == L10n.text("白平衡"),
              "White balance keeps both lower-level parameters in the complete adjustment list")
        check(AdjustmentKind.toolCases.contains(.temperature) && !AdjustmentKind.toolCases.contains(.tint),
              "The editor tool list presents white balance once through temperature")
        var tintOnlyWhiteBalance = RawSettings.default
        tintOnlyWhiteBalance.tint = 24
        check(AdjustmentKind.temperature.progress(in: tintOnlyWhiteBalance) > 0,
              "White balance progress reflects a tint-only edit")
        let restoredTint = try! JSONDecoder().decode(RawSettings.self,
                                                       from: JSONEncoder().encode(tintOnlyWhiteBalance))
        check(restoredTint.tint == 24 && AdjustmentKind.tint.value(from: restoredTint) == 24,
              "Tint remains a persisted lower-level white balance parameter")
        var recipeWhiteBalance = RawSettings.default
        let recipeID = MasterRecipe.allRecipes[0].id
        recipeWhiteBalance.masterRecipeID = recipeID
        recipeWhiteBalance.temperature = 9000
        recipeWhiteBalance.tint = 31
        recipeWhiteBalance.whiteBalanceMode = .custom
        recipeWhiteBalance.exposure = 0.35
        AdjustmentKind.resetWhiteBalance(in: &recipeWhiteBalance, cameraTemperature: 5200, cameraTint: 8)
        check(recipeWhiteBalance.masterRecipeID == recipeID && recipeWhiteBalance.temperature == 5200 &&
              recipeWhiteBalance.tint == 0 && recipeWhiteBalance.whiteBalanceMode == .camera &&
              recipeWhiteBalance.exposure == 0.35,
              "Whole white balance reset keeps the selected recipe and unrelated edits")
        check(!EditorLayoutPolicy.usesSidePanel(width: 834, height: 1100, accessibility: false), "Portrait iPad keeps a wide photo above the adjustment region")
        check(EditorLayoutPolicy.usesSidePanel(width: 1100, height: 834, accessibility: false), "Landscape iPad separates photo and adjustment regions")
        check(!EditorLayoutPolicy.usesSidePanel(width: 500, height: 900, accessibility: false), "Narrow iPad windows use compact layout")
        check(!EditorLayoutPolicy.usesSidePanel(width: 1100, height: 834, accessibility: true), "Accessibility text uses scrollable stacked layout")
        check(EditorLayoutPolicy.toolGridHeight(side: false, accessibility: false, itemCount: 2) == 60, "2-tool group uses single-row compact grid height")
        check(EditorLayoutPolicy.toolGridHeight(side: false, accessibility: false, itemCount: 3) == 60, "3-tool looks group (with presets) fits in single-row compact grid height")
        check(EditorLayoutPolicy.toolGridHeight(side: false, accessibility: false, itemCount: 4) == 60, "4-tool group fits in single-row compact grid height")
        check(EditorLayoutPolicy.toolGridHeight(side: false, accessibility: false, itemCount: 5) == 116, "5-tool group expands to 2-row grid height")
        check(EditorLayoutPolicy.toolGridHeight(side: false, accessibility: false, itemCount: 7) == 116, "7-tool group expands to 2-row grid height")
        check(EditorLayoutPolicy.toolGridHeight(side: false, accessibility: false, itemCount: 9) == 172, "9-tool color group expands to 3-row grid height without clipping camera calibration")
        check(!EditorLayoutPolicy.toolGridShowsScrollIndicators(side: false, accessibility: false, itemCount: 9) &&
              EditorLayoutPolicy.toolGridShowsScrollIndicators(side: false, accessibility: true, itemCount: 9) &&
              EditorLayoutPolicy.toolGridShowsScrollIndicators(side: false, accessibility: false, itemCount: 13),
              "Home tool grid enables scroll indicators only when total rows exceed visible rows")
        check(EditorLayoutPolicy.toolGridHeight(side: true, accessibility: false, itemCount: 3) == nil, "Side dock omits fixed home grid height")
        check(settings.exposureMode == .previewDisplay, "New photos match embedded-preview exposure")
        check(settings.hslSettings.isIdentity, "HSL defaults to exact identity")
        settings.hslSettings.set(.saturation, channel: 0, value: -60)
        check(AdjustmentKind.hsl.progress(in: settings) != 0, "HSL edits mark the color tool as changed")
        AdjustmentKind.hsl.reset(in: &settings)
        check(settings.hslSettings.isIdentity, "HSL reset clears every channel")
        let legacyColor = try! JSONDecoder().decode(RawSettings.self, from: Data("{}".utf8))
        check(legacyColor.exposureMode == .scene && legacyColor.hslSettings.isIdentity, "Legacy edits retain scene exposure and identity HSL")
        check(!settings.denoise.enabled && settings.denoise.luma == 0 && settings.denoise.chroma == 46 && settings.denoise.coarse == 50,
              "Denoise defaults off and retains luminance texture")
        settings.denoise.apply(.clean)
        check(settings.denoise.enabled && settings.denoise.luma == 10 && settings.denoise.chroma == 72 && settings.denoise.coarse == 100,
              "Clean preset adds light luminance smoothing")
        settings.denoise.luma = 23
        settings.denoise.enabled = false
        check(settings.denoise.luma == 23 && settings.denoise.preset == .custom, "Off preserves custom strengths")
        AdjustmentKind.noiseReduction.reset(in: &settings)
        check(settings.denoise == RawDenoiseSettings(), "Denoise group reset restores disabled defaults")
        check(!RawDenoiseSettings(enabled: true, luma: .nan).isValid &&
              !RawDenoiseSettings(enabled: true, chroma: 101).isValid, "Nonfinite and out-of-range denoise values rejected")
        check(settings.effectSettings == PhotoEffectsSettings(vignetteAmount: 0, vignetteMidpoint: 50,
                                                               vignetteRoundness: 0, vignetteFeather: 50,
                                                               vignetteHighlights: 0, grainAmount: 0,
                                                               grainSize: 25, grainRoughness: 50),
              "Photo effects use the canonical disabled defaults")
        var effects = settings.effectSettings
        effects.vignetteAmount = 125
        effects.vignetteRoundness = -125
        effects.vignetteMidpoint = 125
        effects.grainSize = -1
        effects.grainRoughness = 125
        check(effects.vignetteAmount == 100 && effects.vignetteRoundness == -100 &&
              effects.vignetteMidpoint == 100 && effects.grainSize == 0 && effects.grainRoughness == 100,
              "Photo effect controls clamp each parameter to its canonical range")
        effects.vignetteAmount = 12.5
        effects.vignetteRoundness = -12.25
        check(effects.vignetteAmount == 12.5 && effects.vignetteRoundness == -12.25,
              "Photo effects model preserves decimal precision for transfer and persistence")
        var uiRounded = RawSettings.default
        uiRounded.setEditingEffect(.vignetteAmount, to: 0.5)
        uiRounded.setEditingEffect(.vignetteRoundness, to: -0.5)
        check(uiRounded.effectSettings.vignetteAmount == 0.5 && uiRounded.effectSettings.vignetteRoundness == -0.5,
              "Photo effect UI setters preserve decimal precision")
        effects.vignetteAmount = 0
        effects.vignetteMidpoint = 62
        settings.effectSettings = effects
        check(settings.effectSettings.vignetteAmount == 0 && settings.effectSettings.vignetteMidpoint == 62,
              "Vignette auxiliary values survive while amount is zero")
        AdjustmentKind.vignette.reset(in: &settings)
        check(settings.effectSettings.vignetteAmount == 0 && settings.effectSettings.vignetteMidpoint == 50 &&
              settings.effectSettings.vignetteRoundness == 0 && settings.effectSettings.vignetteFeather == 50 &&
              settings.effectSettings.vignetteHighlights == 0,
              "Vignette group reset restores all vignette defaults")
        settings.effectSettings.grainAmount = 70
        settings.effectSettings.grainSize = 60
        AdjustmentKind.grain.reset(in: &settings)
        check(settings.effectSettings == PhotoEffectsSettings(), "Grain group reset restores all defaults")
        let opticsContext = EditorAdjustmentContext(isRaw: true, defaultExposureMode: .previewDisplay, analogAvailable: true)
        var opticsSettings = Adjustments()
        check(!EditorAdjustmentRules.isModified(.tool(.adjustment(.grain)), snapshot: PhotoEditState(settings: opticsSettings), context: opticsContext) &&
              !EditorAdjustmentRules.isModified(.tool(.halation), snapshot: PhotoEditState(settings: opticsSettings), context: opticsContext) &&
              !EditorAdjustmentRules.isModified(.tool(.bloom), snapshot: PhotoEditState(settings: opticsSettings), context: opticsContext),
              "Default film optics leaves grain, halation, and bloom unmodified")
        opticsSettings.filmOpticsSettings.halationAmount = 40
        check(!EditorAdjustmentRules.isModified(.tool(.adjustment(.grain)), snapshot: PhotoEditState(settings: opticsSettings), context: opticsContext) &&
              EditorAdjustmentRules.isModified(.tool(.halation), snapshot: PhotoEditState(settings: opticsSettings), context: opticsContext) &&
              !EditorAdjustmentRules.isModified(.tool(.bloom), snapshot: PhotoEditState(settings: opticsSettings), context: opticsContext),
              "Modifying halationAmount marks only .halation modified without dirtying .grain or .bloom")
        opticsSettings.filmOpticsSettings.bloomAmount = 25
        check(EditorAdjustmentRules.isModified(.tool(.bloom), snapshot: PhotoEditState(settings: opticsSettings), context: opticsContext),
              "Modifying bloomAmount marks .bloom modified in SDR")
        check(EditorLayoutPolicy.mobileEditorGroupItems(isHDREditing: false) == [
            .adjustment(.looks), .adjustment(.light), .adjustment(.color),
            .adjustment(.detail), .adjustment(.geometry), .adjustment(.effects), .local
        ], "Mobile editor group strip places dedicated .local tab after .effects")
        check(EditorLayoutPolicy.mobileEditorTools(for: .effects) == [
            .adjustment(.clarity), .adjustment(.dehaze), .adjustment(.texture),
            .adjustment(.vignette), .adjustment(.grain), .halation, .bloom
        ], "Effects group promotes .halation and .bloom as first-class tools")
        settings.displayChromaDenoise = 3
        check(settings.displayChromaDenoise == 2, "Display chroma mode clamps to the supported range")
        settings.displayChromaDenoise = -1
        check(settings.displayChromaDenoise == 0, "Display chroma mode clamps negative values to off")
        check(AdjustmentKind.strength.range == 0...2, "Film strength range reaches 200 percent")
        AdjustmentKind.strength.setValue(2, in: &settings)
        check(settings.lutStrength == 2 && AdjustmentKind.strength.progress(in: settings) == 1,
              "200 percent is selectable and fills the positive strength ring")
        check(settings.clampedLUTStrength == 2, "Processing receives 200 percent without clipping to 100")
        settings.lutStrength = 3
        check(settings.clampedLUTStrength == 2, "Processing clamps strength above 200 percent")
        settings.lutStrength = -1
        check(settings.clampedLUTStrength == 0, "Processing clamps negative strength to zero")
        AdjustmentKind.strength.reset(in: &settings)
        check(settings.lutStrength == 1, "Default and reset film strength remain 100 percent")
        check(AdjustmentKind.temperature.progress(in: settings) == 0,
              "Unchanged white balance has no progress ring")
        check(AdjustmentKind.temperature.range == 2000...50000,
              "RAW temperature range reaches 50000 K")
        check(abs(RawSettings.reciprocalSliderValue(for: 2000)) < 0.0001 &&
              abs(RawSettings.reciprocalSliderValue(for: 50000) - 1) < 0.0001 &&
              RawSettings.temperature(forReciprocalSliderValue: 0.5) > 2000,
              "Temperature slider uses reciprocal Kelvin while the field stays Kelvin")
        settings.temperature = 4250
        check(AdjustmentKind.temperature.progress(in: settings) == -0.5,
              "Negative progress uses the lower half of an asymmetric range")
        settings.temperature = 8250
        check(AdjustmentKind.temperature.progress(in: settings) > 0 &&
              AdjustmentKind.temperature.progress(in: settings) < 0.1,
              "Positive progress uses the upper half of the expanded temperature range")
        settings.exposure = -1
        check(AdjustmentKind.exposure.progress(in: settings) == -0.2,
              "Negative exposure uses the five-stop counterclockwise range")
        settings.lutStrength = 0
        check(AdjustmentKind.strength.progress(in: settings) == -1,
              "Strength is anchored at its existing 100 percent default")
        settings.lutID = "existing-film"
        AdjustmentKind.temperature.reset(in: &settings)
        check(settings.temperature == 6500 && settings.exposure == -1 && settings.lutID == "existing-film",
              "Single-tool reset preserves other adjustments and film selection")
        AdjustmentKind.strength.reset(in: &settings)
        check(settings.lutStrength == 1 && settings.lutID == "existing-film",
              "Resetting strength does not deselect the film")
        settings.whiteBalanceMode = .custom
        let encoded = try! JSONEncoder().encode(settings)
        let decoded = try! JSONDecoder().decode(RawSettings.self, from: encoded)
        check(decoded.whiteBalanceMode == .custom, "White balance mode round-trips in the edit record")
        var legacy = try! JSONSerialization.jsonObject(with: encoded) as! [String: Any]
        legacy.removeValue(forKey: "photoEffects")
        legacy.removeValue(forKey: "displayChromaDenoise")
        let oldDecoded = try! JSONDecoder().decode(RawSettings.self,
                                                     from: JSONSerialization.data(withJSONObject: legacy))
        check(oldDecoded.effectSettings == PhotoEffectsSettings() && oldDecoded.displayChromaDenoise == 0,
              "Older edit records default effects and display chroma to off")
        for kind in AdjustmentKind.allCases {
            kind.setValue(kind.range.upperBound, in: &settings)
            kind.reset(in: &settings)
            check(kind.progress(in: settings) == 0, "Reset clears the \(kind.rawValue) ring")
        }
        let film = FilmPresentation(fileName: "X100VI_FLog2_FGamut_to_ETERNA-BB_BT.709_33grid_V.1.00")
        check(film.name == "ETERNA BB" && film.artworkName == "eterna-bb",
              "A bundled film resolves to its short name and matching artwork")
        let wdr = FilmPresentation(fileName: "X100VI_FLog2_FGamut_to_WDR_BT.709_33grid_V.1.00")
        check(wdr.name == "WDR" && wdr.artworkName == nil,
              "WDR does not impersonate a film package")
        let custom = FilmPresentation(fileName: "My_Custom_Look")
        check(custom.name == "My_Custom_Look" && custom.artworkName == nil,
              "Unknown names remain intact and do not borrow film artwork")
        check(film.group == .fuji && wdr.group == .fuji && custom.group == .other,
              "Legacy Fuji and unknown looks retain their flat-list groups")
        let groups = FilmGroup.sections(BundledLook.all, group: { FilmPresentation(fileName: $0.id).group })
        check(groups.map(\.count) == [24], "Shared iOS looks have 24 Kodak entries and zero bundled Other entries")
        check(FilmGroup.sections([FilmGroup](), group: { $0 }).isEmpty,
              "An empty look list has no empty sections or separators")
        check(FilmGroup.sections([FilmGroup.other, .fuji, .kodak, .other], group: { $0 }) == [[.fuji], [.kodak], [.other, .other]],
              "Flat sections follow Fuji, Kodak, Other without dropping or duplicating looks")
        let ektar = FilmPresentation(fileName: "EKTAR_100_Phuket_v2_Strong_FLog2_FGamut_65")
        check(ektar.name == "EKTAR 100 RawLab edition" && ektar.artworkName == "ektar-100-phuket",
              "Project Ektar keeps its distinct name and existing artwork")
        for look in BundledLook.all {
            let item = FilmPresentation(fileName: look.id)
            check(item.name == look.name && item.artworkName == look.artworkName,
                  "Shared catalog presentation resolves \(look.id)")
            var saved = RawSettings.default
            saved.lutID = look.id
            let restored = try JSONDecoder().decode(RawSettings.self, from: JSONEncoder().encode(saved))
            check(restored.lutID == look.id, "Bundled look identity survives iOS persistence")
        }
        let modernFilms: [(String, String, String?)] = [
            ("ACROS", "ACROS", "acros"), ("ASTIA", "ASTIA", "astia"),
            ("CLASSIC-CHROME", "CLASSIC CHROME", "classic-chrome"),
            ("CLASSIC-Neg.", "CLASSIC Neg.", "classic-neg"),
            ("ETERNA", "ETERNA", "eterna"), ("ETERNA-BB", "ETERNA BB", "eterna-bb"),
            ("PRO-Neg.Std", "PRO Neg.Std", "pro-neg-std"), ("PROVIA", "PROVIA", "provia"),
            ("REALA-ACE", "REALA ACE", "reala-ace"), ("Velvia", "Velvia", "velvia"),
            ("WDR", "WDR", nil)
        ]
        for (token, name, artwork) in modernFilms {
            let film = FilmPresentation(fileName: "FLog2_to_\(token)_65grid_V.1.00")
            check(film.name == name && film.artworkName == artwork,
                  "65-grid \(token) resolves to its display name and matching artwork")
        }
    }
}
