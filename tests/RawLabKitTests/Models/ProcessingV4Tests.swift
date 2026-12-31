import Foundation
import XCTest
@testable import RawLabKit
@testable import RawLabNativeTypes

final class ProcessingV4Tests: XCTestCase {
    private static let preChangeMacV3 = #"{"filmID":"builtin:provia.cube","settings":{"aiDenoiseEnabled":false,"contrast":19.999999999999996,"exposure":0.5,"exposureMode":"匹配内嵌预览","highlights":0,"masterRecipeSettingsVersion":3,"processing":{"family":"rawlab","quality":"standard","version":3},"rawNoiseReduction":0,"saturation":0,"shadows":0,"sharpening":0,"strength":1,"supportsRawNoiseReduction":false,"temperature":6500,"tint":0,"toneCurve":0,"whiteBalanceMode":"拍摄时设置","x3fMode":"normal-v1"}}"#
    private static let preChangeCanonicalV3 = #"{"filmID":"builtin:provia.cube","settings":{"aiDenoiseEnabled":false,"chromaNoiseReduction":0,"contrast":1.2,"exposure":0.5,"exposureMode":"preview","highlights":0,"masterRecipeSettingsVersion":3,"processing":{"family":"rawlab","quality":"standard","version":3},"rawNoiseReduction":0,"saturation":1,"settingsVersion":2,"shadows":0,"sharpening":0,"strength":1,"supportsRawNoiseReduction":false,"temperature":6500,"tint":0,"toneCurve":0,"waveletNoiseReduction":{"chroma":46,"coarse":50,"enabled":false,"luma":0,"preset":"detail"},"whiteBalanceMode":"camera","x3fMode":"normal-v1"}}"#

    private var root: URL!

