import Foundation
import XCTest
@testable import RawLabKit
import RawLabNativeTypes

final class AIDenoiseModeTests: XCTestCase {
    private func findU32Tag(_ targetTag: UInt16, in data: Data) -> UInt32? {
        let bytes = [UInt8](data)
        var offset = 16
        while offset + 8 <= bytes.count {
            let tag = UInt16(bytes[offset]) | (UInt16(bytes[offset + 1]) << 8)
            let type = bytes[offset + 2]
            let len = Int(UInt32(bytes[offset + 4]) | (UInt32(bytes[offset + 5]) << 8)
                | (UInt32(bytes[offset + 6]) << 16) | (UInt32(bytes[offset + 7]) << 24))
            offset += 8
            if tag == targetTag {
                XCTAssertEqual(type, 1, "Tag 0x\(String(targetTag, radix: 16)) must be ValueType.u32 (1)")
                XCTAssertEqual(len, 4)
                return UInt32(bytes[offset]) | (UInt32(bytes[offset + 1]) << 8)
                    | (UInt32(bytes[offset + 2]) << 16) | (UInt32(bytes[offset + 3]) << 24)
            }
            offset += len
        }
        return nil
    }

    func testDefaultModeIsFastAndOmittedFromJSON() throws {
        let adj = Adjustments()
        XCTAssertEqual(adj.aiDenoiseMode, .fast)
        let data = try JSONEncoder().encode(adj)
        let json = try XCTUnwrap(String(data: data, encoding: .utf8))
        XCTAssertFalse(json.contains("aiDenoiseMode"), "Default .fast mode should be omitted for backward compatibility")

        let decoded = try JSONDecoder().decode(Adjustments.self, from: data)
        XCTAssertEqual(decoded.aiDenoiseMode, .fast)
    }

    func testQualityModeRoundTripsAndResetsWithDetailGroup() throws {
        var adj = Adjustments()
        adj.aiDenoiseEnabled = true
        adj.aiDenoiseMode = .quality
        let data = try JSONEncoder().encode(adj)
        let json = try XCTUnwrap(String(data: data, encoding: .utf8))
        XCTAssertTrue(json.contains("\"aiDenoiseMode\":\"quality\""))

        var decoded = try JSONDecoder().decode(Adjustments.self, from: data)
        XCTAssertEqual(decoded.aiDenoiseMode, .quality)
        XCTAssertFalse(decoded.isDefault(.detail))

        decoded.reset(.detail)
        XCTAssertEqual(decoded.aiDenoiseMode, .fast)
        XCTAssertFalse(decoded.aiDenoiseEnabled)
        XCTAssertTrue(decoded.isDefault(.detail))
    }

    func testInvalidModeIsRejectedOnDecode() {
        let badJSON = "{\"aiDenoiseMode\":\"turbo\"}"
        XCTAssertThrowsError(try JSONDecoder().decode(Adjustments.self, from: Data(badJSON.utf8)))
    }

    func testCanonicalEditRecipeEncodesAIDenoiseMode() throws {
        var adj = Adjustments()
        adj.aiDenoiseEnabled = true
        adj.aiDenoiseMode = .quality
        let sdr = try adj.sdrSessionStateJSON(isRaster: false)
        XCTAssertTrue(sdr.contains("\"ai_denoise_mode\":\"quality\""))

        let proc = CanonicalEditRecipe.processingSessionStateJSON(processingVersion: adj.processing.version, aiDenoiseMode: .quality)
        XCTAssertTrue(proc.contains("\"ai_denoise_mode\":\"quality\""))
    }

    func testRFB1ParamEncoderEmitsTag0509ForFullSnapshotAndPatch() throws {
        var adjQuality = Adjustments()
        adjQuality.aiDenoiseMode = .quality
        let snapQuality = try RFB1Snapshot.sdr(adjQuality)
        let fullBytes = RFB1ParamEncoder.encodeFullSnapshot(snapQuality)
        XCTAssertEqual(findU32Tag(0x0509, in: fullBytes), 1)

        var adjFast = Adjustments()
        adjFast.aiDenoiseMode = .fast
        let snapFast = try RFB1Snapshot.sdr(adjFast)
        let patchBytes = try XCTUnwrap(RFB1ParamEncoder.encodePatch(from: snapQuality, to: snapFast))
        XCTAssertEqual(findU32Tag(0x0509, in: patchBytes), 0)
    }

