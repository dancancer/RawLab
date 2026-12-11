import XCTest
@testable import RawLabKit

final class LocalMasksModelTests: XCTestCase {
    func testAllSixComponentKindsAndAllSixteenAdjustmentsRoundTrip() throws {
        let linear = LocalMaskComponent(
            id: "comp-linear",
            op: .add,
            enabled: true,
            inverted: false,
            opacity: 85,
            payload: .linear(.init(start: .init(x: 0.1, y: 0.2), end: .init(x: 0.9, y: 0.8), feather: 60))
        )
        let radial = LocalMaskComponent(
            id: "comp-radial",
            op: .intersect,
            enabled: true,
            inverted: true,
            opacity: 90,
            payload: .radial(.init(center: .init(x: 0.5, y: 0.4), radiusX: 0.3, radiusY: 0.2, rotationDeg: -25, feather: 50, midpoint: 35))
        )
        let brush = LocalMaskComponent(
            id: "comp-brush",
            op: .subtract,
            enabled: true,
            inverted: false,
            opacity: 100,
            payload: .brush(.init(strokes: [
                .init(
                    radius: 0.04,
                    feather: 45,
                    flow: 80,
                    density: 90,
                    autoMask: true,
                    erase: true,
                    points: [.init(x: 0.2, y: 0.3), .init(x: 0.25, y: 0.35)]
                )
            ]))
        )
        let lum = LocalMaskComponent(
            id: "comp-lum",
            op: .intersect,
            payload: .luminanceRange(.init(low: 0.2, high: 0.75, lowFeather: 0.1, highFeather: 0.15))
        )
        let color = LocalMaskComponent(
            id: "comp-color",
            op: .add,
            payload: .colorRange(.init(srcHue: 210, srcSaturation: 0.6, srcLuminance: 0.7, range: 55, hueRange: 40, satRange: 50, lumRange: 60))
        )
        let lsp = LocalMaskComponent(
            id: "comp-lsp",
            op: .intersect,
            payload: .lowSatProtect(.init(threshold: 0.3, feather: 0.2, strength: 80))
        )

        let adjustments = LocalMaskAdjustments(
            exposureEv: 1.5,
            contrast: 0.25,
            highlights: -0.4,
            shadows: 0.35,
            blackPoint: -0.1,
            whitePoint: 0.15,
            temperature: 20,
            tint: -15,
            toneCurve: ToneCurveShape(mode: .custom, points: [.init(x: 0.05, y: 0.0), .init(x: 0.5, y: 0.6), .init(x: 0.95, y: 1.0)]),
            saturation: 0.2,
            hueShift: -30,
            texture: 0.4,
            clarity: 0.3,
            dehaze: 0.15,
            sharpening: 0.25,
            denoise: 0.5
        )
        let layer = LocalMaskLayer(
            id: "layer-1",
            name: "天空增强",
            enabled: true,
            inverted: false,
            amount: 95,
            components: [linear, radial, brush, lum, color, lsp],
            adjustments: adjustments
        )
        let stack = LocalMaskStackSettings(layers: [layer])
        XCTAssertTrue(stack.isValid)
        XCTAssertFalse(stack.isEmpty)
        XCTAssertEqual(stack.totalBrushPoints, 2)
        XCTAssertTrue(layer.isMaskActive)
        XCTAssertTrue(layer.isActive)

        let data = try JSONEncoder().encode(stack)
        let decoded = try JSONDecoder().decode(LocalMaskStackSettings.self, from: data)
        XCTAssertEqual(decoded, stack)
    }

    func testRejectsAISubjectAndUnknownKeysInJSON() {
        let aiSubjectJSON = """
        {"layers":[{"id":"l1","components":[{"kind":"ai_subject","ai_subject":{}}]}]}
        """
        XCTAssertThrowsError(try JSONDecoder().decode(LocalMaskStackSettings.self, from: Data(aiSubjectJSON.utf8)))

        let vibranceJSON = """
        {"layers":[{"id":"l1","adjustments":{"vibrance":0.2}}]}
        """
        XCTAssertThrowsError(try JSONDecoder().decode(LocalMaskStackSettings.self, from: Data(vibranceJSON.utf8)))
    }

