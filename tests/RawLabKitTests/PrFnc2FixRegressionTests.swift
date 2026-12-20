import Foundation
import XCTest
@testable import RawLabKit
@testable import RawLabNativeTypes

final class PrFnc2FixRegressionTests: XCTestCase {
    func testIOSurfaceFourCCCodesMatchExpectedPixelFormatConstants() {
        XCTAssertEqual(IOSurfaceDisplaySupport.fourCC("RGBA"), 0x52474241)
        XCTAssertEqual(IOSurfaceDisplaySupport.fourCC("BGRA"), 0x42475241)
        XCTAssertEqual(IOSurfaceDisplaySupport.fourCC("RGhA"), 0x52476841)
        XCTAssertEqual(IOSurfaceDisplaySupport.rgba8PixelFormatCode, 0x52474241)
        XCTAssertEqual(IOSurfaceDisplaySupport.bgra8PixelFormatCode, 0x42475241)
        XCTAssertEqual(IOSurfaceDisplaySupport.rgba16FPixelFormatCode, 0x52476841)
    }

    func testX3FFourCCPEMagicDetectsFOVbHeader() throws {
        let tempDir = FileManager.default.temporaryDirectory.appendingPathComponent("pr-fnc2-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: tempDir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: tempDir) }

        let validURL = tempDir.appendingPathComponent("sample.bin")
        try Data([0x46, 0x4F, 0x56, 0x62, 0x00, 0x00, 0x04, 0x00]).write(to: validURL)
        XCTAssertTrue(X3FEmbeddedPreview.isLikelyX3F(validURL))

        let invalidURL = tempDir.appendingPathComponent("other.bin")
        try Data([0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A]).write(to: invalidURL)
        XCTAssertFalse(X3FEmbeddedPreview.isLikelyX3F(invalidURL))
    }

    func testMacHSLPrecisionUpdatesWithoutSerializationRoundtrip() {
        let initial = HSLSettings()
        let tenth = MacHSLPrecision.setting(12.36, axis: .saturation, channel: 3, in: initial)
        XCTAssertEqual(tenth.saturation[3], 12.4, accuracy: 1e-9)

        let negativeZero = MacHSLPrecision.setting(-0.04, axis: .hue, channel: 0, in: tenth)
        XCTAssertEqual(negativeZero.hue[0], 0.0)
        XCTAssertEqual(negativeZero.hue[0].sign, .plus)

        let clamped = MacHSLPrecision.setting(250.0, axis: .lightness, channel: 7, in: negativeZero)
        XCTAssertEqual(clamped.lightness[7], 100.0)

        XCTAssertEqual(MacHSLPrecision.setting(.nan, axis: .hue, channel: 0, in: clamped), clamped)
        XCTAssertEqual(MacHSLPrecision.setting(10.0, axis: .hue, channel: 8, in: clamped), clamped)
    }

    func testRFB1WhiteBalanceModeCodesStayStableForRelativeAndTemperature() throws {
        var rasterSettings = Adjustments()
        rasterSettings.temperature = 7200
        rasterSettings.tint = -12
        let rasterSnap = try RFB1Snapshot.sdr(rasterSettings, isRaster: true)
        XCTAssertEqual(rasterSnap.wbMode, 4)

        var rawTempSettings = Adjustments()
        rawTempSettings.whiteBalanceMode = .custom
        rawTempSettings.temperature = 5200
        rawTempSettings.tint = 8
        let rawTempSnap = try RFB1Snapshot.sdr(rawTempSettings, isRaster: false)
        XCTAssertEqual(rawTempSnap.wbMode, 3)

        let cameraSnap = try RFB1Snapshot.sdr(Adjustments(), isRaster: false)
        XCTAssertEqual(cameraSnap.wbMode, 0)
    }
}
