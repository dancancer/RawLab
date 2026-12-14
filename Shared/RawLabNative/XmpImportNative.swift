@_exported import CSony2Fuji
@_exported import RawLabNativeTypes
import Foundation
import RawLabKit

public enum XmpImportNative {
    private static let maxXmpBytes = 16 * 1024 * 1024

    public static func inspect(fileAt url: URL) throws -> XmpInspectionResult {
        let access = url.startAccessingSecurityScopedResource()
        defer { if access { url.stopAccessingSecurityScopedResource() } }

        var kind = SONY2FUJI_XMP_KIND_UNKNOWN
        var reportBlob = sony2fuji_blob()
        var errorBlob = sony2fuji_blob()
        defer {
            sony2fuji_release_blob(&reportBlob)
            sony2fuji_release_blob(&errorBlob)
        }

        let status = url.path.withCString { pathPtr in
            sony2fuji_xmp_inspect_file(pathPtr, &kind, &reportBlob, &errorBlob)
        }
        guard status == SONY2FUJI_STATUS_OK else {
            throw mapError(status: status, errorBlob: errorBlob)
        }

        let reportData = data(from: reportBlob)
        let report = try decodeReport(reportData)
        let dcTitle = extractDcTitleIfNeeded(for: report, fileURL: url)
        let displayName = report.resolvedDisplayName(dcTitle: dcTitle, sourceURL: url)
        return XmpInspectionResult(report: report, displayName: displayName, dcTitle: dcTitle)
    }

    public static func inspect(data xmlData: Data, sourceName: String = "") throws -> XmpInspectionResult {
        var kind = SONY2FUJI_XMP_KIND_UNKNOWN
        var reportBlob = sony2fuji_blob()
        var errorBlob = sony2fuji_blob()
        defer {
            sony2fuji_release_blob(&reportBlob)
            sony2fuji_release_blob(&errorBlob)
        }

        let status = sourceName.withCString { namePtr in
            xmlData.withUnsafeBytes { bytes in
                sony2fuji_xmp_inspect_bytes(bytes.baseAddress, bytes.count, namePtr, &kind, &reportBlob, &errorBlob)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else {
            throw mapError(status: status, errorBlob: errorBlob)
        }

        let reportData = data(from: reportBlob)
        let report = try decodeReport(reportData)
        let dcTitle = extractDcTitleIfNeeded(for: report, xmlData: xmlData)
        let displayName = report.resolvedDisplayName(dcTitle: dcTitle, sourceName: sourceName)
        return XmpInspectionResult(report: report, displayName: displayName, dcTitle: dcTitle)
    }

    public static func convertEnhancedProfile(fileAt url: URL) throws -> XmpEnhancedProfileConversion {
        let access = url.startAccessingSecurityScopedResource()
        defer { if access { url.stopAccessingSecurityScopedResource() } }

        var cubeBlob = sony2fuji_blob()
        var reportBlob = sony2fuji_blob()
        var errorBlob = sony2fuji_blob()
        defer {
            sony2fuji_release_blob(&cubeBlob)
            sony2fuji_release_blob(&reportBlob)
            sony2fuji_release_blob(&errorBlob)
        }

        let status = url.path.withCString { pathPtr in
            sony2fuji_xmp_convert_enhanced_profile_file(pathPtr, &cubeBlob, &reportBlob, &errorBlob)
        }
        guard status == SONY2FUJI_STATUS_OK else {
            throw mapError(status: status, errorBlob: errorBlob)
        }

        let cubeData = data(from: cubeBlob)
        let reportData = data(from: reportBlob)
        let report = try decodeReport(reportData)
        guard report.kind == .enhancedProfile, !cubeData.isEmpty else {
            throw XmpImportError.notEnhancedProfile
        }
        let dcTitle = extractDcTitleIfNeeded(for: report, fileURL: url)
        let displayName = report.resolvedDisplayName(dcTitle: dcTitle, sourceURL: url)
        return XmpEnhancedProfileConversion(cubeData: cubeData, report: report, displayName: displayName, dcTitle: dcTitle)
    }

    public static func convertEnhancedProfile(data xmlData: Data, sourceName: String = "") throws -> XmpEnhancedProfileConversion {
        var cubeBlob = sony2fuji_blob()
        var reportBlob = sony2fuji_blob()
        var errorBlob = sony2fuji_blob()
        defer {
            sony2fuji_release_blob(&cubeBlob)
            sony2fuji_release_blob(&reportBlob)
            sony2fuji_release_blob(&errorBlob)
        }

        let status = sourceName.withCString { namePtr in
            xmlData.withUnsafeBytes { bytes in
                sony2fuji_xmp_convert_enhanced_profile_bytes(
                    bytes.baseAddress,
                    bytes.count,
                    namePtr,
                    &cubeBlob,
                    &reportBlob,
                    &errorBlob
                )
            }
        }
        guard status == SONY2FUJI_STATUS_OK else {
            throw mapError(status: status, errorBlob: errorBlob)
        }

        let cubeData = data(from: cubeBlob)
        let reportData = data(from: reportBlob)
        let report = try decodeReport(reportData)
        guard report.kind == .enhancedProfile, !cubeData.isEmpty else {
            throw XmpImportError.notEnhancedProfile
        }
        let dcTitle = extractDcTitleIfNeeded(for: report, xmlData: xmlData)
        let displayName = report.resolvedDisplayName(dcTitle: dcTitle, sourceName: sourceName)
        return XmpEnhancedProfileConversion(cubeData: cubeData, report: report, displayName: displayName, dcTitle: dcTitle)
    }

    private static func data(from blob: sony2fuji_blob) -> Data {
        guard let ptr = blob.data, blob.size_bytes > 0 else { return Data() }
        return Data(bytes: ptr, count: blob.size_bytes)
    }

    private static func decodeReport(_ data: Data) throws -> XmpImportReport {
        guard !data.isEmpty else {
            throw XmpImportError.processingError(code: "empty_report", message: "")
        }
        do {
            return try JSONDecoder().decode(XmpImportReport.self, from: data)
        } catch {
            throw XmpImportError.processingError(code: "invalid_report_json", message: error.localizedDescription)
        }
    }

    private static func extractDcTitleIfNeeded(for report: XmpImportReport, fileURL: URL) -> String? {
        if let profileName = report.profileName, !profileName.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            return nil
        }
        guard let handle = try? FileHandle(forReadingFrom: fileURL) else { return nil }
        defer { try? handle.close() }
        guard let bounded = try? handle.read(upToCount: maxXmpBytes + 1),
              bounded.count <= maxXmpBytes else {
            return nil
        }
        return XmpImportReport.extractDcTitle(from: bounded)
    }

    private static func extractDcTitleIfNeeded(for report: XmpImportReport, xmlData: Data) -> String? {
        if let profileName = report.profileName, !profileName.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            return nil
        }
        return XmpImportReport.extractDcTitle(from: xmlData)
    }

