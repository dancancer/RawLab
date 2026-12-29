@_exported import CSony2Fuji
import CryptoKit
import Foundation
import RawLabKit

/// Mirrors `sony2fuji_camera_input_profile_error` (0..13) in `sony2fuji_c.h`.
public enum CameraInputProfileErrorCode: UInt32, Error, Equatable, Hashable, Sendable {
    case ok = 0
    case malformed = 1
    case tooLarge = 2
    case tripleIlluminant = 3
    case unsupportedIlluminant = 4
    case invalidCalibration = 5
    case invalidTable = 6
    case invalidToneCurve = 7
    case unsupportedStages = 8
    case cameraModelMismatch = 9
    case unsupportedSource = 10
    case unsupportedProcessingVersion = 11
    case nonIdentityDngCalibration = 12
    case dngVersionTooNew = 13

    public var localizedReason: String {
        switch self {
        case .ok:
            return ""
        case .malformed:
            return L10n.text("相机配置文件格式无效或已损坏。")
        case .tooLarge:
            return L10n.text("相机配置文件过大（上限 128 MB）。")
        case .tripleIlluminant:
            return L10n.text("暂不支持三光源（DNG 1.6）相机配置文件。")
        case .unsupportedIlluminant:
            return L10n.text("相机配置文件包含不支持的标准光源。")
        case .invalidCalibration:
            return L10n.text("相机配置文件的色彩标定矩阵无效。")
        case .invalidTable:
            return L10n.text("相机配置文件的色相饱和度表或外观表无效。")
        case .invalidToneCurve:
            return L10n.text("相机配置文件的色调曲线无效。")
        case .unsupportedStages:
            return L10n.text("相机配置文件包含暂不支持的处理阶段。")
        case .cameraModelMismatch:
            return L10n.text("该相机配置文件与当前照片的相机型号不匹配。")
        case .unsupportedSource:
            return L10n.text("当前照片不支持相机输入配置（仅支持普通三色 RAW）。")
        case .unsupportedProcessingVersion:
            return L10n.text("相机输入配置仅支持处理版本 v4 及以上。")
        case .nonIdentityDngCalibration:
            return L10n.text("当前 DNG 包含非单位相机校准矩阵，暂不支持相机输入配置。")
        case .dngVersionTooNew:
            return L10n.text("相机配置文件的 DNG 版本过高，暂不支持。")
        }
    }
}

public enum CameraInputProfileStoreError: Error, Equatable, Sendable {
    case invalidExtension
    case tooLarge
    case ioFailed
    case probeFailed(CameraInputProfileErrorCode)
    case incompatible(CameraInputProfileErrorCode)
    case missingProfile
    case hashMismatch

    public var localizedMessage: String {
        switch self {
        case .invalidExtension:
            return L10n.text("请选择 .dcp 格式的相机配置文件。")
        case .tooLarge:
            return CameraInputProfileErrorCode.tooLarge.localizedReason
        case .ioFailed:
            return L10n.text("无法读取相机配置文件。")
        case .probeFailed(let code), .incompatible(let code):
            return code.localizedReason.isEmpty ? L10n.text("相机配置文件校验失败。") : code.localizedReason
        case .missingProfile:
            return L10n.text("找不到已导入的相机输入配置文件，请重新导入。")
        case .hashMismatch:
            return L10n.text("相机输入配置文件内容已变更或校验失败，请重新导入。")
        }
    }
}

public struct CameraInputProfileCapabilityFlags: OptionSet, Codable, Equatable, Hashable, Sendable {
    public let rawValue: UInt32
    public init(rawValue: UInt32) { self.rawValue = rawValue }

    public static let forwardMatrix = CameraInputProfileCapabilityFlags(rawValue: UInt32(SONY2FUJI_INPUT_PROFILE_FLAG_FORWARD_MATRIX))
    public static let hueSatMap = CameraInputProfileCapabilityFlags(rawValue: UInt32(SONY2FUJI_INPUT_PROFILE_FLAG_HUE_SAT_MAP))
    public static let lookTable = CameraInputProfileCapabilityFlags(rawValue: UInt32(SONY2FUJI_INPUT_PROFILE_FLAG_LOOK_TABLE))
    public static let toneCurve = CameraInputProfileCapabilityFlags(rawValue: UInt32(SONY2FUJI_INPUT_PROFILE_FLAG_TONE_CURVE))
}

