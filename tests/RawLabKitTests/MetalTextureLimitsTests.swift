import Foundation
import XCTest
#if canImport(Metal)
import Metal
#endif
@testable import RawLabKit

final class MetalTextureLimitsTests: XCTestCase {
    func testDisplayPreviewLongEdgeStopsAtTextureLimit() {
        XCTAssertEqual(MetalTextureLimits.displayPreviewLongEdge(2000, maxSide: 16384), 2000, "Ordinary previews are unchanged")
        XCTAssertEqual(MetalTextureLimits.displayPreviewLongEdge(16384, maxSide: 16384), 16384, "Exactly at the limit is accepted")
        XCTAssertEqual(MetalTextureLimits.displayPreviewLongEdge(16385, maxSide: 16384), 16384, "One pixel over is scaled down")
        XCTAssertEqual(MetalTextureLimits.displayPreviewLongEdge(17280, maxSide: 16384), 16384, "Sony pixel-shift width is scaled down")
        XCTAssertEqual(MetalTextureLimits.displayPreviewLongEdge(9000, maxSide: 8192), 8192, "Older iOS GPUs use their lower limit")
    }

    func testTextureFitChecksBothSides() {
        XCTAssertTrue(MetalTextureLimits.fits(width: 16384, height: 8, maxSide: 16384))
        XCTAssertTrue(MetalTextureLimits.fits(width: 8, height: 16384, maxSide: 16384))
        XCTAssertFalse(MetalTextureLimits.fits(width: 16385, height: 8, maxSide: 16384))
        XCTAssertFalse(MetalTextureLimits.fits(width: 8, height: 16385, maxSide: 16384))
        XCTAssertFalse(MetalTextureLimits.fits(width: 0, height: 8, maxSide: 16384))
    }

    #if os(macOS)
    func testMacUsesDesktopLimit() {
        XCTAssertEqual(MetalTextureLimits.systemMaxTexture2DSide, 16384)
        XCTAssertEqual(MetalTextureLimits.maxTexture2DSide(device: MTLCreateSystemDefaultDevice()), 16384)
        XCTAssertEqual(MetalTextureLimits.displayPreviewLongEdge(17280), 16384, "The default limit applies without an explicit device")
    }
    #endif
}
