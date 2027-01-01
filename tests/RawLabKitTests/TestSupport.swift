import Foundation
@testable import RawLabKit

enum RawLabKitTestSupport {
    static var repoRoot: URL {
        URL(fileURLWithPath: #filePath)
            .deletingLastPathComponent()
            .deletingLastPathComponent()
            .deletingLastPathComponent()
    }
}

extension Adjustments {
    /// 没有编辑记录的 RAW 打开时带默认彩色降噪；空白的 `Adjustments()` 不带，会被当成改过。
    static var newRaw: Adjustments { Adjustments().asNewRaw }

    var asNewRaw: Adjustments {
        var copy = self
        copy.waveletNoiseReduction = .baseline(forProcessingVersion: processing.version, isRaw: true, isX3f: false, isHDREditing: false)
        return copy
    }
}