public struct CameraInputProfileProbeInfo: Equatable, Hashable, Sendable {
    public let errorCode: CameraInputProfileErrorCode
    public let calibrationCount: UInt32
    public let illuminant1: UInt32
    public let illuminant2: UInt32
    public let capabilities: CameraInputProfileCapabilityFlags
    public let matchesRaw: Bool
    public let rawErrorCode: CameraInputProfileErrorCode
    public let defaultBlackRender: UInt32
    public let baselineExposureOffset: Double
    public let sha256: String
    public let uniqueCameraModel: String
    public let profileName: String
}

public struct DngEmbeddedProfileEntry: Codable, Equatable, Hashable, Sendable, Identifiable {
    public let dngProfileIndex: Int
    public let profileName: String
    public let uniqueCameraModel: String
    public let sha256: String
    public let calibrationCount: Int
    public let illuminant1: Int
    public let illuminant2: Int
    public let hasForwardMatrix: Bool
    public let hasHueSatMap: Bool
    public let hasLookTable: Bool
    public let hasToneCurve: Bool

    public var id: Int { dngProfileIndex }

    public var displayName: String {
        let trimmed = profileName.trimmingCharacters(in: .whitespacesAndNewlines)
        return trimmed.isEmpty ? "#\(dngProfileIndex + 1)" : trimmed
    }

    private enum CodingKeys: String, CodingKey {
        case dngProfileIndex = "dng_profile_index"
        case profileName = "profile_name"
        case uniqueCameraModel = "unique_camera_model"
        case sha256
        case calibrationCount = "calibration_count"
        case illuminant1 = "illuminant_1"
        case illuminant2 = "illuminant_2"
        case hasForwardMatrix = "has_forward_matrix"
        case hasHueSatMap = "has_hue_sat_map"
        case hasLookTable = "has_look_table"
        case hasToneCurve = "has_tone_curve"
    }
}

public struct StoredCameraInputProfileRecord: Codable, Equatable, Hashable, Sendable, Identifiable {
    public let sha256: String
    public let profileName: String
    public let uniqueCameraModel: String
    public let capabilities: UInt32
    public let importedAt: Date

    public var id: String { sha256 }

    public var displayName: String {
        let trimmed = profileName.trimmingCharacters(in: .whitespacesAndNewlines)
        return trimmed.isEmpty ? "DCP (\(sha256.prefix(8)))" : trimmed
    }

    public var capabilityFlags: CameraInputProfileCapabilityFlags {
        CameraInputProfileCapabilityFlags(rawValue: capabilities)
    }
}

public enum CameraInputProfileBridge {
    private static func decodeCString<T>(_ tuple: T) -> String {
        withUnsafeBytes(of: tuple) { raw in
            let bytes = raw.prefix { $0 != 0 }
            return String(decoding: bytes, as: UTF8.self)
        }
    }

    public static func probe(dcpURL: URL, rawURL: URL? = nil) throws -> CameraInputProfileProbeInfo {
        var info = sony2fuji_camera_input_profile_info()
        info.version = UInt32(SONY2FUJI_CAMERA_INPUT_PROFILE_INFO_VERSION)
        info.struct_size = UInt32(MemoryLayout<sony2fuji_camera_input_profile_info>.size)

        let status: sony2fuji_status = dcpURL.path.withCString { dcpPtr in
            if let rawURL {
                return rawURL.path.withCString { rawPtr in
                    sony2fuji_probe_camera_input_profile(dcpPtr, rawPtr, &info)
                }
            }
            return sony2fuji_probe_camera_input_profile(dcpPtr, nil, &info)
        }

        let errCode = CameraInputProfileErrorCode(rawValue: info.error_code) ?? .malformed
        if status != SONY2FUJI_STATUS_OK {
            if status == SONY2FUJI_STATUS_IO_ERROR {
                throw CameraInputProfileStoreError.ioFailed
            }
            throw CameraInputProfileStoreError.probeFailed(errCode == .ok ? .malformed : errCode)
        }

        let rawErr = CameraInputProfileErrorCode(rawValue: info.raw_error_code) ?? .unsupportedSource
        return CameraInputProfileProbeInfo(
            errorCode: errCode,
            calibrationCount: info.calibration_count,
            illuminant1: info.illuminant_1,
            illuminant2: info.illuminant_2,
            capabilities: CameraInputProfileCapabilityFlags(rawValue: info.flags),
            matchesRaw: info.matches_raw != 0,
            rawErrorCode: rawErr,
            defaultBlackRender: info.default_black_render,
            baselineExposureOffset: info.baseline_exposure_offset,
            sha256: decodeCString(info.sha256_hex),
            uniqueCameraModel: decodeCString(info.unique_camera_model),
            profileName: decodeCString(info.profile_name)
        )
    }

