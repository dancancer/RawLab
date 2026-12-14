import XCTest
@testable import RawLabKit
@testable import RawLabNativeTypes

final class CameraInputProfileTests: XCTestCase {
    private static let sampleSHA = String(repeating: "a", count: 64)
    private static let sampleSHAB = String(repeating: "b", count: 64)

    // Minimal RFB1 TLV parser for asserting exact wire tags in tests.
    private func parseRFB1Tags(_ frame: Data) -> [UInt16: (type: UInt8, flags: UInt8, payload: Data)] {
        var result: [UInt16: (UInt8, UInt8, Data)] = [:]
        guard frame.count >= 16 else { return result }
        var offset = 16
        while offset + 8 <= frame.count {
            let tag = UInt16(frame[offset]) | (UInt16(frame[offset + 1]) << 8)
            let valType = frame[offset + 2]
            let flags = frame[offset + 3]
            let len = Int((0..<4).reduce(UInt32(0)) { $0 | (UInt32(frame[offset + 4 + $1]) << (8 * UInt32($1))) })
            offset += 8
            guard offset + len <= frame.count else { break }
            result[tag] = (valType, flags, frame.subdata(in: offset..<(offset + len)))
            offset += len
        }
        return result
    }

    private func u32(_ entry: (type: UInt8, flags: UInt8, payload: Data)?) -> UInt32? {
        guard let e = entry, e.payload.count == 4 else { return nil }
        return e.payload.withUnsafeBytes { $0.load(as: UInt32.self).littleEndian }
    }

    func testSettingsValidationAndFlags() {
        let validDcp = CameraInputProfileSettings(
            source: .dcpFile,
            sha256: Self.sampleSHA,
            profileName: "Camera Standard",
            uniqueCameraModel: "SONY ILCE-7RM5",
            hueSatMap: true,
            lookTable: false,
            toneCurve: true
        )
        XCTAssertTrue(validDcp.isValid)
        XCTAssertEqual(validDcp.flagBitmask, 0x05)

        let upperSha = CameraInputProfileSettings(source: .dcpFile, sha256: String(repeating: "A", count: 64))
        XCTAssertFalse(upperSha.isValid)

        let dcpWithIndex = CameraInputProfileSettings(source: .dcpFile, sha256: Self.sampleSHA, dngProfileIndex: 0)
        XCTAssertFalse(dcpWithIndex.isValid)

        let validDng = CameraInputProfileSettings(source: .dngEmbedded, dngProfileIndex: 0)
        XCTAssertTrue(validDng.isValid)
        XCTAssertEqual(validDng.flagBitmask, 0x03)

        let outOfRangeDng = CameraInputProfileSettings(source: .dngEmbedded, dngProfileIndex: 1025)
        XCTAssertFalse(outOfRangeDng.isValid)
    }

