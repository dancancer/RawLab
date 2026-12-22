import Foundation
import XCTest
@testable import RawLabKit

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

    func testNewEditDefaultsToV4WithDetailOn() {
        XCTAssertEqual(ProcessingIdentity.current, .v4)
        XCTAssertEqual(ProcessingIdentity.v3.version, 3)
        XCTAssertEqual(ProcessingIdentity.v4.version, 4)
        XCTAssertEqual(ProcessingIdentity.legacy.version, 1)
        XCTAssertEqual(ProcessingIdentity.c5.version, 2)
        let fresh = Adjustments()
        XCTAssertEqual(fresh.processing, .v4)
        XCTAssertTrue(fresh.rawDetail)
    }

    func testProcessingIdentityDecodesV4AndRejectsV5() throws {
        let v4 = try JSONDecoder().decode(ProcessingIdentity.self,
            from: Data(#"{"family":"rawlab","quality":"standard","version":4}"#.utf8))
        XCTAssertEqual(v4, .v4)
        XCTAssertThrowsError(try JSONDecoder().decode(ProcessingIdentity.self,
            from: Data(#"{"family":"rawlab","quality":"standard","version":5}"#.utf8)))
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
        XCTAssertEqual(settings.processing, .v4)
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
        XCTAssertEqual(reset.settings.processing, .v4)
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
}