    override func setUpWithError() throws {
        root = FileManager.default.temporaryDirectory
            .appendingPathComponent("rawlab-v4-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        if let root { try? FileManager.default.removeItem(at: root) }
    }

    private func encode(_ settings: Adjustments, legacyV1: Bool) throws -> String {
        let data = try EditRecordCodec.encoder(legacyV1: legacyV1)
            .encode(PhotoEditState(settings: settings, filmID: "builtin:provia.cube"))
        return String(decoding: data, as: UTF8.self)
    }

    private func decode(_ json: String, flavor: Adjustments.LegacyWireFlavor = .mac) throws -> PhotoEditState {
        try EditRecordCodec.decoder(flavor: flavor).decode(PhotoEditState.self, from: Data(json.utf8))
    }

    func testNewEditDefaultsToV5WithDetailOn() {
        XCTAssertEqual(ProcessingIdentity.current, .v5)
        XCTAssertEqual(ProcessingIdentity.v3.version, 3)
        XCTAssertEqual(ProcessingIdentity.v4.version, 4)
        XCTAssertEqual(ProcessingIdentity.legacy.version, 1)
        XCTAssertEqual(ProcessingIdentity.c5.version, 2)
        let fresh = Adjustments()
        XCTAssertEqual(fresh.processing, .v5)
        XCTAssertTrue(fresh.rawDetail)
    }

    /// 新照片默认值改变后，已有记录仍按记录里的版本；没写版本号的旧记录按最早的版本。
    func testStoredRecordsKeepTheirProcessingWhenTheDefaultChanges() throws {
        for flavor in [Adjustments.LegacyWireFlavor.mac, .ios] {
            let unversioned = try decode(#"{"filmID":"","settings":{"exposure":0.5}}"#, flavor: flavor)
            XCTAssertEqual(unversioned.settings.processing, .legacy)
            for identity in [ProcessingIdentity.legacy, .c5, .v3, .v4] {
                let record = try decode(#"{"filmID":"","settings":{"exposure":0.5,"processing":{"family":"rawlab","quality":"standard","version":\#(identity.version)}}}"#, flavor: flavor)
                XCTAssertEqual(record.settings.processing, identity)
                XCTAssertEqual(record.settings.waveletNoiseReduction, WaveletDenoiseSettings())
            }
        }
    }

    func testProcessingIdentityDecodesV5AndRejectsV6() throws {
        let v4 = try JSONDecoder().decode(ProcessingIdentity.self,
            from: Data(#"{"family":"rawlab","quality":"standard","version":4}"#.utf8))
        XCTAssertEqual(v4, .v4)
        let v5 = try JSONDecoder().decode(ProcessingIdentity.self,
            from: Data(#"{"family":"rawlab","quality":"standard","version":5}"#.utf8))
        XCTAssertEqual(v5, .v5)
        XCTAssertThrowsError(try JSONDecoder().decode(ProcessingIdentity.self,
            from: Data(#"{"family":"rawlab","quality":"standard","version":6}"#.utf8)))
    }

    func testProcessingV5CoreHeaderConsistencyRoundTripFrontEndAndTransfer() throws {
        // 1) Core header consistency + new edits use v5.
        XCTAssertEqual(ProcessingIdentity.maxSupportedVersion, Int(SONY2FUJI_PROCESSING_BASIC_V5.rawValue))
        XCTAssertEqual(ProcessingIdentity.v5.core, SONY2FUJI_PROCESSING_BASIC_V5)
        XCTAssertEqual(ProcessingIdentity.current, .v5)
        XCTAssertTrue(ProcessingIdentity.v5.supportsRawFrontEndV4)
        XCTAssertTrue(ProcessingIdentity.v4.supportsRawFrontEndV4)
        XCTAssertFalse(ProcessingIdentity.v3.supportsRawFrontEndV4)
        XCTAssertFalse(ProcessingIdentity.c5.supportsRawFrontEndV4)
        XCTAssertFalse(ProcessingIdentity.legacy.supportsRawFrontEndV4)
        XCTAssertTrue(SONY2FUJI_PROCESSING_BASIC_V5.supportsRawFrontEndV4)
        XCTAssertTrue(SONY2FUJI_PROCESSING_FRONTEND_V4.supportsRawFrontEndV4)
        XCTAssertFalse(SONY2FUJI_PROCESSING_BASIC_V3.supportsRawFrontEndV4)
        XCTAssertEqual(BatchJournalVersionKey.processing.maxSupportedVersion, ProcessingIdentity.maxSupportedVersion)

        // 2) v5 round-trip preserves captureSharpening and inputProfile; switching 4<->5 keeps them, 5->3 clears them.
        var v5 = Adjustments()
        v5.processing = .v5
        v5.captureSharpening = CaptureSharpeningSettings(enabled: true, radiusMode: .manual, radius: 1.05, thresholdMode: .manual, threshold: 12, iterations: 4, antiRinging: false, cornerBoost: 0.2)
        v5.inputProfile = CameraInputProfileSettings(source: .dngEmbedded, dngProfileIndex: 1, profileName: "Camera Standard")
        for legacyV1 in [true, false] {
            let encoded = try encode(v5, legacyV1: legacyV1)
            let decoded = try decode(encoded)
            XCTAssertEqual(decoded.settings.processing, .v5)
            XCTAssertEqual(decoded.settings.captureSharpening, v5.captureSharpening)
            XCTAssertEqual(decoded.settings.inputProfile, v5.inputProfile)
        }
        v5.processing = .v4
        XCTAssertEqual(v5.captureSharpening.radiusMode, .manual)
        XCTAssertNotNil(v5.inputProfile)
        v5.processing = .v5
        XCTAssertEqual(v5.captureSharpening.radiusMode, .manual)
        XCTAssertNotNil(v5.inputProfile)
        v5.processing = .v3
        XCTAssertEqual(v5.captureSharpening, .v4LegacyDefault)
        XCTAssertNil(v5.inputProfile)

        // 3) UI/editing front-end capability rules hold for v5.
        v5.processing = .v5
        XCTAssertTrue(EditorAdjustmentRules.showsRawDetailToggle(isRawSource: true, isX3fSource: false, settings: v5))
        XCTAssertTrue(EditorAdjustmentRules.showsCaptureSharpeningControls(isRawSource: true, isX3fSource: false, settings: v5))
        XCTAssertTrue(EditorAdjustmentRules.showsCameraInputProfileControls(isRawSource: true, isX3fSource: false, settings: v5))

        // 4) CanonicalEditRecipe + RFB1 preserve v5 for both SDR and HDR camera development.
        let sessionJSON = CanonicalEditRecipe.processingSessionStateJSON(processingVersion: 5)
        XCTAssertTrue(sessionJSON.contains("\"version\":5"), sessionJSON)
        let hdr = HDRSettings()
        let hdrSnap = try RFB1Snapshot.hdr(
            hdr,
            inputType: "raw",
            camera: hdr.cameraDevelopmentSettings,
            cameraProfileURL: nil,
            cameraProcessingVersion: 5,
            useCameraAI: false,
            cameraRawDetail: false,
            cameraCaptureSharpening: CaptureSharpeningSettings(enabled: false)
        )
        XCTAssertEqual(hdrSnap.hdrCamDevProcessingVersion, 5)
        XCTAssertEqual(hdrSnap.hdrCamDevRawDetail, 0)

        // 5) AdjustmentTransfer supports v5 source & target, keeps captureSharpening, and notifies on v4<->v5 mismatch.
        var srcV5 = Adjustments()
        srcV5.processing = .v5
        srcV5.exposure = 0.4
        srcV5.captureSharpening = CaptureSharpeningSettings(enabled: true, radiusMode: .auto)
        var targetV4 = Adjustments()
        targetV4.processing = .v4
        var notices: [AdjustmentTransferNotice] = []
        let srcCtx = AdjustmentTransferContext(identifier: "src-v5.ARW", isRaw: true, defaultExposureMode: .previewDisplay)
        let dstCtx = AdjustmentTransferContext(identifier: "dst-v4.ARW", isRaw: true, defaultExposureMode: .previewDisplay,
                                               transferNotices: { notices.append($0) })
        let payload = try AdjustmentTransfer.capture(
            scope: .all(includeCaptureSharpening: true),
            snapshot: PhotoEditState(settings: srcV5, filmID: ""),
            context: srcCtx
        )
        XCTAssertEqual(payload.source.processingVersion, 5)
        XCTAssertEqual(payload.captureSharpening, srcV5.captureSharpening)
        let pastedToV4 = try AdjustmentTransfer.prepare(payload: payload, target: PhotoEditState(settings: targetV4, filmID: ""), context: dstCtx)
        XCTAssertEqual(pastedToV4.settings.processing, .v4)
        XCTAssertEqual(pastedToV4.settings.captureSharpening, srcV5.captureSharpening)
        XCTAssertTrue(notices.contains(.retainedTargetProcessingVersion))
        var targetV5 = Adjustments()
        targetV5.processing = .v5
        let pastedToV5 = try AdjustmentTransfer.prepare(payload: payload, target: PhotoEditState(settings: targetV5, filmID: ""), context: srcCtx)
        XCTAssertEqual(pastedToV5.settings.processing, .v5)
        XCTAssertEqual(pastedToV5.settings.captureSharpening, srcV5.captureSharpening)
        XCTAssertThrowsError(try AdjustmentTransferPayload(
            source: .init(identifier: "bad.ARW", isRaw: true, processingVersion: 6, recipe: nil),
            values: ["light.exposure": .number(0.2)]
        ))
    }

    func testRawDetailFalseRoundTripsAndAbsentKeyDecodesOn() throws {
        for legacyV1 in [true, false] {
            var off = Adjustments()
            off.rawDetail = false
            let json = try encode(off, legacyV1: legacyV1)
            XCTAssertTrue(json.contains(#""rawDetail":false"#), json)
            XCTAssertFalse(try decode(json).settings.rawDetail)

            let on = try encode(Adjustments(), legacyV1: legacyV1)
            XCTAssertFalse(on.contains("rawDetail"), "detail on is the default and is not persisted")
            XCTAssertTrue(try decode(on).settings.rawDetail)
        }
    }

    func testV3RecordsReencodeByteIdenticalToPreChangeFixture() throws {
        var v3 = Adjustments()
        v3.processing = .v3
        v3.exposureMode = .preview
        v3.exposure = 0.5
        v3.contrast = 1.2
        XCTAssertEqual(try encode(v3, legacyV1: true), Self.preChangeMacV3)
        XCTAssertEqual(try encode(v3, legacyV1: false), Self.preChangeCanonicalV3)
        XCTAssertEqual(try encode(try decode(Self.preChangeMacV3).settings, legacyV1: true), Self.preChangeMacV3)
        XCTAssertEqual(try encode(try decode(Self.preChangeCanonicalV3).settings, legacyV1: false),
                       Self.preChangeCanonicalV3)
        XCTAssertTrue(try decode(Self.preChangeMacV3).settings.rawDetail)
    }

    func testLeavingV4ResetsRawDetailInTheSameMutation() {
        for target in [ProcessingIdentity.v3, .c5, .legacy] {
            var settings = Adjustments()
            settings.rawDetail = false
            settings.processing = target
            XCTAssertTrue(settings.rawDetail, "core rejects raw_detail off with v\(target.version)")
        }
        var settings = Adjustments()
        settings.rawDetail = false
        settings.processing = .v4
        XCTAssertFalse(settings.rawDetail, "staying on v4 keeps the choice")
    }

    func testResetAllAndNeutralSettingsResetCaptureSharpening() {
        var settings = Adjustments()
        settings.rawDetail = false
        settings.exposure = 1
        XCTAssertTrue(settings.neutralSettings.rawDetail)
        XCTAssertTrue(settings.neutralGeometrySettings.rawDetail)
        XCTAssertFalse(settings.isDefault)
        settings.resetAll()
        XCTAssertTrue(settings.rawDetail)
        XCTAssertEqual(settings.captureSharpening, .v4LegacyDefault)
        XCTAssertEqual(settings.processing, .v5)
        XCTAssertEqual(settings.exposure, 0)
        XCTAssertTrue(settings.isDefault)
    }

    func testResetAllWithCameraWhiteBalanceResetsCaptureSharpeningToContextDefault() throws {
        var settings = Adjustments()
        settings.rawDetail = false
        settings.exposure = 1
        settings.resolveWhiteBalance(WhiteBalance(temperature: 5200, tint: 4))
        let context = EditorAdjustmentContext(isRaw: true, defaultExposureMode: .preview, cameraTemperature: 5200,
                                              cameraTint: 4, requireCameraWhiteBalanceForColorReset: true,
                                              analogAvailable: false)
        guard case .candidate(let reset) = EditorAdjustmentRules.prepareReset(
            scope: .all, snapshot: PhotoEditState(settings: settings, filmID: ""), context: context) else {
            return XCTFail("reset all must produce a candidate")
        }
        XCTAssertEqual(reset.settings.exposure, 0)
        XCTAssertEqual(reset.settings.processing, .v5)
        XCTAssertEqual(reset.settings.captureSharpening, context.defaultCaptureSharpening)
        XCTAssertEqual(EditorAdjustmentRules.prepareReset(scope: .all, snapshot: reset, context: context), .unchanged)
    }

    func testStoredRawDetailFalseWithV3RepairsToOn() throws {
        let json = Self.preChangeMacV3.replacingOccurrences(of: #""rawNoiseReduction":0"#,
                                                             with: #""rawDetail":false,"rawNoiseReduction":0"#)
        let state = try decode(json)
        XCTAssertEqual(state.settings.processing, .v3)
        XCTAssertTrue(state.settings.rawDetail)
        XCTAssertEqual(try encode(state.settings, legacyV1: true), Self.preChangeMacV3)
    }

    func testMigrationReceiptStillTargetsV3() {
        let receipt = ProcessingMigrationReceipt(status: .kept, original: PhotoEditState(settings: Adjustments(), filmID: ""))
        XCTAssertEqual(receipt.targetVersion, ProcessingIdentity.v3.version)
    }

    func testAcceptedMigrationLandsOnV3NotCurrent() throws {
        let store = try MacEditPersistence(directory: root.appendingPathComponent("migration", isDirectory: true))
        let url = root.appendingPathComponent("old.ARW")
        try Data("raw-old".utf8).write(to: url)
        var c5 = Adjustments()
        c5.processing = .c5
        try store.save(url, state: PhotoEditState(settings: c5, filmID: ""))
        let expected = try store.readState(for: url)
        let quality = ProcessingMigrationQuality(rgbRMSE: 0.002, p99Error: 0.01, worstTileRMSE: 0.004,
                                                 detailRMSE: 0.003, evaluations: 8)
        var toCurrent = c5
        toCurrent.processing = .current
        XCTAssertThrowsError(try store.commitProcessingMigration(
            expected: expected, candidate: PhotoEditState(settings: toCurrent, filmID: ""), quality: quality),
            "automatic migration never lands on v4")
        var toV3 = c5
        toV3.processing = .v3
        let migrated = try store.commitProcessingMigration(
            expected: expected, candidate: PhotoEditState(settings: toV3, filmID: ""), quality: quality)
        XCTAssertEqual(migrated.state?.settings.processing, .v3)
    }

    func testMacPersistenceDropsRawDetailWhenTurnedBackOn() throws {
        let store = try MacEditPersistence(directory: root.appendingPathComponent("edits", isDirectory: true))
        let url = root.appendingPathComponent("photo.ARW")
        try Data("raw-fixture".utf8).write(to: url)
        var settings = Adjustments()
        settings.rawDetail = false
        try store.save(url, state: PhotoEditState(settings: settings, filmID: ""))
        XCTAssertEqual(try store.state(for: url)?.settings.rawDetail, false)
        settings.rawDetail = true
        try store.save(url, state: PhotoEditState(settings: settings, filmID: ""))
        XCTAssertEqual(try store.state(for: url)?.settings.rawDetail, true)
        let raw = try Data(contentsOf: root.appendingPathComponent("edits/edits.json"))
        XCTAssertFalse(String(decoding: raw, as: UTF8.self).contains("rawDetail"),
                       "an old rawDetail:false must not survive as an unknown field")
    }

    func testExposureModePersistenceLegacyPreviewPreservedAndPreviewDisplayRoundTrips() throws {
        XCTAssertEqual(ExposureMode.allCases, [.scene, .previewDisplay, .sensor, .preview])
        XCTAssertEqual(Adjustments().exposureMode, .previewDisplay)

        // 1) Legacy records with "preview" / "匹配内嵌预览" / integer 1 stay .preview across read & write.
        let legacyCanonical = try decode(Self.preChangeCanonicalV3)
        XCTAssertEqual(legacyCanonical.settings.exposureMode, .preview)
        XCTAssertEqual(try encode(legacyCanonical.settings, legacyV1: false), Self.preChangeCanonicalV3)

        let legacyChinese = try decode(Self.preChangeMacV3)
        XCTAssertEqual(legacyChinese.settings.exposureMode, .preview)
        XCTAssertEqual(try encode(legacyChinese.settings, legacyV1: true), Self.preChangeMacV3)

        let intDecoded = try JSONDecoder().decode([ExposureMode].self, from: Data("[0,1,2,3]".utf8))
        XCTAssertEqual(intDecoded, [.scene, .preview, .sensor, .previewDisplay])
        XCTAssertThrowsError(try JSONDecoder().decode(ExposureMode.self, from: Data("4".utf8)))

        // 2) PreviewDisplay persists as "preview_display" in both canonical and legacyV1 and survives Mac/iOS stores.
        let fresh = Adjustments()
        let v2Json = try encode(fresh, legacyV1: false)
        XCTAssertTrue(v2Json.contains(#""exposureMode":"preview_display""#))
        XCTAssertEqual(try decode(v2Json).settings.exposureMode, .previewDisplay)
        let v1Json = try encode(fresh, legacyV1: true)
        XCTAssertTrue(v1Json.contains(#""exposureMode":"preview_display""#))
        XCTAssertEqual(try decode(v1Json).settings.exposureMode, .previewDisplay)

        let macStore = try MacEditPersistence(directory: root.appendingPathComponent("mac-exp", isDirectory: true))
        let photoURL = root.appendingPathComponent("exp.ARW")
        try Data("raw".utf8).write(to: photoURL)
        try macStore.save(photoURL, state: PhotoEditState(settings: fresh, filmID: ""))
        XCTAssertEqual(try macStore.state(for: photoURL)?.settings.exposureMode, .previewDisplay)

        var legacyEdit = Adjustments()
        legacyEdit.exposureMode = .preview
        try macStore.save(photoURL, state: PhotoEditState(settings: legacyEdit, filmID: ""))
        let reopenedLegacy = try XCTUnwrap(try macStore.state(for: photoURL))
        XCTAssertEqual(reopenedLegacy.settings.exposureMode, .preview)
        try macStore.save(photoURL, state: reopenedLegacy)
        XCTAssertEqual(try macStore.state(for: photoURL)?.settings.exposureMode, .preview)

        let iosStore = try EditPersistence(directory: root.appendingPathComponent("ios-exp", isDirectory: true))
        let iosId = PhotoIdentity(resourceIdentifier: "ios-exp-photo")
        try iosStore.save(iosId, state: PhotoEditState(settings: fresh))
        XCTAssertEqual(try iosStore.state(for: iosId)?.settings.exposureMode, .previewDisplay)
        try iosStore.save(iosId, state: PhotoEditState(settings: legacyEdit))
        let reopenedIOSLegacy = try XCTUnwrap(try iosStore.state(for: iosId))
        XCTAssertEqual(reopenedIOSLegacy.settings.exposureMode, .preview)
        try iosStore.save(iosId, state: reopenedIOSLegacy)
        XCTAssertEqual(try iosStore.state(for: iosId)?.settings.exposureMode, .preview)

        let int3Raw = Data(#"{"settings":{"exposureMode":3,"settingsVersion":2}}"#.utf8)
        let int3State = try JSONDecoder().decode(PhotoEditState.self, from: int3Raw)
        XCTAssertEqual(int3State.settings.exposureMode, .previewDisplay)
        XCTAssertNoThrow(try EditRecordCodec.validateState(int3State, isMac: false, rawData: int3Raw))
        let int4Raw = Data(#"{"settings":{"exposureMode":4,"settingsVersion":2}}"#.utf8)
        XCTAssertThrowsError(try EditRecordCodec.validateState(int3State, isMac: false, rawData: int4Raw))
    }
}