    func testAdjustmentsLifecyclePersistenceAndNoResurrection() throws {
        var adj = Adjustments()
        adj.processing = .v4
        let profile = CameraInputProfileSettings(
            source: .dcpFile,
            sha256: Self.sampleSHA,
            profileName: "Camera Neutral",
            uniqueCameraModel: "SONY ILCE-7RM5"
        )
        adj.inputProfile = profile

        // neutralSettings and resetAll preserve inputProfile (processing identity)
        XCTAssertEqual(adj.neutralSettings.inputProfile, profile)
        var resetCopy = adj
        resetCopy.exposure = 1.5
        resetCopy.resetAll()
        XCTAssertEqual(resetCopy.inputProfile, profile)

        // EditorAdjustmentRules.prepareReset(.all) with requireCameraWhiteBalanceForColorReset == true (macOS Reset All) preserves inputProfile
        var macEdited = adj
        macEdited.exposure = 1.25
        let macCtx = EditorAdjustmentContext(
            isRaw: true,
            defaultExposureMode: .preview,
            cameraTemperature: 5500,
            cameraTint: 0,
            neutralFilmID: nil,
            requireCameraWhiteBalanceForColorReset: true,
            analogAvailable: true
        )
        switch EditorAdjustmentRules.prepareReset(.all, snapshot: PhotoEditState(settings: macEdited, filmID: ""), context: macCtx) {
        case .candidate(let resetState, _):
            XCTAssertEqual(resetState.settings.inputProfile, profile, "Mac Reset All must preserve inputProfile")
        default:
            XCTFail("Expected .candidate for Mac Reset All")
        }

        // resolvedForRaster clears inputProfile
        XCTAssertNil(adj.resolvedForRaster.inputProfile)

        // Leaving v4 clears inputProfile in the same mutation
        var leaving = adj
        leaving.processing = .v3
        XCTAssertNil(leaving.inputProfile)

        // JSON persistence round-trip and clear without unknown-field resurrection
        let stateWithProfile = PhotoEditState(settings: adj, filmID: "")
        let encodedWith = try JSONEncoder().encode(stateWithProfile)
        let decodedWith = try JSONDecoder().decode(PhotoEditState.self, from: encodedWith)
        XCTAssertEqual(decodedWith.settings.inputProfile, profile)

        var clearedAdj = adj
        clearedAdj.inputProfile = nil
        let clearedData = try JSONEncoder().encode(PhotoEditState(settings: clearedAdj, filmID: ""))
        let merged = EditRecordCodec.mergingUnknownFields(from: encodedWith, into: clearedData, hasIdentityWrapper: false)
        let decodedCleared = try JSONDecoder().decode(PhotoEditState.self, from: merged)
        XCTAssertNil(decodedCleared.settings.inputProfile, "clearing inputProfile must not resurrect from unknown fields")
    }