    func testEditorAdjustmentRulesDetectsAndResetsAIDenoiseModeInSDR() {
        let context = EditorAdjustmentContext(isRaw: true, defaultExposureMode: .preview, neutralFilmID: "", analogAvailable: true)
        var settings = Adjustments()
        settings.aiDenoiseMode = .quality
        let snapshot = PhotoEditState(settings: settings, filmID: "")

        XCTAssertTrue(EditorAdjustmentRules.isModified(.tool(.adjustment(.noiseReduction)), snapshot: snapshot, context: context))
        XCTAssertTrue(EditorAdjustmentRules.isModified(.group(.detail), snapshot: snapshot, context: context))
        XCTAssertTrue(EditorAdjustmentRules.isModified(.all, snapshot: snapshot, context: context))

        let resetTool = EditorAdjustmentRules.prepareReset(.tool(.adjustment(.noiseReduction)), snapshot: snapshot, context: context)
        guard case .candidate(let afterTool, _) = resetTool else {
            return XCTFail("Expected candidate reset for denoise tool, got \(resetTool)")
        }
        XCTAssertEqual(afterTool.settings.aiDenoiseMode, .fast)
        XCTAssertFalse(EditorAdjustmentRules.isModified(.tool(.adjustment(.noiseReduction)), snapshot: afterTool, context: context))

        let resetGroup = EditorAdjustmentRules.prepareReset(.group(.detail), snapshot: snapshot, context: context)
        guard case .candidate(let afterGroup, _) = resetGroup else {
            return XCTFail("Expected candidate reset for .group(.detail), got \(resetGroup)")
        }
        XCTAssertEqual(afterGroup.settings.aiDenoiseMode, .fast)
    }

    func testEditorAdjustmentRulesAndAdjustmentsResetAIDenoiseModeInHDR() {
        let context = EditorAdjustmentContext(isRaw: true, defaultExposureMode: .preview, neutralFilmID: "", analogAvailable: true)
        var settings = Adjustments()
        var hdr = HDRSettings()
        hdr.mode = .hdr
        settings.hdr = hdr
        settings.hdrCameraAIEnabled = true
        settings.aiDenoiseMode = .quality

        XCTAssertFalse(settings.isDefault(.detail))
        let snapshot = PhotoEditState(settings: settings, filmID: "")

        let resetDenoise = EditorAdjustmentRules.prepareReset(.tool(.adjustment(.noiseReduction)), snapshot: snapshot, context: context)
        guard case .candidate(let afterDenoise, _) = resetDenoise else {
            return XCTFail("Expected candidate HDR reset for denoise tool, got \(resetDenoise)")
        }
        XCTAssertEqual(afterDenoise.settings.aiDenoiseMode, .fast)
        XCTAssertFalse(afterDenoise.settings.hdrCameraAIEnabled)

        let resetAll = EditorAdjustmentRules.prepareReset(.all, snapshot: snapshot, context: context)
        guard case .candidate(let afterAll, _) = resetAll else {
            return XCTFail("Expected candidate HDR reset for .all, got \(resetAll)")
        }
        XCTAssertEqual(afterAll.settings.aiDenoiseMode, .fast)
        XCTAssertFalse(afterAll.settings.hdrCameraAIEnabled)

        var detailReset = settings
        detailReset.reset(.detail)
        XCTAssertEqual(detailReset.aiDenoiseMode, .fast)
        XCTAssertFalse(detailReset.hdrCameraAIEnabled)
        XCTAssertTrue(detailReset.isDefault(.detail))

        var allReset = settings
        allReset.resetAll()
        XCTAssertEqual(allReset.aiDenoiseMode, .fast)
        XCTAssertFalse(allReset.hdrCameraAIEnabled)
        XCTAssertEqual(settings.neutralSettings.aiDenoiseMode, .fast)
    }

    func testAdjustmentTransferPreviewCaptureRejectsUncommittedAIDenoiseModeDraft() {
        let context = AdjustmentTransferContext(
            identifier: "photo.arw",
            isRaw: true,
            defaultExposureMode: .preview,
            storesLookOnSettings: false,
            neutralFilmID: ""
        )
        let committed = PhotoEditState(settings: Adjustments(), filmID: "")
        var draftSettings = Adjustments()
        draftSettings.aiDenoiseMode = .quality
        let draft = PhotoEditState(settings: draftSettings, filmID: "")

        XCTAssertThrowsError(
            try AdjustmentTransfer.previewCapture(scope: .standard, snapshot: draft, committed: committed, context: context)
        ) { error in
            XCTAssertEqual(error as? AdjustmentTransferError, .draftRequiresPreflight)
        }
    }
}
