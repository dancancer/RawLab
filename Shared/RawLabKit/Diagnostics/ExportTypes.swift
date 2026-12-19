import Foundation
import UniformTypeIdentifiers

public enum ExportSize {
    public static let presets = [2048, 3000, 4096]
    public static let range = 1...65500

    public static func isValid(_ longEdge: Int?) -> Bool {
        guard let longEdge else { return true }
        return range.contains(longEdge)
    }

    public static func normalized(_ longEdge: Int?) -> Int? {
        guard isValid(longEdge) else { return nil }
        return longEdge
    }
}

public enum BatchSettingsMode: String, Codable, Sendable {
    case uniformFrozen = "uniform_frozen", perTargetFrozen = "per_target_frozen"
}

public enum OutputSharpening: String, Codable, Equatable, Hashable, CaseIterable, Sendable {
    case off, low, standard, high

    public var title: String {
        switch self {
        case .off: return L10n.text("关")
        case .low: return L10n.text("低")
        case .standard: return L10n.text("标准")
        case .high: return L10n.text("高")
        }
    }
}

public enum ExportFormat: String, CaseIterable, Codable, Identifiable, Equatable, Hashable, Sendable {
    case jpeg, png, tiff
    case hdrJPEG = "hdr_jpeg"
    case hdrHEIF = "hdr_heif"
    case renderedDNG = "dng"

    public var id: String { rawValue }
    public var publishesToPhotos: Bool { self != .renderedDNG }
    public var requiresHDR: Bool { self == .hdrJPEG || self == .hdrHEIF }
    public var supportsTIFFCompression: Bool { self == .tiff }
    public var supportsExportColorSpace: Bool { !requiresHDR && self != .renderedDNG }
    public var supportsJpegQuality: Bool { self == .jpeg || self == .hdrJPEG || self == .hdrHEIF }
    public var supportsJpegSizeEstimation: Bool { self == .jpeg || self == .hdrJPEG }
    public var hdrRequiredMessage: String {
        self == .hdrHEIF ? L10n.text("HDR HEIF 需要启用 HDR 编辑。") : L10n.text("HDR JPEG 需要启用 HDR 编辑。")
    }
    public var suffix: String {
        switch self {
        case .hdrHEIF: return "heic"
        case .jpeg, .hdrJPEG: return "jpg"
        case .tiff: return "tif"
        case .png, .renderedDNG: return rawValue
        }
    }
    public var title: String {
        switch self {
        case .hdrJPEG: return L10n.text("HDR JPEG")
        case .hdrHEIF: return "HDR HEIF"
        case .jpeg: return "JPEG"
        case .png: return L10n.text("16-bit PNG")
        case .tiff: return L10n.text("16-bit TIFF")
        case .renderedDNG: return L10n.text("DNG · 渲染型")
        }
    }
    public var contentType: UTType {
        switch self {
        case .hdrJPEG, .jpeg: return .jpeg
        case .hdrHEIF: return .heic
        case .png: return .png
        case .tiff: return .tiff
        case .renderedDNG: return UTType(filenameExtension: "dng") ?? .rawImage
        }
    }
    public static func forOutput(_ url: URL) -> ExportFormat {
        switch url.pathExtension.lowercased() {
        case "png": return .png
        case "tif", "tiff": return .tiff
        case "dng": return .renderedDNG
        case "heic", "heif": return .hdrHEIF
        default: return .jpeg
        }
    }
}

public enum TiffCompression: String, CaseIterable, Codable, Identifiable, Equatable, Hashable, Sendable {
    case deflate = "deflate"
    case lzw = "lzw"

    public var id: String { rawValue }

    public var coreCode: UInt32 {
        switch self {
        case .deflate: return 0
        case .lzw: return 1
        }
    }

    public init?(coreCode: UInt32) {
        switch coreCode {
        case 0: self = .deflate
        case 1: self = .lzw
        default: return nil
        }
    }

