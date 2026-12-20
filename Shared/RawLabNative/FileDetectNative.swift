import CSony2Fuji
import Foundation
import RawLabKit

public enum FileDetectNative {
    public static func detectFile(
        at url: URL,
        hintName: String? = nil,
        hintMime: String? = nil
    ) -> CoreFileDetection? {
        guard url.isFileURL else { return nil }
        var kind = SONY2FUJI_FILE_KIND_UNKNOWN
        var container = SONY2FUJI_FILE_CONTAINER_UNKNOWN
        let status: sony2fuji_status = url.path.withCString { pathPtr in
            withOptionalCString(hintName) { namePtr in
                withOptionalCString(hintMime) { mimePtr in
                    sony2fuji_detect_file_kind(pathPtr, namePtr, mimePtr, &kind, &container)
                }
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { return nil }
        return CoreFileDetection(
            kind: CoreFileKind(rawValue: Int32(kind.rawValue)) ?? .unknown,
            container: CoreFileContainer(rawValue: Int32(container.rawValue)) ?? .unknown
        )
    }

    private static func withOptionalCString<R>(
        _ value: String?,
        _ body: (UnsafePointer<CChar>?) -> R
    ) -> R {
        guard let value, !value.isEmpty else { return body(nil) }
        return value.withCString(body)
    }
}

public final class CoreFileDetectBackendImpl: CoreFileDetectBackend {
    public init() {}

    public func detectFile(at url: URL, hintName: String?, hintMime: String?) -> CoreFileDetection? {
        FileDetectNative.detectFile(at: url, hintName: hintName, hintMime: hintMime)
    }
}