    func testExactLimitsAndBudgets() {
        let valid16Layers = LocalMaskStackSettings(layers: (0..<16).map { idx in
            LocalMaskLayer(id: "l\(idx)", name: "L\(idx)")
        })
        XCTAssertTrue(valid16Layers.isValid)

        let invalid17Layers = LocalMaskStackSettings(layers: (0..<17).map { idx in
            LocalMaskLayer(id: "l\(idx)", name: "L\(idx)")
        })
        XCTAssertFalse(invalid17Layers.isValid)
        XCTAssertEqual(invalid17Layers.canonicalClamped().layers.count, 16)

        let valid16Comps = LocalMaskLayer(
            id: "l",
            components: (0..<16).map { idx in
                LocalMaskComponent(id: "c\(idx)", payload: .linear(.init()))
            }
        )
        XCTAssertTrue(valid16Comps.isValid)

        let invalid17Comps = LocalMaskLayer(
            id: "l",
            components: (0..<17).map { idx in
                LocalMaskComponent(id: "c\(idx)", payload: .linear(.init()))
            }
        )
        XCTAssertFalse(invalid17Comps.isValid)
        XCTAssertEqual(invalid17Comps.canonicalClamped().components.count, 16)

        let stroke512 = LocalMaskBrushStroke(points: Array(repeating: LocalMaskPoint(x: 0.5, y: 0.5), count: 512))
        XCTAssertTrue(stroke512.isValid)
        let stroke513 = LocalMaskBrushStroke(points: Array(repeating: LocalMaskPoint(x: 0.5, y: 0.5), count: 513))
        XCTAssertFalse(stroke513.isValid)

        let brush128 = LocalMaskBrush(strokes: Array(repeating: LocalMaskBrushStroke(points: [.init(x: 0.5, y: 0.5)]), count: 128))
        XCTAssertTrue(brush128.isValid)
        let brush129 = LocalMaskBrush(strokes: Array(repeating: LocalMaskBrushStroke(points: [.init(x: 0.5, y: 0.5)]), count: 129))
        XCTAssertFalse(brush129.isValid)

        // 32768 total brush points across 2 layers (16384 each = 32 strokes * 512 pts)
        let halfBudgetBrush = LocalMaskBrush(strokes: Array(repeating: stroke512, count: 32))
        let atBudget = LocalMaskStackSettings(layers: [
            LocalMaskLayer(id: "a", components: [.init(payload: .brush(halfBudgetBrush))]),
            LocalMaskLayer(id: "b", components: [.init(payload: .brush(halfBudgetBrush))])
        ])
        XCTAssertEqual(atBudget.totalBrushPoints, 32_768)
        XCTAssertTrue(atBudget.isValid)

        let overBudget = LocalMaskStackSettings(layers: [
            atBudget.layers[0],
            atBudget.layers[1],
            LocalMaskLayer(id: "c", components: [.init(payload: .brush(.init(strokes: [.init(points: [.init(x: 0.1, y: 0.1)])])))])
        ])
        XCTAssertFalse(overBudget.isValid)
        XCTAssertEqual(overBudget.canonicalClamped().totalBrushPoints, 32_768)
    }

    func testUTF8LabelLimitsAndControlCharacterRejection() {
        let id64 = String(repeating: "a", count: 64)
        let id65 = String(repeating: "a", count: 65)
        XCTAssertTrue(LocalMaskLayer(id: id64).isValid)
        XCTAssertFalse(LocalMaskLayer(id: id65).isValid)
        XCTAssertFalse(LocalMaskLayer(id: "bad\u{0007}id").isValid)
        XCTAssertFalse(LocalMaskLayer(name: "bad\u{007F}name").isValid)
        XCTAssertFalse(LocalMaskLayer(name: String(repeating: "测", count: 43)).isValid) // 129 UTF-8 bytes
        XCTAssertTrue(LocalMaskLayer(name: String(repeating: "测", count: 42)).isValid)  // 126 UTF-8 bytes
    }

