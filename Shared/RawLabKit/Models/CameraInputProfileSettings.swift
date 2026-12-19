import CryptoKit
import Foundation

/// 相机输入配置来源：外部 `.dcp` 文件或 DNG 内嵌相机配置。
public enum CameraInputProfileSource: String, Codable, Equatable, Hashable, Sendable {
    case dcpFile = "dcp_file"
    case dngEmbedded = "dng_embedded"
}

/// WP4 场景线性相机输入配置（仅对处理 v4 普通 RAW 生效）。
public struct CameraInputProfileSettings: Codable, Equatable, Hashable, Sendable {
    public static let maxDngProfileIndex = 1024

    public var source: CameraInputProfileSource
    public var sha256: String?
    public var dngProfileIndex: Int?
    public var profileName: String?
    public var uniqueCameraModel: String?
    public var hueSatMap: Bool
    public var lookTable: Bool
    public var toneCurve: Bool

    public init(
        source: CameraInputProfileSource,
        sha256: String? = nil,
        dngProfileIndex: Int? = nil,
        profileName: String? = nil,
        uniqueCameraModel: String? = nil,
        hueSatMap: Bool = true,
        lookTable: Bool = true,
        toneCurve: Bool = false
    ) {
        self.source = source
        self.sha256 = sha256
        self.dngProfileIndex = dngProfileIndex
        self.profileName = profileName
        self.uniqueCameraModel = uniqueCameraModel
        self.hueSatMap = hueSatMap
        self.lookTable = lookTable
        self.toneCurve = toneCurve
    }

    public static func isValidLowerHexSHA256(_ value: String) -> Bool {
        guard value.utf8.count == 64 else { return false }
        for b in value.utf8 {
            let isDigit = b >= 48 && b <= 57
            let isLowerHex = b >= 97 && b <= 102
            if !isDigit && !isLowerHex { return false }
        }
        return true
    }

    public var isValid: Bool {
        switch source {
        case .dcpFile:
            guard dngProfileIndex == nil,
                  let digest = sha256,
                  Self.isValidLowerHexSHA256(digest) else {
                return false
            }
            return true
        case .dngEmbedded:
            guard let index = dngProfileIndex,
                  (0...Self.maxDngProfileIndex).contains(index) else {
                return false
            }
            if let digest = sha256, !digest.isEmpty, !Self.isValidLowerHexSHA256(digest) {
                return false
            }
            return true
        }
    }

    /// 对应 `RFB1Tag.inputProfileFlags`（0x0014）：bit0=hueSatMap, bit1=lookTable, bit2=toneCurve。
    public var flagBitmask: UInt32 {
        (hueSatMap ? 1 : 0) | (lookTable ? 2 : 0) | (toneCurve ? 4 : 0)
    }

    public var displayName: String {
        if let name = profileName?.trimmingCharacters(in: .whitespacesAndNewlines), !name.isEmpty {
            return name
        }
        switch source {
        case .dcpFile:
            if let digest = sha256, digest.count >= 8 {
                return "DCP (\(digest.prefix(8)))"
            }
            return "DCP"
        case .dngEmbedded:
            if let index = dngProfileIndex {
                return "#\(index + 1)"
            }
            return "DNG"
        }
    }

    private enum CodingKeys: String, CodingKey {
        case source, sha256, dngProfileIndex, profileName, uniqueCameraModel, hueSatMap, lookTable, toneCurve
    }

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        source = try c.decode(CameraInputProfileSource.self, forKey: .source)
        sha256 = try c.decodeIfPresent(String.self, forKey: .sha256)
        dngProfileIndex = try c.decodeIfPresent(Int.self, forKey: .dngProfileIndex)
        profileName = try c.decodeIfPresent(String.self, forKey: .profileName)
        uniqueCameraModel = try c.decodeIfPresent(String.self, forKey: .uniqueCameraModel)
        hueSatMap = try c.decodeIfPresent(Bool.self, forKey: .hueSatMap) ?? true
        lookTable = try c.decodeIfPresent(Bool.self, forKey: .lookTable) ?? true
        toneCurve = try c.decodeIfPresent(Bool.self, forKey: .toneCurve) ?? false
    }

    public func encode(to encoder: Encoder) throws {
        var c = encoder.container(keyedBy: CodingKeys.self)
        try c.encode(source, forKey: .source)
        try c.encodeIfPresent(sha256, forKey: .sha256)
        try c.encodeIfPresent(dngProfileIndex, forKey: .dngProfileIndex)
        if let name = profileName, !name.isEmpty {
            try c.encode(name, forKey: .profileName)
        }
        if let model = uniqueCameraModel, !model.isEmpty {
            try c.encode(model, forKey: .uniqueCameraModel)
        }
        try c.encode(hueSatMap, forKey: .hueSatMap)
        try c.encode(lookTable, forKey: .lookTable)
        try c.encode(toneCurve, forKey: .toneCurve)
    }
}

/// 纯 Swift 管理目录与哈希校验辅助（不依赖 C ABI，可供仅链接 `RawLabKit` 的预览缓存与导出校验使用）。
public enum CameraInputProfileLibrary {
    public static let maxFileBytes = 128 * 1024 * 1024

    public enum LookupError: Error, Equatable, Sendable {
        case missingProfile
        case hashMismatch
        case tooLarge
        case ioFailed
    }

    public static var directory: URL {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("RawLab/InputProfiles", isDirectory: true)
    }

    public static func assetURL(forSHA256 sha256: String, in directory: URL = Self.directory) -> URL {
        directory.appendingPathComponent(sha256).appendingPathExtension("dcp")
    }

    @discardableResult
    public static func verifiedURL(
        for profile: CameraInputProfileSettings,
        in directory: URL = Self.directory
    ) throws -> URL {
        guard profile.source == .dcpFile,
              let expectedSHA = profile.sha256,
              CameraInputProfileSettings.isValidLowerHexSHA256(expectedSHA) else {
            throw LookupError.missingProfile
        }
        let url = assetURL(forSHA256: expectedSHA, in: directory)
        guard FileManager.default.isReadableFile(atPath: url.path) else {
            throw LookupError.missingProfile
        }
        let values = try? url.resourceValues(forKeys: [.fileSizeKey, .isRegularFileKey])
        if values?.isRegularFile == false { throw LookupError.ioFailed }
        if let size = values?.fileSize, size > maxFileBytes { throw LookupError.tooLarge }
        guard let data = try? Data(contentsOf: url, options: .mappedIfSafe) else {
            throw LookupError.ioFailed
        }
        guard !data.isEmpty, data.count <= maxFileBytes else {
            throw data.isEmpty ? LookupError.hashMismatch : LookupError.tooLarge
        }
        let actualSHA = SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
        guard actualSHA == expectedSHA else {
            throw LookupError.hashMismatch
        }
        return url
    }

    public static func resolveURLIfValid(
        for profile: CameraInputProfileSettings,
        in directory: URL = Self.directory
    ) -> URL? {
        try? verifiedURL(for: profile, in: directory)
    }
}
