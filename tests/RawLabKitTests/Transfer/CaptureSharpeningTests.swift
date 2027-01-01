import CSony2Fuji
import Foundation
import XCTest
@testable import RawLabKit
@testable import RawLabNativeTypes

final class CaptureSharpeningTests: XCTestCase {
    private var root: URL!

    override func setUpWithError() throws {
        root = FileManager.default.temporaryDirectory
            .appendingPathComponent("rawlab-cs-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        if let root { try? FileManager.default.removeItem(at: root) }
    }

    private struct DecodedTLV {
        let tag: UInt16
        let type: UInt8
        let flags: UInt8
        let payload: Data

        var u32: UInt32? {
            guard type == 1, payload.count == 4 else { return nil }
            return (0..<4).reduce(UInt32(0)) { $0 | (UInt32(payload[$1]) << (8 * UInt32($1))) }
        }

        var f32: Float? {
            guard type == 3, payload.count == 4 else { return nil }
            let bits = (0..<4).reduce(UInt32(0)) { $0 | (UInt32(payload[$1]) << (8 * UInt32($1))) }
            return Float(bitPattern: bits)
        }
    }

    private func decodeRecords(_ frame: Data) -> [DecodedTLV] {
        func u16(_ o: Int) -> UInt16 { UInt16(frame[o]) | (UInt16(frame[o + 1]) << 8) }
        func u32(_ o: Int) -> UInt32 { (0..<4).reduce(UInt32(0)) { $0 | (UInt32(frame[o + $1]) << (8 * UInt32($1))) } }
        let count = Int(u32(8))
        var offset = 16
        var out: [DecodedTLV] = []
        for _ in 0..<count {
            let tag = u16(offset)
            let type = frame[offset + 2]
            let flags = frame[offset + 3]
            let len = Int(u32(offset + 4))
            let payload = frame.subdata(in: (offset + 8)..<(offset + 8 + len))
            out.append(DecodedTLV(tag: tag, type: type, flags: flags, payload: payload))
            offset += 8 + len
        }
        return out
    }

    private func jsonObject(_ text: String) throws -> [String: Any] {
        try XCTUnwrap(JSONSerialization.jsonObject(with: Data(text.utf8)) as? [String: Any])
    }

    func testSettingsValidationHelpersAndFlagBitmask() {
        let legacyOn = CaptureSharpeningSettings.v4LegacyDefault
        XCTAssertTrue(legacyOn.isValid)
        XCTAssertTrue(legacyOn.isLegacyV4Default)
        XCTAssertFalse(legacyOn.isLegacyV4SimpleOff)
        XCTAssertFalse(legacyOn.hasFineAdjustmentsModified)
        XCTAssertEqual(legacyOn.flagBitmask, 0x01 | 0x02 | 0x20)

        let legacyOff = CaptureSharpeningSettings.v4LegacyOff
        XCTAssertTrue(legacyOff.isValid)
        XCTAssertFalse(legacyOff.isLegacyV4Default)
        XCTAssertTrue(legacyOff.isLegacyV4SimpleOff)
        XCTAssertEqual(legacyOff.flagBitmask, 0x01 | 0x20)

        let autoMode = CaptureSharpeningSettings(
            enabled: true,
            radiusMode: .auto,
            radius: 0.80,
            thresholdMode: .manual,
            threshold: 35.0,
            iterations: 5,
            antiRinging: false,
            cornerBoost: 0.25
        )
        XCTAssertTrue(autoMode.isValid)
        XCTAssertFalse(autoMode.isLegacyV4Default)
        XCTAssertFalse(autoMode.isLegacyV4SimpleOff)
        XCTAssertTrue(autoMode.hasFineAdjustmentsModified)
        XCTAssertEqual(autoMode.flagBitmask, 0x01 | 0x02 | 0x04 | 0x10)
        XCTAssertEqual(autoMode.normalized(forProcessingVersion: 4), autoMode)
        XCTAssertEqual(autoMode.normalized(forProcessingVersion: 3), .v4LegacyDefault)
        XCTAssertEqual(autoMode.normalized(forProcessingVersion: 1), .v4LegacyDefault)

        let manualMode = CaptureSharpeningSettings(enabled: false, radiusMode: .manual, radius: 1.25)
        XCTAssertEqual(manualMode.flagBitmask, 0x01 | 0x08 | 0x20)
        XCTAssertFalse(manualMode.isLegacyV4SimpleOff)
        XCTAssertFalse(manualMode.hasFineAdjustmentsModified)

        XCTAssertFalse(CaptureSharpeningSettings(radius: 0.39).isValid)
        XCTAssertFalse(CaptureSharpeningSettings(radius: 1.51).isValid)
        XCTAssertFalse(CaptureSharpeningSettings(radius: .nan).isValid)
        XCTAssertFalse(CaptureSharpeningSettings(threshold: -0.1).isValid)
        XCTAssertFalse(CaptureSharpeningSettings(threshold: 100.1).isValid)
        XCTAssertFalse(CaptureSharpeningSettings(iterations: 0).isValid)
        XCTAssertFalse(CaptureSharpeningSettings(iterations: 11).isValid)
        XCTAssertFalse(CaptureSharpeningSettings(cornerBoost: -0.01).isValid)
        XCTAssertFalse(CaptureSharpeningSettings(cornerBoost: 0.51).isValid)
    }

    func testReportNativeInitMatchesCABIStruct() {
        var native = sony2fuji_capture_sharpening_report_v1()
        native.version = UInt32(SONY2FUJI_CAPTURE_SHARPENING_REPORT_VERSION)
        native.struct_size = UInt32(MemoryLayout<sony2fuji_capture_sharpening_report_v1>.size)
        native.requested = 1
        native.eligible = 1
        native.applied = 1
        native.auto_source = SONY2FUJI_CAPTURE_SHARPENING_AUTO_EXIF_AND_IMAGE
        native.noise_tiles = 42
        native.iterations = 4
        native.clipped_pixels = 1234
        native.applied_sigma = 0.92
        native.estimated_auto_sigma = 0.92
        native.diffraction_sigma = 0.74
        native.image_sigma = 1.05
        native.pixel_pitch_um = 3.76
        native.aperture = 5.6
        native.corner_boost = 0.15
        native.mean_mask = 0.62

        let report = CaptureSharpeningReport(native: native)
        XCTAssertTrue(report.requested)
        XCTAssertTrue(report.eligible)
        XCTAssertTrue(report.applied)
        XCTAssertEqual(report.autoSource, .exifAndImage)
        XCTAssertEqual(report.noiseTiles, 42)
        XCTAssertEqual(report.iterations, 4)
        XCTAssertEqual(report.clippedPixels, 1234)
        XCTAssertEqual(report.appliedSigma, 0.92, accuracy: 1e-5)
        XCTAssertEqual(report.estimatedAutoSigma, 0.92, accuracy: 1e-5)
        XCTAssertEqual(report.diffractionSigma, 0.74, accuracy: 1e-5)
        XCTAssertEqual(report.imageSigma, 1.05, accuracy: 1e-5)
        XCTAssertEqual(report.pixelPitchUm, 3.76, accuracy: 1e-5)
        XCTAssertEqual(report.aperture, 5.6, accuracy: 1e-5)
        XCTAssertEqual(report.cornerBoost, 0.15, accuracy: 1e-5)
        XCTAssertEqual(report.meanMask, 0.62, accuracy: 1e-5)
    }

    func testDefaultsUserDefaultsRoundTripAndInitialSettings() throws {
        let suiteName = "rawlab.captureSharpening.defaults.\(UUID().uuidString)"
        let defaults = try XCTUnwrap(UserDefaults(suiteName: suiteName))
        defer { defaults.removePersistentDomain(forName: suiteName) }

        XCTAssertEqual(CaptureSharpeningDefaults.load(from: defaults), .factoryDefault)
        XCTAssertEqual(CaptureSharpeningDefaults.factoryDefault.initialSettings,
                       CaptureSharpeningSettings(enabled: true, radiusMode: .auto, radius: 0.80))

        let autoCustom = CaptureSharpeningDefaults(enabled: true, radiusMode: .auto, fixedRadiusPx: 1.05)
        autoCustom.save(to: defaults)
        XCTAssertEqual(defaults.bool(forKey: "rawlab.defaultCaptureSharpeningEnabled"), true)
        XCTAssertEqual(defaults.string(forKey: "rawlab.defaultCaptureSharpeningRadiusMode"), "auto")
        XCTAssertEqual(defaults.double(forKey: "rawlab.defaultCaptureSharpeningRadiusPx"), 1.05, accuracy: 1e-9)
        XCTAssertEqual(CaptureSharpeningDefaults.load(from: defaults), autoCustom)
        XCTAssertEqual(autoCustom.initialSettings, CaptureSharpeningSettings(enabled: true, radiusMode: .auto, radius: 1.05))

        let fixedDefaultRadius = CaptureSharpeningDefaults(enabled: true, radiusMode: .fixed, fixedRadiusPx: 0.80)
        fixedDefaultRadius.save(to: defaults)
        XCTAssertEqual(CaptureSharpeningDefaults.load(from: defaults), fixedDefaultRadius)
        XCTAssertEqual(fixedDefaultRadius.initialSettings, CaptureSharpeningSettings(enabled: true, radiusMode: .manual, radius: 0.80))

        let fixedOffDefaultRadius = CaptureSharpeningDefaults(enabled: false, radiusMode: .fixed, fixedRadiusPx: 0.80)
        XCTAssertEqual(fixedOffDefaultRadius.initialSettings, CaptureSharpeningSettings(enabled: false, radiusMode: .manual, radius: 0.80))

        let fixedManual = CaptureSharpeningDefaults(enabled: true, radiusMode: .fixed, fixedRadiusPx: 1.20)
        fixedManual.save(to: defaults)
        XCTAssertEqual(fixedManual.initialSettings, CaptureSharpeningSettings(enabled: true, radiusMode: .manual, radius: 1.20))

        defaults.set("invalid_mode", forKey: CaptureSharpeningDefaults.radiusModePreferenceKey)
        defaults.set(9.99, forKey: CaptureSharpeningDefaults.radiusPxPreferenceKey)
        let repaired = CaptureSharpeningDefaults.load(from: defaults)
        XCTAssertEqual(repaired.radiusMode, .auto)
        XCTAssertEqual(repaired.fixedRadiusPx, 1.50, accuracy: 1e-9)
    }

    func testAdjustmentsCodableBackwardCompatibilityAndPersistenceDrop() throws {
        var v2 = Adjustments()
        v2.captureSharpening = CaptureSharpeningSettings(
            enabled: true,
            radiusMode: .manual,
            radius: 1.15,
            thresholdMode: .manual,
            threshold: 28.5,
            iterations: 5,
            antiRinging: false,
            cornerBoost: 0.20
        )
        XCTAssertTrue(v2.rawDetail)
        v2.rawDetail = false
        XCTAssertFalse(v2.captureSharpening.enabled)
        v2.rawDetail = true
        XCTAssertTrue(v2.captureSharpening.enabled)

        let encoded = try EditRecordCodec.encoder(legacyV1: false).encode(PhotoEditState(settings: v2, filmID: ""))
        let text = String(decoding: encoded, as: UTF8.self)
        XCTAssertTrue(text.contains(#""captureSharpening":"#), text)
        XCTAssertFalse(text.contains(#""rawDetail""#), text)
        let decoded = try EditRecordCodec.decoder(flavor: .mac).decode(PhotoEditState.self, from: encoded)
        XCTAssertEqual(decoded.settings.captureSharpening, v2.captureSharpening)

        // Conflicting rawDetail and captureSharpening.enabled must fail decoding.
        let conflictJSON = text.replacingOccurrences(of: #""captureSharpening":{"#,
                                                     with: #""rawDetail":false,"captureSharpening":{"#)
        XCTAssertThrowsError(try EditRecordCodec.decoder(flavor: .mac).decode(PhotoEditState.self, from: Data(conflictJSON.utf8)))

        // Leaving v4 resets captureSharpening to v4LegacyDefault.
        var downgraded = v2
        downgraded.processing = .v3
        XCTAssertEqual(downgraded.captureSharpening, .v4LegacyDefault)
        XCTAssertEqual(v2.resolvedForRaster.captureSharpening, .v4LegacyDefault)

        // MacEditPersistence drops stale captureSharpening key when reset back to default.
        let store = try MacEditPersistence(directory: root.appendingPathComponent("edits", isDirectory: true))
        let url = root.appendingPathComponent("sample.ARW")
        try Data("raw-bytes".utf8).write(to: url)
        try store.save(url, state: PhotoEditState(settings: v2, filmID: ""))
        XCTAssertEqual(try store.state(for: url)?.settings.captureSharpening, v2.captureSharpening)

        var reset = v2
        reset.captureSharpening = .v4LegacyDefault
        try store.save(url, state: PhotoEditState(settings: reset, filmID: ""))
        XCTAssertEqual(try store.state(for: url)?.settings.captureSharpening, .v4LegacyDefault)
        let persisted = String(decoding: try Data(contentsOf: root.appendingPathComponent("edits/edits.json")), as: UTF8.self)
        XCTAssertFalse(persisted.contains("captureSharpening"), "resetting to legacy default must not retain stale key")
    }

    func testCanonicalEditRecipeMinimalCompatibleEmissionSDRAndHDR() throws {
        // Default v4 emits neither raw_detail nor edits.capture_sharpening and stays at minimal schema.
        var defaultV4 = Adjustments()
        defaultV4.exposureMode = .preview
        let defaultRecipe = try jsonObject(try defaultV4.canonicalParamsJSON())
        XCTAssertEqual(defaultRecipe["schema_version"] as? Int, 7)
        XCTAssertNil(defaultRecipe["raw_detail"])
        XCTAssertNil((defaultRecipe["edits"] as? [String: Any])?["capture_sharpening"])

        // Legacy simple off stays at schema 23 with raw_detail: "off".
        var simpleOff = Adjustments()
        simpleOff.exposureMode = .preview
        simpleOff.captureSharpening = .v4LegacyOff
        let offRecipe = try jsonObject(try simpleOff.canonicalParamsJSON())
        XCTAssertEqual(offRecipe["schema_version"] as? Int, 23)
        XCTAssertEqual(offRecipe["raw_detail"] as? String, "off")
        XCTAssertNil((offRecipe["edits"] as? [String: Any])?["capture_sharpening"])

        // v2 settings bump to schema 27 and emit edits.capture_sharpening with snake_case keys.
        var custom = Adjustments()
        custom.exposureMode = .preview
        custom.captureSharpening = CaptureSharpeningSettings(
            enabled: true,
            radiusMode: .auto,
            radius: 1.05,
            thresholdMode: .manual,
            threshold: 40.0,
            iterations: 6,
            antiRinging: false,
            cornerBoost: 0.30
        )
        for text in [try custom.canonicalParamsJSON(), try custom.sdrSessionStateJSON()] {
            let rootObj = try jsonObject(text)
            XCTAssertEqual(rootObj["schema_version"] as? Int, 27)
            XCTAssertNil(rootObj["raw_detail"])
            let edits = try XCTUnwrap(rootObj["edits"] as? [String: Any])
            let cs = try XCTUnwrap(edits["capture_sharpening"] as? [String: Any])
            XCTAssertEqual(cs["enabled"] as? Bool, true)
            XCTAssertEqual(cs["radius_mode"] as? String, "auto")
            XCTAssertEqual(try XCTUnwrap(cs["radius"] as? Double), 1.05, accuracy: 1e-6)
            XCTAssertEqual(cs["threshold_mode"] as? String, "manual")
            XCTAssertEqual(try XCTUnwrap(cs["threshold"] as? Double), 40.0, accuracy: 1e-6)
            XCTAssertEqual(cs["iterations"] as? Int, 6)
            XCTAssertEqual(cs["anti_ringing"] as? Bool, false)
            XCTAssertEqual(try XCTUnwrap(cs["corner_boost"] as? Double), 0.30, accuracy: 1e-6)
        }

        // Raster omits capture_sharpening and stays below schema 27.
        let rasterObj = try jsonObject(try custom.canonicalParamsJSON(isRaster: true))
        XCTAssertNotEqual(rasterObj["schema_version"] as? Int, 27)
        XCTAssertNil((rasterObj["edits"] as? [String: Any])?["capture_sharpening"])

        // Invalid capture sharpening fails validation.
        var invalid = Adjustments()
        invalid.captureSharpening.radius = 2.0
        XCTAssertThrowsError(try invalid.canonicalParamsJSON()) { error in
            XCTAssertEqual(error as? CanonicalEditRecipeError, .invalidCaptureSharpening)
        }

        // HDR camera_development JSON parity.
        let hdrCustomJSON = try CanonicalEditRecipe.hdrCameraDevelopmentJSON(
            processingVersion: 4,
            captureSharpening: custom.captureSharpening
        )
        let hdrCamDev = try XCTUnwrap(try jsonObject(hdrCustomJSON)["camera_development"] as? [String: Any])
        XCTAssertNil(hdrCamDev["raw_detail"])
        let hdrCS = try XCTUnwrap(hdrCamDev["capture_sharpening"] as? [String: Any])
        XCTAssertEqual(hdrCS["radius_mode"] as? String, "auto")
        XCTAssertEqual(hdrCS["iterations"] as? Int, 6)

        let hdrOffJSON = try CanonicalEditRecipe.hdrCameraDevelopmentJSON(
            processingVersion: 4,
            captureSharpening: .v4LegacyOff
        )
        let hdrOffCamDev = try XCTUnwrap(try jsonObject(hdrOffJSON)["camera_development"] as? [String: Any])
        XCTAssertEqual(hdrOffCamDev["raw_detail"] as? String, "off")
        XCTAssertNil(hdrOffCamDev["capture_sharpening"])

        let hdrV3JSON = try CanonicalEditRecipe.hdrCameraDevelopmentJSON(
            processingVersion: 3,
            captureSharpening: custom.captureSharpening
        )
        let hdrV3CamDev = try XCTUnwrap(try jsonObject(hdrV3JSON)["camera_development"] as? [String: Any])
        XCTAssertNil(hdrV3CamDev["raw_detail"])
        XCTAssertNil(hdrV3CamDev["capture_sharpening"])
    }

    func testRFB1FullSnapshotAndIncrementalPatchSDRAndHDR() throws {
        var base = Adjustments()
        base.exposure = 0.25
        let baseSnap = try RFB1Snapshot.sdr(base)
        let baseRecords = decodeRecords(RFB1ParamEncoder.encodeFullSnapshot(baseSnap))
        XCTAssertTrue(baseRecords.filter { $0.tag == 0x000B || (0x0015...0x0019).contains($0.tag) }.isEmpty)

        var v2 = base
        v2.captureSharpening = CaptureSharpeningSettings(
            enabled: true,
            radiusMode: .manual,
            radius: 1.20,
            thresholdMode: .manual,
            threshold: 32.0,
            iterations: 5,
            antiRinging: false,
            cornerBoost: 0.25
        )
        let v2Snap = try RFB1Snapshot.sdr(v2)
        XCTAssertEqual(v2Snap.schemaVersion, 27)
        let v2Full = decodeRecords(RFB1ParamEncoder.encodeFullSnapshot(v2Snap))
        XCTAssertNil(v2Full.first { $0.tag == 0x000B })
        XCTAssertEqual(v2Full.first { $0.tag == 0x0015 }?.u32, 0x01 | 0x02 | 0x08 | 0x10)
        XCTAssertEqual(try XCTUnwrap(v2Full.first { $0.tag == 0x0016 }?.f32), Float(1.20), accuracy: 1e-6)
        XCTAssertEqual(try XCTUnwrap(v2Full.first { $0.tag == 0x0017 }?.f32), Float(32.0), accuracy: 1e-6)
        XCTAssertEqual(v2Full.first { $0.tag == 0x0018 }?.u32, 5)
        XCTAssertEqual(try XCTUnwrap(v2Full.first { $0.tag == 0x0019 }?.f32), Float(0.25), accuracy: 1e-6)

        // Patch v2 radius-only change emits only 0x0016.
        var v2Radius = v2
        v2Radius.captureSharpening.radius = 1.35
        let radiusPatch = decodeRecords(try XCTUnwrap(RFB1ParamEncoder.encodePatch(from: v2Snap, to: try RFB1Snapshot.sdr(v2Radius))))
        XCTAssertEqual(radiusPatch.map(\.tag), [0x0016])
        XCTAssertEqual(try XCTUnwrap(radiusPatch[0].f32), Float(1.35), accuracy: 1e-6)

        // Patch v2 toggle off emits only flags (0x0015) with Enabled cleared, never rawDetail (0x000B).
        var v2Disabled = v2
        v2Disabled.captureSharpening.enabled = false
        let disablePatch = decodeRecords(try XCTUnwrap(RFB1ParamEncoder.encodePatch(from: v2Snap, to: try RFB1Snapshot.sdr(v2Disabled))))
        XCTAssertEqual(disablePatch.map(\.tag), [0x0015])
        XCTAssertEqual(disablePatch[0].u32, 0x01 | 0x08 | 0x10)

        // Patch v2 -> v4LegacyDefault resets flags and all modified scalar fields explicitly so C++ clears committed state.
        let resetPatch = decodeRecords(try XCTUnwrap(RFB1ParamEncoder.encodePatch(from: v2Snap, to: baseSnap)))
        XCTAssertNil(resetPatch.first { $0.tag == 0x000B })
        XCTAssertEqual(resetPatch.first { $0.tag == 0x0015 }?.u32, CaptureSharpeningSettings.v4LegacyDefault.flagBitmask)
        XCTAssertEqual(try XCTUnwrap(resetPatch.first { $0.tag == 0x0016 }?.f32), Float(0.80), accuracy: 1e-6)
        XCTAssertEqual(try XCTUnwrap(resetPatch.first { $0.tag == 0x0017 }?.f32), Float(50.0), accuracy: 1e-6)
        XCTAssertEqual(resetPatch.first { $0.tag == 0x0018 }?.u32, 3)
        XCTAssertEqual(try XCTUnwrap(resetPatch.first { $0.tag == 0x0019 }?.f32), Float(0.0), accuracy: 1e-6)

        // Patch v2 -> v3 downgrade resets capture sharpening fields alongside processingVersion = 3.
        var downgraded = v2
        downgraded.processing = .v3
        let downgradePatch = decodeRecords(try XCTUnwrap(RFB1ParamEncoder.encodePatch(from: v2Snap, to: try RFB1Snapshot.sdr(downgraded))))
        XCTAssertEqual(downgradePatch.first { $0.tag == 0x0002 }?.u32, 3)
        XCTAssertNil(downgradePatch.first { $0.tag == 0x000B })
        XCTAssertEqual(downgradePatch.first { $0.tag == 0x0015 }?.u32, CaptureSharpeningSettings.v4LegacyDefault.flagBitmask)

        // HDR Camera Development full + patch (0x0810..0x0814).
        let hdrSettings = HDRSettings()
        let camDev = HDRCameraDevelopmentSettings()
        let hdrV2Snap = try RFB1Snapshot.hdr(
            hdrSettings,
            inputType: "raw",
            camera: camDev,
            cameraProcessingVersion: 4,
            cameraCaptureSharpening: v2.captureSharpening
        )
        let hdrFull = decodeRecords(RFB1ParamEncoder.encodeFullSnapshot(hdrV2Snap))
        XCTAssertNil(hdrFull.first { $0.tag == 0x080F })
        XCTAssertEqual(hdrFull.first { $0.tag == 0x0810 }?.u32, v2.captureSharpening.flagBitmask)
        XCTAssertEqual(try XCTUnwrap(hdrFull.first { $0.tag == 0x0811 }?.f32), Float(1.20), accuracy: 1e-6)
        XCTAssertEqual(try XCTUnwrap(hdrFull.first { $0.tag == 0x0812 }?.f32), Float(32.0), accuracy: 1e-6)
        XCTAssertEqual(hdrFull.first { $0.tag == 0x0813 }?.u32, 5)
        XCTAssertEqual(try XCTUnwrap(hdrFull.first { $0.tag == 0x0814 }?.f32), Float(0.25), accuracy: 1e-6)

        var hdrCornerCS = v2.captureSharpening
        hdrCornerCS.cornerBoost = 0.40
        let hdrCornerSnap = try RFB1Snapshot.hdr(
            hdrSettings,
            inputType: "raw",
            camera: camDev,
            cameraProcessingVersion: 4,
            cameraCaptureSharpening: hdrCornerCS
        )
        let hdrCornerPatch = decodeRecords(try XCTUnwrap(RFB1ParamEncoder.encodePatch(from: hdrV2Snap, to: hdrCornerSnap)))
        XCTAssertEqual(hdrCornerPatch.map(\.tag), [0x0814])
        XCTAssertEqual(try XCTUnwrap(hdrCornerPatch[0].f32), Float(0.40), accuracy: 1e-6)
    }

    func testEditorRulesResetAndVisibilityWithDefaultCaptureSharpening() throws {
        XCTAssertEqual(EditorAdjustmentGroup.detail.tools, [.captureSharpening, .denoise, .sharpening])
        XCTAssertEqual(EditorAdjustmentRules.tools(.detail), [.captureSharpening, .adjustment(.noiseReduction), .adjustment(.sharpening)])

        let autoDefault = CaptureSharpeningDefaults.factoryDefault.initialSettings
        let ctx = EditorAdjustmentContext(
            isRaw: true,
            defaultExposureMode: .preview,
            neutralFilmID: "",
            analogAvailable: true,
            defaultCaptureSharpening: autoDefault
        )
        var initial = Adjustments.newRaw
        initial.captureSharpening = autoDefault
        let initialSnap = PhotoEditState(settings: initial, filmID: "")
        XCTAssertFalse(EditorAdjustmentRules.isModified(scope: .tool(.captureSharpening), snapshot: initialSnap, context: ctx))
        XCTAssertFalse(EditorAdjustmentRules.isModified(scope: .group(.detail), snapshot: initialSnap, context: ctx))
        XCTAssertEqual(EditorAdjustmentRules.prepareReset(scope: .tool(.captureSharpening), snapshot: initialSnap, context: ctx), .unchanged)

        var edited = initial
        edited.captureSharpening = CaptureSharpeningSettings(enabled: true, radiusMode: .manual, radius: 1.15)
        let editedSnap = PhotoEditState(settings: edited, filmID: "")
        XCTAssertTrue(EditorAdjustmentRules.isModified(scope: .tool(.captureSharpening), snapshot: editedSnap, context: ctx))
        XCTAssertTrue(EditorAdjustmentRules.isModified(scope: .group(.detail), snapshot: editedSnap, context: ctx))
        XCTAssertEqual(EditorAdjustmentRules.collapsedSummary(for: .captureSharpening, snapshot: editedSnap, context: ctx), "1.15 px")

        guard case .candidate(let resetTool) = EditorAdjustmentRules.prepareReset(scope: .tool(.captureSharpening), snapshot: editedSnap, context: ctx) else {
            return XCTFail("Expected captureSharpening reset candidate")
        }
        XCTAssertEqual(resetTool.settings.captureSharpening, autoDefault)
        XCTAssertFalse(EditorAdjustmentRules.isModified(scope: .tool(.captureSharpening), snapshot: resetTool, context: ctx))

        // Non-v4 or raster does not report captureSharpening modified.
        var v3 = edited
        v3.processing = .v3
        XCTAssertFalse(EditorAdjustmentRules.isModified(scope: .tool(.captureSharpening), snapshot: PhotoEditState(settings: v3, filmID: ""), context: ctx))
        let rasterCtx = EditorAdjustmentContext(isRaw: false, defaultExposureMode: .sensor, neutralFilmID: "", analogAvailable: true, defaultCaptureSharpening: autoDefault)
        XCTAssertFalse(EditorAdjustmentRules.isModified(scope: .tool(.captureSharpening), snapshot: editedSnap, context: rasterCtx))

        // Visibility and editability helpers.
        XCTAssertTrue(EditorAdjustmentRules.showsCaptureSharpeningControls(isRawSource: true, isX3fSource: false, settings: edited))
        XCTAssertTrue(EditorAdjustmentRules.canEditCaptureSharpening(isRawSource: true, isX3fSource: false, settings: edited, locked: false))
        XCTAssertFalse(EditorAdjustmentRules.canEditCaptureSharpening(isRawSource: true, isX3fSource: false, settings: edited, locked: true))
        var aiOn = edited
        aiOn.aiDenoiseEnabled = true
        XCTAssertTrue(EditorAdjustmentRules.showsCaptureSharpeningControls(isRawSource: true, isX3fSource: false, settings: aiOn))
        XCTAssertFalse(EditorAdjustmentRules.canEditCaptureSharpening(isRawSource: true, isX3fSource: false, settings: aiOn, locked: false))
    }

    func testAdjustmentTransferCaptureApplyAndSummary() throws {
        var sourceSettings = Adjustments()
        sourceSettings.captureSharpening = CaptureSharpeningSettings(
            enabled: true,
            radiusMode: .manual,
            radius: 1.10,
            thresholdMode: .manual,
            threshold: 30,
            iterations: 4,
            antiRinging: true,
            cornerBoost: 0.15
        )
        let sourceState = PhotoEditState(settings: sourceSettings, filmID: "")
        let rawCtx = AdjustmentTransferContext(identifier: "src.ARW", isRaw: true)

        let payload = try AdjustmentTransfer.capture(
            scope: .custom([], includeCaptureSharpening: true),
            snapshot: sourceState,
            context: rawCtx
        )
        XCTAssertEqual(payload.captureSharpening, sourceSettings.captureSharpening)

        // JSON round-trip preserves capture_sharpening.
        let encoded = try payload.encodeTransferJSONData(prettyPrinted: false)
        let decoded = try AdjustmentTransferPayload.decodeTransferJSON(encoded)
        XCTAssertEqual(decoded.captureSharpening, sourceSettings.captureSharpening)

        // Summary reflects capture sharpening.
        let summary = AdjustmentTransferSummary(payload: payload)
        XCTAssertTrue(summary.includesCaptureSharpening)
        XCTAssertEqual(summary.count, 1)
        XCTAssertNotNil(summary.captureSharpeningText)

        // Applying to v4 RAW updates captureSharpening.
        let v4Target = PhotoEditState(settings: Adjustments(), filmID: "")
        let appliedV4 = try AdjustmentTransfer.prepare(payload: payload, target: v4Target, context: AdjustmentTransferContext(identifier: "dst.ARW", isRaw: true))
        XCTAssertEqual(appliedV4.settings.captureSharpening, sourceSettings.captureSharpening)

        // Applying to v3 RAW safely skips without throwing or mutating.
        var v3Settings = Adjustments()
        v3Settings.processing = .v3
        let v3Target = PhotoEditState(settings: v3Settings, filmID: "")
        let appliedV3 = try AdjustmentTransfer.prepare(payload: payload, target: v3Target, context: AdjustmentTransferContext(identifier: "v3.ARW", isRaw: true))
        XCTAssertEqual(appliedV3, v3Target)

        // Applying to raster safely skips without throwing or mutating.
        var rasterSettings = Adjustments()
        rasterSettings.exposureMode = .sensor
        let rasterTarget = PhotoEditState(settings: rasterSettings, filmID: "")
        let appliedRaster = try AdjustmentTransfer.prepare(payload: payload, target: rasterTarget, context: AdjustmentTransferContext(identifier: "dst.jpg", isRaw: false))
        XCTAssertEqual(appliedRaster, rasterTarget)

        // MasterRecipePreviewKey changes when captureSharpening changes.
        let keyA = MasterRecipePreviewPlan.makeKey(sourceID: "a", settings: Adjustments(), isRaw: true)
        let keyB = MasterRecipePreviewPlan.makeKey(sourceID: "a", settings: sourceSettings, isRaw: true)
        XCTAssertNotEqual(keyA, keyB)
        XCTAssertEqual(MasterRecipePreviewPlan.previewSettings(from: sourceSettings, recipe: .hamadaDaylightV2).captureSharpening, sourceSettings.captureSharpening)
    }

    func testTransferPayloadCaptureSharpeningSnakeCaseWireAndStrictValidation() throws {
        var sourceSettings = Adjustments()
        sourceSettings.captureSharpening = CaptureSharpeningSettings(
            enabled: true,
            radiusMode: .manual,
            radius: 1.15,
            thresholdMode: .manual,
            threshold: 32.5,
            iterations: 6,
            antiRinging: false,
            cornerBoost: 0.25
        )
        let payload = try AdjustmentTransfer.capture(
            scope: .custom([], includeCaptureSharpening: true),
            snapshot: PhotoEditState(settings: sourceSettings, filmID: ""),
            context: AdjustmentTransferContext(identifier: "wire.ARW", isRaw: true)
        )
        let encoded = try payload.encodeTransferJSONData(prettyPrinted: false)
        let jsonText = String(decoding: encoded, as: UTF8.self)
        let rootObj = try jsonObject(jsonText)
        let csObj = try XCTUnwrap(rootObj["capture_sharpening"] as? [String: Any])
        XCTAssertEqual(Set(csObj.keys), [
            "enabled", "radius_mode", "radius", "threshold_mode",
            "threshold", "iterations", "anti_ringing", "corner_boost"
        ])
        XCTAssertEqual(csObj["enabled"] as? Bool, true)
        XCTAssertEqual(csObj["radius_mode"] as? String, "manual")
        XCTAssertEqual(try XCTUnwrap(csObj["radius"] as? Double), 1.15, accuracy: 1e-6)
        XCTAssertEqual(csObj["threshold_mode"] as? String, "manual")
        XCTAssertEqual(try XCTUnwrap(csObj["threshold"] as? Double), 32.5, accuracy: 1e-6)
        XCTAssertEqual(csObj["iterations"] as? Int, 6)
        XCTAssertEqual(csObj["anti_ringing"] as? Bool, false)
        XCTAssertEqual(try XCTUnwrap(csObj["corner_boost"] as? Double), 0.25, accuracy: 1e-6)
        XCTAssertFalse(jsonText.contains("radiusMode"))
        XCTAssertFalse(jsonText.contains("thresholdMode"))
        XCTAssertFalse(jsonText.contains("antiRinging"))
        XCTAssertFalse(jsonText.contains("cornerBoost"))

        let decoded = try AdjustmentTransferPayload.decodeTransferJSON(encoded)
        XCTAssertEqual(decoded.captureSharpening, sourceSettings.captureSharpening)

        // AdjustmentPreset Codable JSON round-trips capture_sharpening in snake_case.
        let presetID = "11111111-1111-4111-8111-111111111111"
        let presetPayload = try AdjustmentTransferPayload(
            source: AdjustmentTransferSource(identifier: "preset:\(presetID)", isRaw: true, processingVersion: 4, recipe: nil),
            values: [:],
            captureSharpening: sourceSettings.captureSharpening
        )
        let preset = AdjustmentPreset(id: presetID, name: "CS Wire", createdAt: 1000, updatedAt: 1000, payload: presetPayload)
        let presetEncoder = JSONEncoder(); presetEncoder.outputFormatting = [.sortedKeys]
        let presetData = try presetEncoder.encode(preset)
        let presetJSON = String(decoding: presetData, as: UTF8.self)
        XCTAssertTrue(presetJSON.contains(#""radius_mode":"manual""#), presetJSON)
        XCTAssertFalse(presetJSON.contains("radiusMode"), presetJSON)
        let decodedPreset = try JSONDecoder().decode(AdjustmentPreset.self, from: presetData)
        XCTAssertEqual(decodedPreset.payload.captureSharpening, sourceSettings.captureSharpening)

        // Apple edits.json (EditRecordCodec / Adjustments) remains camelCase.
        let editData = try JSONEncoder().encode(sourceSettings)
        let editJSON = String(decoding: editData, as: UTF8.self)
        XCTAssertTrue(editJSON.contains(#""captureSharpening""#), editJSON)
        XCTAssertTrue(editJSON.contains(#""radiusMode":"manual""#), editJSON)
        XCTAssertFalse(editJSON.contains(#""radius_mode""#), editJSON)

        // Unknown keys, camelCase keys, null subfields, null capture_sharpening, out-of-range values,
        // and non-RAW/non-v4 sources with capture_sharpening must all be rejected.
        let unknownKeyJSON = jsonText.replacingOccurrences(
            of: #""radius_mode":"manual""#,
            with: #""radius_mode":"manual","extra_field":1"#
        )
        XCTAssertThrowsError(try AdjustmentTransferPayload.decodeTransferJSON(Data(unknownKeyJSON.utf8)))

        let camelKeyJSON = jsonText.replacingOccurrences(of: #""radius_mode""#, with: #""radiusMode""#)
        XCTAssertThrowsError(try AdjustmentTransferPayload.decodeTransferJSON(Data(camelKeyJSON.utf8)))

        let nullFieldJSON = jsonText.replacingOccurrences(of: #""radius":1.15"#, with: #""radius":null"#)
        XCTAssertThrowsError(try AdjustmentTransferPayload.decodeTransferJSON(Data(nullFieldJSON.utf8)))

        let nullObjectJSON = #"{"payload_version":1,"scope_version":1,"source":{"identifier":"wire.ARW","is_raw":true,"processing_version":4,"recipe":null},"values":{"exposure":0.5},"capture_sharpening":null}"#
        XCTAssertThrowsError(try AdjustmentTransferPayload.decodeTransferJSON(Data(nullObjectJSON.utf8)))

        let outOfRangeJSON = jsonText.replacingOccurrences(of: #""iterations":6"#, with: #""iterations":99"#)
        XCTAssertThrowsError(try AdjustmentTransferPayload.decodeTransferJSON(Data(outOfRangeJSON.utf8)))

        let rasterSourceJSON = jsonText.replacingOccurrences(of: #""is_raw":true"#, with: #""is_raw":false"#)
        XCTAssertThrowsError(try AdjustmentTransferPayload.decodeTransferJSON(Data(rasterSourceJSON.utf8)))

        let v3SourceJSON = jsonText.replacingOccurrences(of: #""processing_version":\#(ProcessingIdentity.current.version)"#, with: #""processing_version":3"#)
        XCTAssertThrowsError(try AdjustmentTransferPayload.decodeTransferJSON(Data(v3SourceJSON.utf8)))
    }

    func testPreviewCaptureDefaultCaptureSharpeningAndHDRPasteAndResetGating() throws {
        let autoDefault = CaptureSharpeningDefaults.factoryDefault.initialSettings
        var untouchedRaw = Adjustments.newRaw
        untouchedRaw.captureSharpening = autoDefault
        let rawCtx = AdjustmentTransferContext(
            identifier: "untouched.ARW",
            isRaw: true,
            defaultCaptureSharpening: autoDefault
        ).withMacCapabilities()

        // previewCapture with committed == nil accepts untouched RAW matching context.defaultCaptureSharpening.
        let previewPayload = try AdjustmentTransfer.previewCapture(
            scope: .custom([], includeCaptureSharpening: true),
            snapshot: PhotoEditState(settings: untouchedRaw, filmID: ""),
            committed: nil,
            context: rawCtx
        )
        XCTAssertEqual(previewPayload.captureSharpening, autoDefault)

        // Mismatched captureSharpening on uncommitted RAW still requires preflight.
        var editedRaw = untouchedRaw
        editedRaw.captureSharpening = CaptureSharpeningSettings(enabled: true, radiusMode: .manual, radius: 1.25)
        XCTAssertThrowsError(try AdjustmentTransfer.previewCapture(
            scope: .custom([], includeCaptureSharpening: true),
            snapshot: PhotoEditState(settings: editedRaw, filmID: ""),
            committed: nil,
            context: rawCtx
        )) { error in
            XCTAssertEqual(error as? AdjustmentTransferError, .draftRequiresPreflight)
        }

        // X3F uncommitted snapshot expects v4LegacyDefault, not autoDefault.
        let x3fCtx = AdjustmentTransferContext(
            identifier: "sample.X3F",
            isRaw: true,
            sourceIsX3f: true,
            defaultCaptureSharpening: autoDefault
        ).withMacCapabilities()
        var untouchedX3f = Adjustments()
        untouchedX3f.captureSharpening = autoDefault
        XCTAssertThrowsError(try AdjustmentTransfer.previewCapture(
            scope: .all,
            snapshot: PhotoEditState(settings: untouchedX3f, filmID: ""),
            committed: nil,
            context: x3fCtx
        )) { error in
            XCTAssertEqual(error as? AdjustmentTransferError, .draftRequiresPreflight)
        }

        // Capture sharpening-only payload and combined (exposure + capture sharpening) payload.
        let csOnlyPayload = try AdjustmentTransfer.capture(
            scope: .custom([], includeCaptureSharpening: true),
            snapshot: PhotoEditState(settings: editedRaw, filmID: ""),
            context: rawCtx
        )
        var editedWithExposure = editedRaw
        editedWithExposure.exposure = 0.75
        let combinedPayload = try AdjustmentTransfer.capture(
            scope: .custom([.exposure], includeCaptureSharpening: true),
            snapshot: PhotoEditState(settings: editedWithExposure, filmID: ""),
            context: rawCtx
        )

        var hdrTargetSettings = Adjustments()
        hdrTargetSettings.hdr = HDRSettings()
        let hdrTarget = PhotoEditState(settings: hdrTargetSettings, filmID: "")

        // Bayer Camera RAW HDR v4 accepts capture_sharpening-only paste.
        let bayerHDRCtx = AdjustmentTransferContext(
            identifier: "bayer.ARW",
            isRaw: true,
            sourceSupportsCameraHDR: true,
            sourceIsBayerHDR: true,
            sourceIsX3f: false
        )
        let pastedBayerHDR = try AdjustmentTransfer.prepare(payload: csOnlyPayload, target: hdrTarget, context: bayerHDRCtx)
        XCTAssertEqual(pastedBayerHDR.settings.captureSharpening, editedRaw.captureSharpening)

        // ProRAW HDR, X3F HDR, Raster HDR, and v3 Camera RAW HDR reject sole capture_sharpening paste.
        let proRAWHDRCtx = AdjustmentTransferContext(
            identifier: "proraw.DNG",
            isRaw: true,
            sourceSupportsCameraHDR: true,
            sourceIsBayerHDR: false
        )
        let x3fHDRCtx = AdjustmentTransferContext(
            identifier: "x3f.X3F",
            isRaw: true,
            sourceSupportsCameraHDR: true,
            sourceIsBayerHDR: true,
            sourceIsX3f: true
        )
        let rasterHDRCtx = AdjustmentTransferContext(
            identifier: "uhdr.JPG",
            isRaw: false,
            sourceIsHDR: true
        )
        var hdrV3Settings = hdrTargetSettings
        hdrV3Settings.processing = .v3
        let hdrV3Target = PhotoEditState(settings: hdrV3Settings, filmID: "")

        for (label, target, ctx) in [
            ("ProRAW HDR", hdrTarget, proRAWHDRCtx),
            ("X3F HDR", hdrTarget, x3fHDRCtx),
            ("Raster HDR", hdrTarget, rasterHDRCtx),
            ("Camera RAW HDR v3", hdrV3Target, bayerHDRCtx),
        ] {
            XCTAssertThrowsError(try AdjustmentTransfer.prepare(payload: csOnlyPayload, target: target, context: ctx), label) { error in
                guard case .incompatible = error as? AdjustmentTransferError else {
                    return XCTFail("\(label): expected .incompatible, got \(error)")
                }
            }
            // Combined payload applies exposure while preserving captureSharpening untouched.
            let combinedResult = try AdjustmentTransfer.prepare(payload: combinedPayload, target: target, context: ctx)
            XCTAssertEqual(combinedResult.settings.hdr?.exposure, 0.75, label)
            XCTAssertEqual(combinedResult.settings.captureSharpening, target.settings.captureSharpening, label)
        }

        // SDR X3F skips captureSharpening without throwing or mutating.
        let sdrX3fTarget = PhotoEditState(settings: Adjustments(), filmID: "")
        let sdrX3fApplied = try AdjustmentTransfer.prepare(payload: csOnlyPayload, target: sdrX3fTarget, context: x3fCtx)
        XCTAssertEqual(sdrX3fApplied, sdrX3fTarget)

        // EditorAdjustmentRules HDR reset excludes ProRAW HDR and X3F while supporting Camera RAW HDR v4.
        var hdrEdited = Adjustments()
        hdrEdited.hdr = HDRSettings()
        hdrEdited.hdr?.exposure = 1.25
        hdrEdited.captureSharpening = CaptureSharpeningSettings(enabled: true, radiusMode: .manual, radius: 1.30)
        let hdrEditedSnap = PhotoEditState(settings: hdrEdited, filmID: "")

        let cameraRawHDRRuleCtx = EditorAdjustmentContext(
            isRaw: true, defaultExposureMode: .preview, neutralFilmID: "",
            analogAvailable: true, defaultCaptureSharpening: autoDefault, isX3f: false, isCameraRawHDR: true
        )
        let proRAWHDRRuleCtx = EditorAdjustmentContext(
            isRaw: true, defaultExposureMode: .preview, neutralFilmID: "",
            analogAvailable: true, defaultCaptureSharpening: autoDefault, isX3f: false, isCameraRawHDR: false
        )
        let x3fHDRRuleCtx = EditorAdjustmentContext(
            isRaw: true, defaultExposureMode: .preview, neutralFilmID: "",
            analogAvailable: true, defaultCaptureSharpening: autoDefault, isX3f: true, isCameraRawHDR: true
        )

        XCTAssertTrue(EditorAdjustmentRules.isModified(scope: .tool(.captureSharpening), snapshot: hdrEditedSnap, context: cameraRawHDRRuleCtx))
        guard case .candidate(let resetCameraHDRCS) = EditorAdjustmentRules.prepareReset(scope: .tool(.captureSharpening), snapshot: hdrEditedSnap, context: cameraRawHDRRuleCtx) else {
            return XCTFail("Camera RAW HDR v4 must reset captureSharpening")
        }
        XCTAssertEqual(resetCameraHDRCS.settings.captureSharpening, autoDefault)

        XCTAssertFalse(EditorAdjustmentRules.isModified(scope: .tool(.captureSharpening), snapshot: hdrEditedSnap, context: proRAWHDRRuleCtx))
        XCTAssertEqual(EditorAdjustmentRules.prepareReset(scope: .tool(.captureSharpening), snapshot: hdrEditedSnap, context: proRAWHDRRuleCtx), .unchanged)
        guard case .candidate(let resetProRAWAll) = EditorAdjustmentRules.prepareReset(scope: .all, snapshot: hdrEditedSnap, context: proRAWHDRRuleCtx) else {
            return XCTFail("ProRAW HDR reset all must still reset HDR exposure")
        }
        XCTAssertEqual(resetProRAWAll.settings.hdr?.exposure, 0)
        XCTAssertEqual(resetProRAWAll.settings.captureSharpening, hdrEdited.captureSharpening, "ProRAW HDR reset all must not overwrite captureSharpening")

        XCTAssertFalse(EditorAdjustmentRules.isModified(scope: .tool(.captureSharpening), snapshot: hdrEditedSnap, context: x3fHDRRuleCtx))
        XCTAssertEqual(EditorAdjustmentRules.prepareReset(scope: .tool(.captureSharpening), snapshot: hdrEditedSnap, context: x3fHDRRuleCtx), .unchanged)
        guard case .candidate(let resetX3fAll) = EditorAdjustmentRules.prepareReset(scope: .all, snapshot: hdrEditedSnap, context: x3fHDRRuleCtx) else {
            return XCTFail("X3F HDR reset all must still reset HDR exposure")
        }
        XCTAssertEqual(resetX3fAll.settings.captureSharpening, hdrEdited.captureSharpening, "X3F HDR reset all must not overwrite captureSharpening")
    }
}
