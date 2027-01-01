import CryptoKit
import Foundation
import XCTest
@testable import RawLabKit
@testable import RawLabNativeTypes

final class RawDetailEncodingTests: XCTestCase {
    private static let preChangeV3RFB1SHA256 = "5752cae6f6a1f35f4db757230ff0d390f3a4b2e10a7cb677a6601e4e2c756f80"
    private static let preChangeV3SessionSHA256 = "e773473e9689b13bb64b3cef7217d285cba7704f583cb99f7991ea49a883c021"
    private static let preChangeV3RecipeSHA256 = "f48108f4c6f6ead98661fe0f871c8a8afd60e67c702bfb1207eb94814a45ab7d"
    private static let rawDetailTag: UInt16 = 0x000B
    private static let processingVersionTag: UInt16 = 0x0002
    private static let schemaVersionTag: UInt16 = 0x0001

    private func settings(_ processing: ProcessingIdentity, rawDetail: Bool = true) -> Adjustments {
        var s = Adjustments()
        s.processing = processing
        s.exposureMode = .preview
        s.rawDetail = rawDetail
        s.exposure = 0.5
        s.contrast = 1.2
        return s
    }

    private func sha256(_ data: Data) -> String {
        SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
    }

    private func json(_ text: String) throws -> [String: Any] {
        try XCTUnwrap(JSONSerialization.jsonObject(with: Data(text.utf8)) as? [String: Any])
    }

    private func records(_ frame: Data) -> [(tag: UInt16, value: UInt32?)] {
        func u16(_ o: Int) -> UInt16 { UInt16(frame[o]) | (UInt16(frame[o + 1]) << 8) }
        func u32(_ o: Int) -> UInt32 { (0..<4).reduce(UInt32(0)) { $0 | (UInt32(frame[o + $1]) << (8 * UInt32($1))) } }
        let count = Int(u32(8))
        var offset = 16
        var out: [(UInt16, UInt32?)] = []
        for _ in 0..<count {
            let tag = u16(offset), type = frame[offset + 2], length = Int(u32(offset + 4))
            out.append((tag, type == 1 && length == 4 ? u32(offset + 8) : nil))
            offset += 8 + length
        }
        return out
    }

    private func value(_ frame: Data, _ tag: UInt16) -> UInt32?? {
        records(frame).first { $0.tag == tag }.map { $0.value }
    }

    func testV3EncodingsAreByteIdenticalToPreChange() throws {
        let v3 = settings(.v3)
        XCTAssertEqual(sha256(RFB1ParamEncoder.encodeFullSnapshot(try RFB1Snapshot.sdr(v3))), Self.preChangeV3RFB1SHA256)
        XCTAssertEqual(sha256(Data(try v3.sdrSessionStateJSON().utf8)), Self.preChangeV3SessionSHA256)
        XCTAssertEqual(sha256(Data(try v3.canonicalParamsJSON().utf8)), Self.preChangeV3RecipeSHA256)
    }