    private static func mapError(status: sony2fuji_status, errorBlob: sony2fuji_blob) -> XmpImportError {
        let errorData = data(from: errorBlob)
        var code = ""
        var message = ""
        if !errorData.isEmpty,
           let obj = try? JSONSerialization.jsonObject(with: errorData) as? [String: Any] {
            code = obj["code"] as? String ?? ""
            message = obj["message"] as? String ?? ""
        }
        if message.isEmpty {
            message = String(cString: sony2fuji_status_message(status))
        }
        if [
            "xml_doctype_rejected", "xmp_too_large", "xml_depth_exceeded",
            "xml_node_limit_exceeded", "xml_attribute_limit_exceeded",
            "xmp_forbidden_dtd", "xmp_depth_limit", "xmp_node_limit", "xmp_attribute_limit"
        ].contains(code) {
            return .securityLimit(code: code, message: message)
        }
        switch status {
        case SONY2FUJI_STATUS_IO_ERROR:
            return .ioError(code: code, message: message)
        case SONY2FUJI_STATUS_UNSUPPORTED:
            if code == "not_enhanced_profile" {
                return .notEnhancedProfile
            }
            return .unsupported(code: code, message: message)
        case SONY2FUJI_STATUS_PROCESSING_ERROR:
            return .processingError(code: code, message: message)
        default:
            return .invalidXml(code: code, message: message)
        }
    }
}

final class CoreXmpImportBackendImpl: CoreXmpImportBackend {
    func inspectFile(at url: URL) throws -> XmpInspectionResult {
        try XmpImportNative.inspect(fileAt: url)
    }

    func inspectBytes(_ data: Data, sourceName: String) throws -> XmpInspectionResult {
        try XmpImportNative.inspect(data: data, sourceName: sourceName)
    }

    func convertEnhancedProfileFile(at url: URL) throws -> XmpEnhancedProfileConversion {
        try XmpImportNative.convertEnhancedProfile(fileAt: url)
    }

    func convertEnhancedProfileBytes(_ data: Data, sourceName: String) throws -> XmpEnhancedProfileConversion {
        try XmpImportNative.convertEnhancedProfile(data: data, sourceName: sourceName)
    }
}
