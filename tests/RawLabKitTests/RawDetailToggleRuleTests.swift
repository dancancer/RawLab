import XCTest
@testable import RawLabKit

// RAW 细节优化开关的显示与可用规则，Mac 与 iOS 共用同一个纯函数。
final class RawDetailToggleRuleTests: XCTestCase {
    private func shows(raw: Bool = true, x3f: Bool = false, supported: Bool = true, cameraRawHDR: Bool = false, _ settings: Adjustments) -> Bool {
        EditorAdjustmentRules.showsRawDetailToggle(
            isRawSource: raw, isX3fSource: x3f, settings: settings, sourceSupportsRawDetail: supported,
            isCameraRawHDR: cameraRawHDR
        )
    }

    private func canToggle(raw: Bool = true, x3f: Bool = false, supported: Bool = true, cameraRawHDR: Bool = false, locked: Bool = false, _ settings: Adjustments) -> Bool {
        EditorAdjustmentRules.canToggleRawDetail(
            isRawSource: raw, isX3fSource: x3f, settings: settings, locked: locked, sourceSupportsRawDetail: supported,
            isCameraRawHDR: cameraRawHDR
        )
    }

    func testShownOnlyForV4RawOutsideHDREditing() {
        let v4 = Adjustments()
        XCTAssertEqual(v4.processing, .v4)
        XCTAssertTrue(shows(v4))
        XCTAssertFalse(shows(supported: false, v4), "ProRAW / LinearRaw / unsupported CFA")
        XCTAssertFalse(canToggle(supported: false, v4), "unsupported CFA disables toggle")
        XCTAssertFalse(shows(raw: false, v4), "raster")
        XCTAssertFalse(shows(x3f: true, v4), "X3F legacy mode")
        var normalX3f = v4
        normalX3f.selectX3fMode(.normal)
        XCTAssertFalse(shows(x3f: true, normalX3f), "X3F normal mode")
        for older in [ProcessingIdentity.legacy, .c5, .v3] {
            var settings = v4
            settings.processing = older
            XCTAssertFalse(shows(settings), "version \(older.version)")
        }
        var hdr = v4
        hdr.hdr = HDRSettings()
        XCTAssertTrue(hdr.isHDREditing)
        XCTAssertFalse(shows(hdr), "Non-Camera-RAW HDR editing (Raster/ProRAW) hides toggle")
        XCTAssertTrue(shows(cameraRawHDR: true, hdr), "Camera RAW HDR v4 with capture sharpening support shows toggle")
        XCTAssertTrue(canToggle(cameraRawHDR: true, hdr), "Camera RAW HDR v4 enables toggle")
        XCTAssertFalse(shows(supported: false, cameraRawHDR: true, hdr), "Camera RAW HDR without capture sharpening support hides toggle")
        var hdrV3 = hdr
        hdrV3.processing = .v3
        XCTAssertFalse(shows(cameraRawHDR: true, hdrV3), "Camera RAW HDR v3 hides toggle")
        var hdrAI = hdr
        hdrAI.hdrCameraAIEnabled = true
        XCTAssertTrue(shows(cameraRawHDR: true, hdrAI), "Camera RAW HDR AI denoise keeps toggle visible")
        XCTAssertFalse(canToggle(cameraRawHDR: true, hdrAI), "Camera RAW HDR AI denoise disables toggle")
    }

    func testAIDenoiseKeepsToggleVisibleButDisabled() {
        var settings = Adjustments()
        XCTAssertTrue(canToggle(settings))
        settings.aiDenoiseEnabled = true
        XCTAssertTrue(settings.activeAIDenoise)
        XCTAssertTrue(shows(settings))
        XCTAssertFalse(canToggle(settings))
    }

    func testLockedEditorDisablesToggleAndHiddenToggleIsNeverEnabled() {
        let settings = Adjustments()
        XCTAssertFalse(canToggle(locked: true, settings))
        XCTAssertFalse(canToggle(raw: false, settings))
        var v3 = settings
        v3.processing = .v3
        XCTAssertFalse(canToggle(v3))
    }
}