    func testCanonicalEditRecipeV25AndX3fNormalization() throws {
        var adj = Adjustments()
        adj.processing = .v4
        adj.x3fMode = .normal // Default for all RAWs in Swift
        adj.inputProfile = CameraInputProfileSettings(
            source: .dcpFile,
            sha256: Self.sampleSHA,
            profileName: "Standard",
            uniqueCameraModel: "RawLab synthetic Bayer",
            hueSatMap: true,
            lookTable: true,
            toneCurve: false
        )

        let jsonStr = try adj.sdrSessionStateJSON(
            isRaster: false,
            inputProfilePath: "/tmp/camera.dcp",
            includeInputProfile: true
        )
        let obj = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(jsonStr.utf8)) as? [String: Any])
        XCTAssertEqual(obj["schema_version"] as? Int, 25)
        XCTAssertEqual(obj["x3f_mode"] as? String, "legacy", "active input_profile must normalize x3f_mode to legacy")
        let edits = try XCTUnwrap(obj["edits"] as? [String: Any])
        let ip = try XCTUnwrap(edits["input_profile"] as? [String: Any])
        XCTAssertEqual(ip["source"] as? String, "dcp_file")
        XCTAssertEqual(ip["path"] as? String, "/tmp/camera.dcp")
        XCTAssertEqual(ip["sha256"] as? String, Self.sampleSHA)
        XCTAssertNil(ip["dng_profile_index"])

        // When includeInputProfile is false (missing-profile preview fallback), omits input_profile and downgrades schema
        let fallbackStr = try adj.sdrSessionStateJSON(
            isRaster: false,
            inputProfilePath: nil,
            includeInputProfile: false
        )
        let fallbackObj = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(fallbackStr.utf8)) as? [String: Any])
        XCTAssertLessThan(fallbackObj["schema_version"] as? Int ?? 99, 25)
        let fallbackEdits = try XCTUnwrap(fallbackObj["edits"] as? [String: Any])
        XCTAssertNil(fallbackEdits["input_profile"])
    }

    func testRFB1FullSnapshotAndIncrementalPatches() throws {
        var adj = Adjustments()
        adj.processing = .v4
        adj.x3fMode = .normal
        adj.inputProfile = CameraInputProfileSettings(
            source: .dcpFile,
            sha256: Self.sampleSHA,
            profileName: "Profile A",
            uniqueCameraModel: "RawLab synthetic Bayer",
            hueSatMap: true,
            lookTable: true,
            toneCurve: false
        )

        let snapA = try RFB1Snapshot.sdr(adj, isRaster: false, inputProfilePath: "/tmp/a.dcp")
        XCTAssertEqual(snapA.schemaVersion, 25)
        XCTAssertEqual(snapA.x3fMode, 0)
        let fullTags = parseRFB1Tags(RFB1ParamEncoder.encodeFullSnapshot(snapA))
        XCTAssertEqual(u32(fullTags[0x0001]), 25)
        XCTAssertEqual(u32(fullTags[0x0003]), 0)
        XCTAssertEqual(u32(fullTags[0x000E]), 1)
        XCTAssertEqual(u32(fullTags[0x0014]), 3)

        // Toggle toneCurve on -> incremental patch emits only InputProfileFlags
        adj.inputProfile?.toneCurve = true
        let snapTone = try RFB1Snapshot.sdr(adj, isRaster: false, inputProfilePath: "/tmp/a.dcp")
        let tonePatch = try XCTUnwrap(RFB1ParamEncoder.encodePatch(from: snapA, to: snapTone))
        let toneTags = parseRFB1Tags(tonePatch)
        XCTAssertEqual(u32(toneTags[0x0014]), 7)
        XCTAssertNil(toneTags[0x000E])

        // Switch from dcp_file -> dng_embedded -> sends source=2, dng_index=1, and NULL path (type 0)
        adj.inputProfile = CameraInputProfileSettings(
            source: .dngEmbedded,
            sha256: Self.sampleSHAB,
            dngProfileIndex: 1,
            profileName: "Embedded 2"
        )
        let snapDng = try RFB1Snapshot.sdr(adj, isRaster: false, inputProfilePath: nil)
        let dngPatch = try XCTUnwrap(RFB1ParamEncoder.encodePatch(from: snapTone, to: snapDng))
        let dngTags = parseRFB1Tags(dngPatch)
        XCTAssertEqual(u32(dngTags[0x000E]), 2)
        XCTAssertEqual(dngTags[0x000F]?.flags, 1, "switching dcp_file -> dng_embedded must send NULL path (isNull flag)")
        XCTAssertEqual(u32(dngTags[0x0013]), 1)

        // Clear to Embedded Matrix -> sends InputProfileSource = 0
        adj.inputProfile = nil
        let snapClear = try RFB1Snapshot.sdr(adj, isRaster: false, inputProfilePath: nil)
        let clearPatch = try XCTUnwrap(RFB1ParamEncoder.encodePatch(from: snapDng, to: snapClear))
        let clearTags = parseRFB1Tags(clearPatch)
        XCTAssertEqual(u32(clearTags[0x000E]), 0)
    }

    func testRulesAndMasterRecipePreviewKey() {
        var v4 = Adjustments()
        v4.processing = .v4
        XCTAssertTrue(EditorAdjustmentRules.showsCameraInputProfileControls(isRawSource: true, isX3fSource: false, settings: v4))
        XCTAssertFalse(EditorAdjustmentRules.showsCameraInputProfileControls(isRawSource: false, isX3fSource: false, settings: v4))
        XCTAssertFalse(EditorAdjustmentRules.showsCameraInputProfileControls(isRawSource: true, isX3fSource: true, settings: v4))
        var v3 = v4; v3.processing = .v3
        XCTAssertFalse(EditorAdjustmentRules.showsCameraInputProfileControls(isRawSource: true, isX3fSource: false, settings: v3))

        let key1 = MasterRecipePreviewPlan.makeKey(sourceID: "photo.dng", settings: v4, isRaw: true)
        v4.inputProfile = CameraInputProfileSettings(source: .dngEmbedded, dngProfileIndex: 0)
        let key2 = MasterRecipePreviewPlan.makeKey(sourceID: "photo.dng", settings: v4, isRaw: true)
        XCTAssertNotEqual(key1, key2, "MasterRecipePreviewKey must invalidate when inputProfile changes")
    }
}