    public static func listDngEmbeddedProfiles(dngURL: URL) throws -> [DngEmbeddedProfileEntry] {
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        let status = dngURL.path.withCString { ptr in
            sony2fuji_list_dng_embedded_profiles(ptr, &blob)
        }
        guard status == SONY2FUJI_STATUS_OK else {
            throw status == SONY2FUJI_STATUS_IO_ERROR
                ? CameraInputProfileStoreError.ioFailed
                : CameraInputProfileStoreError.probeFailed(.malformed)
        }
        guard let dataPtr = blob.data, blob.size_bytes > 0 else { return [] }
        let data = Data(bytes: dataPtr, count: blob.size_bytes)
        return (try? JSONDecoder().decode([DngEmbeddedProfileEntry].self, from: data)) ?? []
    }
}

public enum CameraInputProfileStore {
    public static let maxFileBytes = 128 * 1024 * 1024

    public static var directory: URL {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("RawLab/InputProfiles", isDirectory: true)
    }

    public static func assetURL(forSHA256 sha256: String, in directory: URL = Self.directory) -> URL {
        directory.appendingPathComponent(sha256).appendingPathExtension("dcp")
    }

    private static func indexURL(in directory: URL) -> URL {
        directory.appendingPathComponent("index.json")
    }

    private static func sha256Hex(of data: Data) -> String {
        let digest = SHA256.hash(data: data)
        return digest.map { String(format: "%02x", $0) }.joined()
    }

    private static func readBoundedBytes(from url: URL) throws -> Data {
        let values = try? url.resourceValues(forKeys: [.fileSizeKey, .isRegularFileKey])
        if values?.isRegularFile == false {
            throw CameraInputProfileStoreError.ioFailed
        }
        if let size = values?.fileSize, size > maxFileBytes {
            throw CameraInputProfileStoreError.tooLarge
        }
        guard let data = try? Data(contentsOf: url, options: .mappedIfSafe) else {
            throw CameraInputProfileStoreError.ioFailed
        }
        guard !data.isEmpty else {
            throw CameraInputProfileStoreError.probeFailed(.malformed)
        }
        guard data.count <= maxFileBytes else {
            throw CameraInputProfileStoreError.tooLarge
        }
        return data
    }