    func testV4DetailOnOnlyChangesTheProcessingVersion() throws {
        let v3 = settings(.v3), v4 = settings(.v4)
        let marker = (#""version":3"#, #""version":4"#)
        XCTAssertEqual(try v4.sdrSessionStateJSON(),
                       try v3.sdrSessionStateJSON().replacingOccurrences(of: marker.0, with: marker.1))
        XCTAssertEqual(try v4.canonicalParamsJSON(),
                       try v3.canonicalParamsJSON().replacingOccurrences(of: marker.0, with: marker.1))
        let frame = RFB1ParamEncoder.encodeFullSnapshot(try RFB1Snapshot.sdr(v4))
        XCTAssertNil(value(frame, Self.rawDetailTag), "detail on is the default and is not sent in full snapshots")
        XCTAssertEqual(value(frame, Self.processingVersionTag), .some(4))
    }

    func testV4DetailOffEncodesRawDetailOffAtSchema23() throws {
        let off = settings(.v4, rawDetail: false)
        for text in [try off.sdrSessionStateJSON(), try off.canonicalParamsJSON()] {
            let root = try json(text)
            XCTAssertEqual(root["raw_detail"] as? String, "off")
            XCTAssertEqual(root["schema_version"] as? Int, 23)
        }
        let snapshot = try RFB1Snapshot.sdr(off)
        XCTAssertEqual(snapshot.schemaVersion, 23)
        let frame = RFB1ParamEncoder.encodeFullSnapshot(snapshot)
        XCTAssertEqual(value(frame, Self.rawDetailTag), .some(0))
        XCTAssertEqual(value(frame, Self.schemaVersionTag), .some(23))
        let raster = try off.sdrSessionStateJSON(isRaster: true)
        XCTAssertNil(try json(raster)["raw_detail"])
        let rasterFrame = RFB1ParamEncoder.encodeFullSnapshot(try RFB1Snapshot.sdr(off, isRaster: true))
        XCTAssertNil(value(rasterFrame, Self.rawDetailTag))
    }

    func testPatchesCarryRawDetailWheneverItChanges() throws {
        let on = try RFB1Snapshot.sdr(settings(.v4))
        let off = try RFB1Snapshot.sdr(settings(.v4, rawDetail: false))
        let turnOff = try XCTUnwrap(RFB1ParamEncoder.encodePatch(from: on, to: off))
        XCTAssertEqual(value(turnOff, Self.rawDetailTag), .some(0))
        let turnOn = try XCTUnwrap(RFB1ParamEncoder.encodePatch(from: off, to: on))
        XCTAssertEqual(value(turnOn, Self.rawDetailTag), .some(1), "turning detail back on must be explicit")

        var downgraded = settings(.v4, rawDetail: false)
        downgraded.processing = .v3
        let toV3 = try XCTUnwrap(RFB1ParamEncoder.encodePatch(from: off, to: try RFB1Snapshot.sdr(downgraded)))
        XCTAssertEqual(value(toV3, Self.processingVersionTag), .some(3))
        XCTAssertEqual(value(toV3, Self.rawDetailTag), .some(1), "v4 off -> v3 must also send RawDetail = 1")

        var exposure = settings(.v4, rawDetail: false)
        exposure.exposure = 0.75
        let unrelated = try XCTUnwrap(RFB1ParamEncoder.encodePatch(from: off, to: try RFB1Snapshot.sdr(exposure)))
        XCTAssertNil(value(unrelated, Self.rawDetailTag), "an unchanged choice is not resent")
    }

    func testRFB1EncodesPreviewDisplayAs3AndCoreEnumMatches() throws {
        XCTAssertEqual(ExposureMode.scene.core, SONY2FUJI_EXPOSURE_SCENE)
        XCTAssertEqual(ExposureMode.preview.core, SONY2FUJI_EXPOSURE_PREVIEW)
        XCTAssertEqual(ExposureMode.sensor.core, SONY2FUJI_EXPOSURE_SENSOR)
        XCTAssertEqual(ExposureMode.previewDisplay.core, SONY2FUJI_EXPOSURE_PREVIEW_DISPLAY)

        let fresh = Adjustments()
        let snap = try RFB1Snapshot.sdr(fresh, isRaster: false)
        XCTAssertEqual(snap.exposureMode, 3)
        XCTAssertLessThanOrEqual(snap.schemaVersion, 28)
        let frame = RFB1ParamEncoder.encodeFullSnapshot(snap)
        XCTAssertEqual(value(frame, 0x0201), .some(3))

        let rasterSnap = try RFB1Snapshot.sdr(fresh, isRaster: true)
        XCTAssertEqual(rasterSnap.exposureMode, 2)

        var legacy = Adjustments()
        legacy.exposureMode = .preview
        let legacySnap = try RFB1Snapshot.sdr(legacy, isRaster: false)
        XCTAssertEqual(legacySnap.exposureMode, 1)
        let patch = try XCTUnwrap(RFB1ParamEncoder.encodePatch(from: legacySnap, to: snap))
        XCTAssertEqual(value(patch, 0x0201), .some(3))
    }
}
