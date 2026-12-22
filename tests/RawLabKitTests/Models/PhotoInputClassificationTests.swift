import Foundation
import XCTest
@testable import RawLabKit

final class PhotoInputClassificationTests: XCTestCase {
    private final class CountingDetectBackend: CoreFileDetectBackend {
        var calls = 0
        var nextDetection: CoreFileDetection

        init(nextDetection: CoreFileDetection) {
            self.nextDetection = nextDetection
        }

        func detectFile(at url: URL, hintName: String?, hintMime: String?) -> CoreFileDetection? {
            calls += 1
            return nextDetection
        }
    }

    func testDetectionCachesByStatFingerprintAndInvalidatesOnModification() throws {
        let previousBackend = RawLabCoreBackends.fileDetect
        let backend = CountingDetectBackend(
            nextDetection: CoreFileDetection(kind: .raw, container: .dng)
        )
        RawLabCoreBackends.fileDetect = backend
        defer { RawLabCoreBackends.fileDetect = previousBackend }

        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("rawlab-detect-cache-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let sample = dir.appendingPathComponent("photo.bin")
        try Data("raw-bytes-v1".utf8).write(to: sample)

        XCTAssertFalse(PhotoInputClassification.isRasterInput(sample))
        XCTAssertFalse(PhotoInputClassification.isRasterInput(sample))
        XCTAssertEqual(backend.calls, 1, "Unchanged file stat fingerprint must reuse cached detection")

        backend.nextDetection = CoreFileDetection(kind: .raster, container: .jpeg)
        try Data("raster-bytes-v2-longer".utf8).write(to: sample)
        XCTAssertTrue(PhotoInputClassification.isRasterInput(sample))
        XCTAssertEqual(backend.calls, 2, "Modified file size/mtime must invalidate cached detection")
        XCTAssertTrue(PhotoInputClassification.isRasterInput(sample))
        XCTAssertEqual(backend.calls, 2, "Subsequent read of updated file must hit cache again")
    }
}