    @discardableResult
    public static func install(
        from sourceURL: URL,
        matchingRawURL rawURL: URL? = nil,
        in directory: URL = Self.directory
    ) throws -> (settings: CameraInputProfileSettings, info: CameraInputProfileProbeInfo) {
        let access = sourceURL.startAccessingSecurityScopedResource()
        defer { if access { sourceURL.stopAccessingSecurityScopedResource() } }

        guard sourceURL.pathExtension.lowercased() == "dcp" else {
            throw CameraInputProfileStoreError.invalidExtension
        }
        let bytes = try readBoundedBytes(from: sourceURL)
        let fm = FileManager.default
        do {
            try fm.createDirectory(at: directory, withIntermediateDirectories: true)
        } catch {
            throw CameraInputProfileStoreError.ioFailed
        }
        let staging = directory.appendingPathComponent(".import-\(UUID().uuidString).dcp")
        defer { try? fm.removeItem(at: staging) }
        do {
            try bytes.write(to: staging, options: .withoutOverwriting)
        } catch {
            throw CameraInputProfileStoreError.ioFailed
        }

        let info = try CameraInputProfileBridge.probe(dcpURL: staging, rawURL: rawURL)
        guard CameraInputProfileSettings.isValidLowerHexSHA256(info.sha256) else {
            throw CameraInputProfileStoreError.probeFailed(.malformed)
        }
        if rawURL != nil && !info.matchesRaw {
            throw CameraInputProfileStoreError.incompatible(
                info.rawErrorCode == .ok ? .cameraModelMismatch : info.rawErrorCode
            )
        }

        let dest = assetURL(forSHA256: info.sha256, in: directory)
        do {
            try bytes.write(to: dest, options: .atomic)
        } catch {
            throw CameraInputProfileStoreError.ioFailed
        }

        let fallbackName = sourceURL.deletingPathExtension().lastPathComponent
        let resolvedName = info.profileName.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
            ? fallbackName
            : info.profileName
        let record = StoredCameraInputProfileRecord(
            sha256: info.sha256,
            profileName: resolvedName,
            uniqueCameraModel: info.uniqueCameraModel,
            capabilities: info.capabilities.rawValue,
            importedAt: Date()
        )
        upsertIndex(record, in: directory)

        let settings = CameraInputProfileSettings(
            source: .dcpFile,
            sha256: info.sha256,
            dngProfileIndex: nil,
            profileName: resolvedName,
            uniqueCameraModel: info.uniqueCameraModel.isEmpty ? nil : info.uniqueCameraModel,
            hueSatMap: true,
            lookTable: true,
            toneCurve: false
        )
        return (settings, info)
    }

    @discardableResult
    public static func verifiedURL(
        for profile: CameraInputProfileSettings,
        in directory: URL = Self.directory
    ) throws -> URL {
        guard profile.source == .dcpFile,
              let expectedSHA = profile.sha256,
              CameraInputProfileSettings.isValidLowerHexSHA256(expectedSHA) else {
            throw CameraInputProfileStoreError.missingProfile
        }
        let url = assetURL(forSHA256: expectedSHA, in: directory)
        guard FileManager.default.isReadableFile(atPath: url.path) else {
            throw CameraInputProfileStoreError.missingProfile
        }
        let bytes = try readBoundedBytes(from: url)
        let actualSHA = sha256Hex(of: bytes)
        guard actualSHA == expectedSHA else {
            throw CameraInputProfileStoreError.hashMismatch
        }
        return url
    }

    public static func resolveURLIfValid(
        for profile: CameraInputProfileSettings,
        in directory: URL = Self.directory
    ) -> URL? {
        try? verifiedURL(for: profile, in: directory)
    }

    public static func listImportedProfiles(
        matchingCameraModel uniqueCameraModel: String? = nil,
        in directory: URL = Self.directory
    ) -> [StoredCameraInputProfileRecord] {
        let fm = FileManager.default
        let decoded = loadIndex(in: directory).filter { record in
            fm.isReadableFile(atPath: assetURL(forSHA256: record.sha256, in: directory).path)
        }
        let filtered: [StoredCameraInputProfileRecord]
        if let target = uniqueCameraModel?.trimmingCharacters(in: .whitespacesAndNewlines), !target.isEmpty {
            let needle = target.lowercased()
            filtered = decoded.filter { rec in
                let model = rec.uniqueCameraModel.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
                return model.isEmpty || model == needle
            }
        } else {
            filtered = decoded
        }
        return filtered.sorted { $0.importedAt > $1.importedAt }
    }

    private static func loadIndex(in directory: URL) -> [StoredCameraInputProfileRecord] {
        guard let data = try? Data(contentsOf: indexURL(in: directory)) else { return [] }
        return (try? JSONDecoder().decode([StoredCameraInputProfileRecord].self, from: data)) ?? []
    }

    private static func upsertIndex(_ record: StoredCameraInputProfileRecord, in directory: URL) {
        var entries = loadIndex(in: directory).filter { $0.sha256 != record.sha256 }
        entries.insert(record, at: 0)
        if let data = try? JSONEncoder().encode(entries) {
            try? data.write(to: indexURL(in: directory), options: .atomic)
        }
    }
}
