import XCTest
@testable import RawLabKit

final class CanonicalEditRecipeTests: XCTestCase {
    func testEncodeRawSettingsProducesCanonicalV7JSON() throws {
        var settings = RawSettings.default
        settings.processing = .c5
        settings.x3fMode = .legacy
        settings.exposureMode = .scene
        settings.toneControls = ToneControlsSettings(blackPoint: 25, whitePoint: -15, vibrance: 30)
        settings.atmosphere = AtmosphereSettings(clarity: 40, dehaze: -20)
        settings.toneCurveConfig = ToneCurveSettings(
            mode: .custom,
            points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.6), .init(x: 1, y: 1)],
            channels: ToneCurveChannels(
                red: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.55), .init(x: 1, y: 1)]),
                green: ToneCurveShape(),
                blue: ToneCurveShape()
            )
        )
        settings.colorGrading = ColorGradingSettings(
            shadows: ColorGradingWheel(hue: 210, saturation: 35),
            midtones: ColorGradingWheel(hue: 45, saturation: 12),
            highlights: ColorGradingWheel(hue: 350, saturation: 20)
        )
        settings.hslSettings.setExact(.hue, channel: 0, value: 18)
        settings.geometry = GeometrySettings(
            cropX: 0.1, cropY: 0.2, cropWidth: 0.7, cropHeight: 0.6,
            quarterTurns: 1, flipHorizontal: true, flipVertical: false,
            straightenDegrees: -3.5, perspectiveHorizontal: 0.25, perspectiveVertical: -0.15
        )
        settings.lensCorrection = LensCorrectionSettings(distortion: true, tca: true, autoCrop: false, mode: .manual, profileID: "lens-123", vignetting: true)
        settings.photoEffects = PhotoEffectsSettings(vignetteAmount: -40, grainAmount: 30)
        settings.denoise = RawDenoiseSettings(enabled: true, luma: 15, chroma: 60, coarse: 70)
        settings.displayChromaDenoise = 1

        let json = try settings.canonicalParamsJSON(isRaster: false)
        let data = try XCTUnwrap(json.data(using: .utf8))
        let root = try XCTUnwrap(try JSONSerialization.jsonObject(with: data) as? [String: Any])

        XCTAssertEqual(root["schema_version"] as? Int, 7)
        XCTAssertEqual(root["x3f_mode"] as? String, "legacy")

        let processing = try XCTUnwrap(root["processing"] as? [String: Any])
        XCTAssertEqual(processing["family"] as? String, "rawlab")
        XCTAssertEqual(processing["version"] as? Int, 2)
        XCTAssertEqual(processing["quality"] as? String, "standard")

        let edits = try XCTUnwrap(root["edits"] as? [String: Any])
        let exposure = try XCTUnwrap(edits["exposure"] as? [String: Any])
        XCTAssertEqual(exposure["mode"] as? String, "scene")

        let tone = try XCTUnwrap(edits["tone"] as? [String: Any])
        XCTAssertEqual(tone["black_point"] as? Double ?? 0, 0.25, accuracy: 1e-6)
        XCTAssertEqual(tone["white_point"] as? Double ?? 0, -0.15, accuracy: 1e-6)

        let curve = try XCTUnwrap(tone["curve"] as? [String: Any])
        XCTAssertEqual(curve["mode"] as? String, "custom")
        XCTAssertNotNil(curve["channels"])

        let color = try XCTUnwrap(edits["color"] as? [String: Any])
        XCTAssertEqual(color["vibrance"] as? Double ?? 0, 0.30, accuracy: 1e-6)

        let effects = try XCTUnwrap(edits["effects"] as? [String: Any])
        XCTAssertEqual(effects["clarity"] as? Double ?? 0, 0.40, accuracy: 1e-6)
        XCTAssertEqual(effects["dehaze"] as? Double ?? 0, -0.20, accuracy: 1e-6)
        XCTAssertEqual(effects["vignette_amount"] as? Double ?? 0, -40, accuracy: 1e-6)

        let lens = try XCTUnwrap(edits["lens_correction"] as? [String: Any])
        XCTAssertEqual(lens["profile_id"] as? String, "lens-123")
        XCTAssertEqual(lens["vignetting"] as? Bool, true)
    }

    func testEncodeAdjustmentsRasterOmitsX3fAndForcesSensorExposure() throws {
        var adjustments = Adjustments()
        adjustments.processing = .legacy
        adjustments.exposureMode = .preview
        adjustments.rawNoiseReduction = 2
        adjustments.lensCorrection = LensCorrectionSettings(distortion: true, tca: false, autoCrop: true, mode: .automatic)

        let json = try adjustments.canonicalParamsJSON(isRaster: true)
        let data = try XCTUnwrap(json.data(using: .utf8))
        let root = try XCTUnwrap(try JSONSerialization.jsonObject(with: data) as? [String: Any])

        XCTAssertEqual(root["schema_version"] as? Int, 5)
        XCTAssertNil(root["x3f_mode"])

        let input = try XCTUnwrap(root["input"] as? [String: Any])
        XCTAssertEqual(input["type"] as? String, "raster")

        let edits = try XCTUnwrap(root["edits"] as? [String: Any])
        let exposure = try XCTUnwrap(edits["exposure"] as? [String: Any])
        XCTAssertEqual(exposure["mode"] as? String, "sensor")
        let wb = try XCTUnwrap(edits["white_balance"] as? [String: Any])
        XCTAssertEqual(wb["mode"] as? String, "none")
        let denoise = try XCTUnwrap(edits["denoise"] as? [String: Any])
        XCTAssertEqual(denoise["raw_level"] as? Int, 0)
        let lens = try XCTUnwrap(edits["lens_correction"] as? [String: Any])
        XCTAssertNil(lens["profile_id"])
    }

    func testUnpinnedCurveEndpointsEmitSchemaVersion17WhilePinnedStaysLegacy() throws {
        var pinned = RawSettings.default
        pinned.exposureMode = .preview
        pinned.toneCurveConfig = ToneCurveSettings(
            mode: .custom,
            points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.6), .init(x: 1, y: 1)]
        )
        let pinnedRoot = try XCTUnwrap(try JSONSerialization.jsonObject(
            with: XCTUnwrap(pinned.canonicalParamsJSON(isRaster: false).data(using: .utf8))
        ) as? [String: Any])
        XCTAssertEqual(pinnedRoot["schema_version"] as? Int, 7)

        let pinnedRasterRoot = try XCTUnwrap(try JSONSerialization.jsonObject(
            with: XCTUnwrap(pinned.canonicalParamsJSON(isRaster: true).data(using: .utf8))
        ) as? [String: Any])
        XCTAssertEqual(pinnedRasterRoot["schema_version"] as? Int, 5)

        var unpinnedMaster = RawSettings.default
        unpinnedMaster.exposureMode = .preview
        unpinnedMaster.toneCurveConfig = ToneCurveSettings(
            mode: .custom,
            points: [.init(x: 0, y: 0.2), .init(x: 1, y: 0.8)]
        )
        let unpinnedRoot = try XCTUnwrap(try JSONSerialization.jsonObject(
            with: XCTUnwrap(unpinnedMaster.canonicalParamsJSON(isRaster: false).data(using: .utf8))
        ) as? [String: Any])
        XCTAssertEqual(unpinnedRoot["schema_version"] as? Int, 17)

        var unpinnedChannel = RawSettings.default
        unpinnedChannel.toneCurveConfig = ToneCurveSettings(
            channels: ToneCurveChannels(
                red: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0.1), .init(x: 1, y: 1)])
            )
        )
        let channelRoot = try XCTUnwrap(try JSONSerialization.jsonObject(
            with: XCTUnwrap(unpinnedChannel.canonicalParamsJSON(isRaster: true).data(using: .utf8))
        ) as? [String: Any])
        XCTAssertEqual(channelRoot["schema_version"] as? Int, 17)
    }

    func testFreeEndpointXEmitsSchemaVersion18AndHDRSchema19() throws {
        func schema(_ curve: ToneCurveSettings, isRaster: Bool = false) throws -> Int? {
            var settings = RawSettings.default
            settings.exposureMode = .preview
            settings.toneCurveConfig = curve
            let root = try XCTUnwrap(try JSONSerialization.jsonObject(
                with: XCTUnwrap(settings.canonicalParamsJSON(isRaster: isRaster).data(using: .utf8))
            ) as? [String: Any])
            return root["schema_version"] as? Int
        }
        XCTAssertEqual(try schema(ToneCurveSettings(mode: .custom, points: [.init(x: 0, y: 0.1), .init(x: 1, y: 0.9)])), 17)
        XCTAssertEqual(try schema(ToneCurveSettings(mode: .custom, points: [.init(x: 0.15, y: 0), .init(x: 0.85, y: 1)])), 18)
        XCTAssertEqual(try schema(ToneCurveSettings(mode: .custom, points: [.init(x: 0.1, y: 0.1), .init(x: 0.9, y: 0.9)]), isRaster: true), 18)
        XCTAssertEqual(try schema(ToneCurveSettings(channels: ToneCurveChannels(
            blue: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 0.95, y: 1)])))), 18)

        var hdr = HDRSettings()
        hdr.toneSettings.curve = ToneCurveSettings(mode: .custom, points: [.init(x: 0.2, y: 0), .init(x: 0.8, y: 1)])
        let hdrRoot = try XCTUnwrap(try JSONSerialization.jsonObject(with: HDRRecipe.document(
            settings: hdr, input: URL(fileURLWithPath: "/tmp/source.heic"),
            output: URL(fileURLWithPath: "/tmp/output.jpg"), baseColor: .srgb)) as? [String: Any])
        XCTAssertEqual(hdrRoot["schema_version"] as? Int, 19)
        XCTAssertEqual((hdrRoot["processing"] as? [String: Any])?["version"] as? Int, 10)

        let hdrSession = try XCTUnwrap(try JSONSerialization.jsonObject(
            with: XCTUnwrap(CanonicalEditRecipe.hdrSessionStateJSON(settings: hdr).data(using: .utf8))) as? [String: Any])
        XCTAssertEqual(hdrSession["schema_version"] as? Int, 19)
        XCTAssertEqual((hdrSession["processing"] as? [String: Any])?["version"] as? Int, 10)
        var sdr = RawSettings.default
        sdr.exposureMode = .preview
        sdr.toneCurveConfig = ToneCurveSettings(mode: .custom, points: [.init(x: 0.15, y: 0), .init(x: 0.85, y: 1)])
        let sdrSession = try XCTUnwrap(try JSONSerialization.jsonObject(
            with: XCTUnwrap(sdr.sdrSessionStateJSON().data(using: .utf8))) as? [String: Any])
        XCTAssertEqual(sdrSession["schema_version"] as? Int, 18)
    }

    func testOutputSharpeningCanonicalJSONAndHDRRecipeAndSRGBICCProfile() throws {
        let settings = RawSettings.default
        let rawData = try XCTUnwrap(settings.canonicalParamsJSON(isRaster: false, outputSharpening: .standard).data(using: .utf8))
        let rawRoot = try XCTUnwrap(try JSONSerialization.jsonObject(with: rawData) as? [String: Any])
        let rawOutput = try XCTUnwrap(rawRoot["output"] as? [String: Any])
        XCTAssertEqual(rawOutput["output_sharpening"] as? String, "standard")
        XCTAssertGreaterThanOrEqual(rawRoot["schema_version"] as? Int ?? 0, 17)

        let offData = try XCTUnwrap(settings.canonicalParamsJSON(isRaster: false, outputSharpening: .off).data(using: .utf8))
        let offRoot = try XCTUnwrap(try JSONSerialization.jsonObject(with: offData) as? [String: Any])
        let offOutput = offRoot["output"] as? [String: Any]
        XCTAssertNil(offOutput?["output_sharpening"])

        let adjustments = Adjustments()
        let adjData = try XCTUnwrap(adjustments.canonicalParamsJSON(isRaster: true, outputSharpening: .low).data(using: .utf8))
        let adjRoot = try XCTUnwrap(try JSONSerialization.jsonObject(with: adjData) as? [String: Any])
        let adjOutput = try XCTUnwrap(adjRoot["output"] as? [String: Any])
        XCTAssertEqual(adjOutput["output_sharpening"] as? String, "low")

        let hdrData = try HDRRecipe.document(
            settings: HDRSettings(),
            input: URL(fileURLWithPath: "/tmp/source.heic"),
            output: URL(fileURLWithPath: "/tmp/output.jpg"),
            baseColor: .srgb,
            outputSharpening: .high
        )
        let hdrRoot = try XCTUnwrap(try JSONSerialization.jsonObject(with: hdrData) as? [String: Any])
        let hdrOutput = try XCTUnwrap(hdrRoot["output"] as? [String: Any])
        let hdrProcessing = try XCTUnwrap(hdrRoot["processing"] as? [String: Any])
        XCTAssertEqual(hdrProcessing["version"] as? Int, 9)
        XCTAssertEqual(hdrOutput["output_sharpening"] as? String, "high")

        let minimalJPEG = Data([0xFF, 0xD8, 0xFF, 0xDA, 0x00, 0x02, 0xFF, 0xD9])
        let tagged = ExportMetadata.ensureSRGBICCProfile(minimalJPEG)
        let marker = Data([0xFF, 0xE2])
        let iccSig = Data("ICC_PROFILE\0".utf8)
        XCTAssertTrue(tagged.range(of: marker) != nil && tagged.range(of: iccSig) != nil)
        let reTagged = ExportMetadata.ensureSRGBICCProfile(tagged)
        XCTAssertEqual(reTagged, tagged)
    }

    func testRasterRelativeWhiteBalanceEmitsRelativeSchema17AndNoneSchema5() throws {
        let neutralIos = try XCTUnwrap(try JSONSerialization.jsonObject(
            with: XCTUnwrap(RawSettings.default.canonicalParamsJSON(isRaster: true).data(using: .utf8))
        ) as? [String: Any])
        XCTAssertEqual(neutralIos["schema_version"] as? Int, 5)
        let neutralWb = try XCTUnwrap((neutralIos["edits"] as? [String: Any])?["white_balance"] as? [String: Any])
        XCTAssertEqual(neutralWb["mode"] as? String, "none")

        var editedIos = RawSettings.default
        editedIos.temperature = 5200
        editedIos.tint = -15
        let relativeIos = try XCTUnwrap(try JSONSerialization.jsonObject(
            with: XCTUnwrap(editedIos.canonicalParamsJSON(isRaster: true).data(using: .utf8))
        ) as? [String: Any])
        XCTAssertEqual(relativeIos["schema_version"] as? Int, 17)
        let relWb = try XCTUnwrap((relativeIos["edits"] as? [String: Any])?["white_balance"] as? [String: Any])
        XCTAssertEqual(relWb["mode"] as? String, "relative")
        XCTAssertEqual(relWb["relative_temperature"] as? Double, 5200)
        XCTAssertEqual(relWb["relative_tint"] as? Double, -15)

        var editedMac = Adjustments()
        editedMac.temperature = 7800
        editedMac.tint = 22
        let relativeMac = try XCTUnwrap(try JSONSerialization.jsonObject(
            with: XCTUnwrap(editedMac.canonicalParamsJSON(isRaster: true).data(using: .utf8))
        ) as? [String: Any])
        XCTAssertEqual(relativeMac["schema_version"] as? Int, 17)
        let macWb = try XCTUnwrap((relativeMac["edits"] as? [String: Any])?["white_balance"] as? [String: Any])
        XCTAssertEqual(macWb["mode"] as? String, "relative")
        XCTAssertEqual(macWb["relative_temperature"] as? Double, 7800)
        XCTAssertEqual(macWb["relative_tint"] as? Double, 22)
    }

    func testSessionStateJSONBuildersEmitClosedStateWithoutDummyPaths() throws {
        let procJSON = CanonicalEditRecipe.processingSessionStateJSON(processingVersion: 2)
        XCTAssertFalse(procJSON.contains("session.raw"))
        XCTAssertFalse(procJSON.contains("session.png"))
        let procRoot = try XCTUnwrap(try JSONSerialization.jsonObject(
            with: XCTUnwrap(procJSON.data(using: .utf8))
        ) as? [String: Any])
        XCTAssertEqual(Set(procRoot.keys), ["processing"])
        XCTAssertEqual((procRoot["processing"] as? [String: Any])?["version"] as? Int, 2)

        var sdr = Adjustments()
        sdr.processing = .c5
        sdr.lutID = nil
        sdr.masterRecipeID = MasterRecipe.allRecipes.first?.id
        sdr.masterRecipeSettingsVersion = 4
        sdr.strength = 0.5
        sdr.exposure = 1.0
        sdr.tint = 10
        sdr.aiDenoiseEnabled = true
        sdr.aiDenoiseStrength = 40
        let sdrJSON = try sdr.sdrSessionStateJSON(isRaster: false, lutPath: nil, includeDenoise: true, outputSharpening: .high)
        XCTAssertFalse(sdrJSON.contains("session.raw"))
        XCTAssertFalse(sdrJSON.contains("session.png"))
        let sdrRoot = try XCTUnwrap(try JSONSerialization.jsonObject(
            with: XCTUnwrap(sdrJSON.data(using: .utf8))
        ) as? [String: Any])
        let sdrInput = try XCTUnwrap(sdrRoot["input"] as? [String: Any])
        XCTAssertNil(sdrInput["path"])
        let sdrEdits = try XCTUnwrap(sdrRoot["edits"] as? [String: Any])
        let master = try XCTUnwrap(sdrEdits["master_recipe"] as? [String: Any])
        XCTAssertEqual(master["active"] as? Bool, true)
        XCTAssertEqual(master["strength"] as? Double ?? 0, 0.5, accuracy: 1e-6)
        XCTAssertEqual(master["uncalibrated_fallback"] as? String, "error")
        let denoise = try XCTUnwrap(sdrEdits["denoise"] as? [String: Any])
        XCTAssertEqual(denoise["ai_denoise_blend"] as? Double ?? 0, 0.4, accuracy: 1e-6)
        let look = try XCTUnwrap(sdrEdits["look"] as? [String: Any])
        XCTAssertEqual(look["strength"] as? Double ?? -1, 0, accuracy: 1e-6)
        let output = try XCTUnwrap(sdrRoot["output"] as? [String: Any])
        XCTAssertEqual(output["output_sharpening"] as? String, "high")
        XCTAssertNil(output["path"])
    }

    func testEncodeV20SdrExtensionsAndDefaultEmitBelow20() throws {
        var base = Adjustments()
        base.exposureMode = .preview
        let baseRoot = try XCTUnwrap(try JSONSerialization.jsonObject(
            with: XCTUnwrap(base.canonicalParamsJSON(isRaster: false).data(using: .utf8))
        ) as? [String: Any])
        XCTAssertLessThanOrEqual(baseRoot["schema_version"] as? Int ?? 99, 18)

        var active = Adjustments()
        active.exposureMode = .preview
        active.calibrationSettings = CameraCalibrationSettings(shadowTint: -10, redHue: 15, blueSaturation: -20)
        active.pointColorSettings = PointColorSettings(swatches: [PointColorSwatch(srcHue: 200, hueShift: 12, range: 60)])
        active.selectiveColorSettings = SelectiveColorSettings(method: .absolute, bands: .init(reds: .init(cyan: -15, magenta: 20)))
        active.bwMixerSettings = BwMixerSettings(enabled: true, mixer: .init(red: 30, blue: -40))
        active.texture = 25
        active.sharpenV2Settings = SharpenV2Settings(luminanceV2: true, radius: 1.5, detail: 40, masking: 30)
        active.filmOpticsSettings = FilmOpticsSettings(halationAmount: 20, bloomAmount: 15)
        active.effectSettings.grainToneCurve = .negativeAsymmetric
        active.effectSettings.grainFormatPreset = .film135
        active.lensCorrection = LensCorrectionSettings(defringePurpleAmount: 6, defringePurpleHue: 38)

        for isRaster in [false, true] {
            let v20JSON = try active.canonicalParamsJSON(isRaster: isRaster)
            let root = try XCTUnwrap(try JSONSerialization.jsonObject(
                with: XCTUnwrap(v20JSON.data(using: .utf8))
            ) as? [String: Any])
            XCTAssertEqual(root["schema_version"] as? Int, 20)
            let edits = try XCTUnwrap(root["edits"] as? [String: Any])
            let color = try XCTUnwrap(edits["color"] as? [String: Any])
            XCTAssertNotNil(color["calibration"])
            XCTAssertNotNil(color["point_color"])
            XCTAssertNotNil(color["selective_color"])
            XCTAssertNotNil(color["bw"])
            let detail = try XCTUnwrap(edits["detail"] as? [String: Any])
            XCTAssertEqual(detail["luminance_v2"] as? Bool, true)
            XCTAssertEqual(detail["sharpening_radius"] as? Double ?? 0, 1.5, accuracy: 1e-6)
            let effects = try XCTUnwrap(edits["effects"] as? [String: Any])
            XCTAssertEqual(effects["texture"] as? Double ?? 0, 0.25, accuracy: 1e-6)
            XCTAssertEqual(effects["grain_tone_curve"] as? String, "negative_asymmetric")
            XCTAssertEqual(effects["grain_format_preset"] as? String, "135")
            XCTAssertNotNil(effects["halation"])
            XCTAssertNotNil(effects["bloom"])
            let lens = try XCTUnwrap(edits["lens_correction"] as? [String: Any])
            XCTAssertEqual(lens["defringe_purple_amount"] as? Double ?? 0, 6, accuracy: 1e-6)
        }
    }

    func testPreviewDisplayEmitsSchemaVersion29AndRasterStaysSensor() throws {
        let fresh = Adjustments()
        XCTAssertEqual(fresh.exposureMode, .previewDisplay)

        for json in [try fresh.canonicalParamsJSON(isRaster: false), try fresh.sdrSessionStateJSON(isRaster: false)] {
            let root = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(json.utf8)) as? [String: Any])
            XCTAssertEqual(root["schema_version"] as? Int, 29)
            let edits = try XCTUnwrap(root["edits"] as? [String: Any])
            let exposure = try XCTUnwrap(edits["exposure"] as? [String: Any])
            XCTAssertEqual(exposure["mode"] as? String, "preview_display")
        }

        var withRasterMaskAndSharpening = fresh
        withRasterMaskAndSharpening.captureSharpening = CaptureSharpeningSettings(enabled: true, iterations: 6)
        withRasterMaskAndSharpening.localMaskSettings = LocalMaskStackSettings(layers: [
            LocalMaskLayer(id: "r1", components: [
                LocalMaskComponent(id: "c1", payload: .raster(try XCTUnwrap(LocalMaskRaster(width: 4, height: 4, data: "eJxjYGBg"))))
            ])
        ])
        for json in [
            try withRasterMaskAndSharpening.canonicalParamsJSON(isRaster: false, outputFormat: .tiff),
            try withRasterMaskAndSharpening.sdrSessionStateJSON(isRaster: false, outputFormat: .tiff)
        ] {
            let root = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(json.utf8)) as? [String: Any])
            XCTAssertEqual(root["schema_version"] as? Int, 29)
        }

        let rasterJSON = try fresh.canonicalParamsJSON(isRaster: true)
        let rasterRoot = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(rasterJSON.utf8)) as? [String: Any])
        XCTAssertEqual(rasterRoot["schema_version"] as? Int, 5)
        let rasterExposure = try XCTUnwrap((rasterRoot["edits"] as? [String: Any])?["exposure"] as? [String: Any])
        XCTAssertEqual(rasterExposure["mode"] as? String, "sensor")
    }
}