    public var title: String {
        switch self {
        case .deflate: return L10n.text("默认")
        case .lzw: return L10n.text("旧版")
        }
    }
}

public enum ExportColorSpace: String, CaseIterable, Codable, Identifiable, Equatable, Hashable, Sendable {
    case sRGB = "srgb"
    case displayP3 = "display_p3"
    case adobeRGB = "adobe_rgb"
    case proPhotoRGB = "prophoto_rgb"

    public var id: String { rawValue }

    public var coreCode: UInt32 {
        switch self {
        case .sRGB: return 0
        case .displayP3: return 1
        case .adobeRGB: return 2
        case .proPhotoRGB: return 3
        }
    }

    public init?(coreCode: UInt32) {
        switch coreCode {
        case 0: self = .sRGB
        case 1: self = .displayP3
        case 2: self = .adobeRGB
        case 3: self = .proPhotoRGB
        default: return nil
        }
    }

    public var exifColorSpaceTag: Int {
        self == .sRGB ? 1 : 65535
    }

    public static func available(isHDR: Bool, format: ExportFormat? = nil) -> [ExportColorSpace] {
        guard !isHDR, format?.supportsExportColorSpace ?? true else {
            return [.sRGB]
        }
        return allCases
    }

    public var title: String {
        switch self {
        case .sRGB: return L10n.text("sRGB")
        case .displayP3: return L10n.text("Display P3")
        case .adobeRGB: return L10n.text("Adobe RGB (1998)")
        case .proPhotoRGB: return L10n.text("ProPhoto RGB")
        }
    }
}

public typealias BatchOutputFormat = ExportFormat

public enum ExportJPEGQuality {
    public static let defaultQuality = 95
    public static let range = 1...100
    public static let presets = [80, 90, 95, 100]

    public static func clamped(_ value: Int) -> Int {
        min(max(value, range.lowerBound), range.upperBound)
    }

    public static func isValid(_ value: Int?) -> Bool {
        value.map { range.contains($0) } ?? true
    }

    public static func normalized(_ value: Int?) -> Int {
        clamped(value ?? defaultQuality)
    }
}

public struct JpegSizeEstimate: Equatable, Sendable {
    public let outputWidth: Int
    public let outputHeight: Int
    public let estimatedBytes: UInt64
    public let minBytes: UInt64
    public let maxBytes: UInt64
    public let usedImageSample: Bool

    public init(
        outputWidth: Int,
        outputHeight: Int,
        estimatedBytes: UInt64,
        minBytes: UInt64,
        maxBytes: UInt64,
        usedImageSample: Bool
    ) {
        self.outputWidth = outputWidth
        self.outputHeight = outputHeight
        self.estimatedBytes = estimatedBytes
        self.minBytes = minBytes
        self.maxBytes = maxBytes
        self.usedImageSample = usedImageSample
    }
}

public enum JpegSizeEstimateState: Equatable, Sendable {
    case idle
    case estimating
    case ready(JpegSizeEstimate)
    case unavailable

    public static func formatByteCount(_ bytes: UInt64) -> String {
        if bytes >= 1024 * 1024 {
            return String(format: "%.1f MB", Double(bytes) / (1024.0 * 1024.0))
        }
        return "\(max(1, Int((Double(bytes) / 1024.0).rounded()))) KB"
    }

    public static func formatApproximateBytes(_ bytes: UInt64) -> String {
        L10n.format("约 ~%@", formatByteCount(bytes))
    }

    public static func formatApproximateBatchBytes(_ bytes: UInt64) -> String {
        L10n.format("预估总计 ~%@", formatByteCount(bytes))
    }

    public var displayText: String? {
        switch self {
        case .idle: return nil
        case .estimating: return L10n.text("估算中…")
        case .ready(let estimate): return Self.formatApproximateBytes(estimate.estimatedBytes)
        case .unavailable: return "—"
        }
    }
}