    func testStage4NeutralSettingsPreservesStage4OperatorsAndStripsStage5Plus() {
        var settings = Adjustments()
        settings.processing = .current // BasicV3: highlights/shadows run in Stage 4 before LocalMasks
        settings.exposure = 0.75
        settings.highlights = -0.35
        settings.shadows = 0.45
        settings.spotHealSettings = SpotHealSettings(items: [SpotHealItem(id: "sp1", target: .init(x: 0.3, y: 0.4))])
        settings.cameraCalibration = CameraCalibrationSettings(shadowTint: 5, redHue: 8)
        settings.lensCorrection = LensCorrectionSettings(distortion: true, tca: true, autoCrop: true, defringePurpleAmount: 4.0)
        settings.geometry = GeometrySettings(cropX: 0.1, cropY: 0.1, cropWidth: 0.8, cropHeight: 0.8)

        // Stage 5+ operators to strip
        settings.lutID = "classic-chrome"
        settings.masterRecipeID = "recipe-1"
        settings.strength = 0.65
        settings.contrast = 1.25
        settings.saturation = 1.15
        settings.toneCurve = 0.3
        settings.toneCurveConfig = ToneCurveSettings(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.7), .init(x: 1, y: 1)])
        settings.toneControls = ToneControlsSettings(blackPoint: -15, whitePoint: 20, vibrance: 10)
        settings.atmosphere = AtmosphereSettings(clarity: 20, dehaze: 30, texture: 15)
        settings.bwMixer = BwMixerSettings(enabled: true, mixer: BwMixerChannelWeights(red: 25))
        settings.localMaskSettings = LocalMaskStackSettings(layers: [LocalMaskLayer(id: "l1")])

        let stage4 = settings.stage4NeutralSettings()
        XCTAssertEqual(stage4.exposure, 0.75)
        XCTAssertEqual(stage4.highlights, -0.35)
        XCTAssertEqual(stage4.shadows, 0.45)
        XCTAssertEqual(stage4.spotHealSettings, settings.spotHealSettings)
        XCTAssertEqual(stage4.cameraCalibration, settings.cameraCalibration)
        XCTAssertEqual(stage4.lensCorrection, settings.lensCorrection)
        XCTAssertEqual(stage4.geometry, settings.geometry)

        XCTAssertNil(stage4.lutID)
        XCTAssertNil(stage4.masterRecipeID)
        XCTAssertEqual(stage4.strength, 1.0)
        XCTAssertEqual(stage4.contrast, 1.0)
        XCTAssertEqual(stage4.saturation, 1.0)
        XCTAssertEqual(stage4.toneCurve, 0.0)
        XCTAssertNil(stage4.toneCurveConfig)
        XCTAssertNil(stage4.toneControls)
        XCTAssertNil(stage4.atmosphere)
        XCTAssertNil(stage4.bwMixer)
        XCTAssertTrue(stage4.localMaskSettings.isEmpty)

        // Legacy / C5 processing versions run highlights/shadows in Stage 5+, not Stage 4 BasicToneV3
        var c5Settings = settings
        c5Settings.processing = .c5
        let c5Stage4 = c5Settings.stage4NeutralSettings()
        XCTAssertEqual(c5Stage4.highlights, 0.0)
        XCTAssertEqual(c5Stage4.shadows, 0.0)
    }

    func testStage4NeutralSettingsScalesV5CameraCalibrationByStrength() {
        let hamada = MasterRecipe.recipe(for: "hamada_daylight_v2")!
        var v5 = Adjustments()
        v5.applyMasterRecipe(hamada)
        v5.cameraCalibration = CameraCalibrationSettings(shadowTint: 10, redHue: -12, greenHue: 12, blueHue: -16, blueSaturation: 20)

        // strength = 0.0 -> calibration clears to nil
        v5.strength = 0.0
        let zeroStage4 = v5.stage4NeutralSettings()
        XCTAssertNil(zeroStage4.cameraCalibration)
        XCTAssertNil(zeroStage4.masterRecipeID)
        XCTAssertEqual(zeroStage4.strength, 1.0)

        // strength = 0.5 -> calibration scales to 50%
        v5.strength = 0.5
        let halfStage4 = v5.stage4NeutralSettings()
        XCTAssertEqual(halfStage4.calibrationSettings, v5.renderCalibrationSettings)
        XCTAssertEqual(halfStage4.calibrationSettings.blueHue, -8.0, accuracy: 1e-6)
        XCTAssertEqual(halfStage4.calibrationSettings.greenHue, 6.0, accuracy: 1e-6)
        XCTAssertEqual(halfStage4.exposure, v5.exposure * 0.5, accuracy: 1e-6)

        // strength = 1.5 -> calibration scales to 150%
        v5.strength = 1.5
        let boostedStage4 = v5.stage4NeutralSettings()
        XCTAssertEqual(boostedStage4.calibrationSettings, v5.renderCalibrationSettings)
        XCTAssertEqual(boostedStage4.calibrationSettings.blueHue, -24.0, accuracy: 1e-6)
        XCTAssertEqual(boostedStage4.calibrationSettings.greenHue, 18.0, accuracy: 1e-6)

        // v4 recipe at strength = 0.5 must NOT scale calibration (v5RefinementScale == 1.0)
        v5.masterRecipeSettingsVersion = 4
        v5.strength = 0.5
        let v4Stage4 = v5.stage4NeutralSettings()
        XCTAssertEqual(v4Stage4.calibrationSettings.blueHue, -16.0, accuracy: 1e-6)
        XCTAssertEqual(v4Stage4.calibrationSettings.greenHue, 12.0, accuracy: 1e-6)
    }
}
