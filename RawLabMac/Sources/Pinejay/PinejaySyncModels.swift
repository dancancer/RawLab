import Foundation
import RawLabKit

// MARK: - 松鸦编辑同步 API DTO

struct PinejayEditSummary: Codable, Equatable, Sendable {
    var look: String?
    var monochrome: Bool
    var hdr: Bool
    var localAdjustments: Bool
    var cropAspect: String?

    enum CodingKeys: String, CodingKey {
        case look, monochrome, hdr
        case localAdjustments = "local_adjustments"
        case cropAspect = "crop_aspect"
    }

    init(
        look: String? = nil,
        monochrome: Bool = false,
        hdr: Bool = false,
        localAdjustments: Bool = false,
        cropAspect: String? = nil
    ) {
        self.look = look
        self.monochrome = monochrome
        self.hdr = hdr
        self.localAdjustments = localAdjustments
        self.cropAspect = cropAspect
    }

    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        look = try c.decodeIfPresent(String.self, forKey: .look)
        monochrome = try c.decodeIfPresent(Bool.self, forKey: .monochrome) ?? false
        hdr = try c.decodeIfPresent(Bool.self, forKey: .hdr) ?? false
        localAdjustments = try c.decodeIfPresent(Bool.self, forKey: .localAdjustments) ?? false
        cropAspect = try c.decodeIfPresent(String.self, forKey: .cropAspect)
    }

    func jsonObject() -> [String: Any] {
        var obj: [String: Any] = [
            "monochrome": monochrome,
            "hdr": hdr,
            "local_adjustments": localAdjustments
        ]
        if let look, !look.isEmpty { obj["look"] = String(look.prefix(200)) }
        if let cropAspect, !cropAspect.isEmpty { obj["crop_aspect"] = String(cropAspect.prefix(40)) }
        return obj
    }
}

struct PinejayEditFileRef: Codable, Equatable, Sendable {
    let fileID: Int
    let photoID: Int

    enum CodingKeys: String, CodingKey {
        case fileID = "file_id"
        case photoID = "photo_id"
    }
}

/// 松鸦返回的一条编辑记录（`PUT`/`DELETE`/`changes`/`conflict.current` 共用结构）。
struct PinejayRemoteEditRecord: Codable, Equatable, Sendable {
    let epoch: String
    let fingerprint: String
    let files: [PinejayEditFileRef]
    let version: Int
    let seq: Int
    let cleared: Bool
    let stateJSON: String?
    let unknownSlicesJSON: String?
    let summary: PinejayEditSummary?
    let updatedAt: String?
    let snapshotsCount: Int

    var photoIDs: [Int] { files.map(\.photoID) }

    var metadataOnly: PinejayRemoteEditMeta {
        PinejayRemoteEditMeta(
            epoch: epoch,
            fingerprint: fingerprint.lowercased(),
            files: files,
            version: version,
            seq: seq,
            cleared: cleared,
            summary: summary,
            updatedAt: updatedAt,
            snapshotsCount: snapshotsCount
        )
    }
}

/// 精简的远端已知编辑元数据（不存完整 `stateJSON`/`unknownSlicesJSON`，2000+ 张时磁盘与内存保持轻巧）。
struct PinejayRemoteEditMeta: Codable, Equatable, Sendable {
    let epoch: String
    let fingerprint: String
    let files: [PinejayEditFileRef]
    let version: Int
    let seq: Int
    let cleared: Bool
    let summary: PinejayEditSummary?
    let updatedAt: String?
    let snapshotsCount: Int

    var photoIDs: [Int] { files.map(\.photoID) }

    func toRecord(payload: PinejayCachedEditPayload?) -> PinejayRemoteEditRecord {
        PinejayRemoteEditRecord(
            epoch: epoch,
            fingerprint: fingerprint,
            files: files,
            version: version,
            seq: seq,
            cleared: cleared,
            stateJSON: cleared ? nil : payload?.stateJSON,
            unknownSlicesJSON: cleared ? nil : payload?.unknownSlicesJSON,
            summary: summary,
            updatedAt: updatedAt,
            snapshotsCount: snapshotsCount
        )
    }
}

/// 仅对本机有原图缓存（或已打开过）的照片持久化保存的完整编辑体，供离线重开恢复。
struct PinejayCachedEditPayload: Codable, Equatable, Sendable {
    var stateJSON: String?
    var unknownSlicesJSON: String?
}

/// 本机当前编辑所依据的版本基线（仅在打开照片、应用远端版本、或自身写回成功时更新，绝不被未应用的远端增量静默推进）。
struct PinejayAppliedBase: Codable, Equatable, Sendable {
    var version: Int
    var epoch: String?
    var stateJSON: String?
    var unknownSlicesJSON: String?
}

/// `GET /files/{id}/edit` 中原文件被外部软件原地改动后返回的旧编辑。
struct PinejayPreviousEdit: Equatable, Sendable {
    let fingerprint: String
    let version: Int
    let stateJSON: String
    let unknownSlicesJSON: String?
    let summary: PinejayEditSummary?
    let updatedAt: String?
}

/// `GET /files/{id}/edit` 响应。
struct PinejayFileEditResponse: Equatable, Sendable {
    let epoch: String
    let fileID: Int
    let photoID: Int
    let fileName: String
    let fingerprint: String?
    let version: Int
    let seq: Int
    let cleared: Bool
    let stateJSON: String?
    let unknownSlicesJSON: String?
    let summary: PinejayEditSummary?
    let updatedAt: String?
    let snapshotsCount: Int
    let previous: PinejayPreviousEdit?
    /// 松鸦自动修图的参数；没有自动修过，或者用户选了保留原样时为空。
    let autoRecipeJSON: String?

    func asRemoteRecord(resolvedFingerprint: String) -> PinejayRemoteEditRecord {
        PinejayRemoteEditRecord(
            epoch: epoch,
            fingerprint: resolvedFingerprint.lowercased(),
            files: [PinejayEditFileRef(fileID: fileID, photoID: photoID)],
            version: version,
            seq: seq,
            cleared: cleared,
            stateJSON: stateJSON,
            unknownSlicesJSON: unknownSlicesJSON,
            summary: summary,
            updatedAt: updatedAt,
            snapshotsCount: snapshotsCount
        )
    }
}

struct PinejayEditChangesResponse: Equatable, Sendable {
    let epoch: String
    let changes: [PinejayRemoteEditRecord]
    let nextAfter: Int
    let hasMore: Bool
    let latestSeq: Int
}

struct PinejayRemoteSnapshotMeta: Identifiable, Equatable, Sendable {
    let id: Int
    let version: Int
    let summary: PinejayEditSummary?
    let createdAt: String?
}

struct PinejayRemoteSnapshotDetail: Equatable, Sendable {
    let id: Int
    let version: Int
    let fingerprint: String
    let stateJSON: String
    let unknownSlicesJSON: String?
    let summary: PinejayEditSummary?
    let createdAt: String?
}

struct PinejayEditConflict: Error, Equatable, Sendable {
    enum Reason: String, Sendable {
        case versionMismatch = "version_mismatch"
        case epochChanged = "epoch_changed"
        case unknown
    }
    let reason: Reason
    let epoch: String
    let current: PinejayRemoteEditRecord
}

// MARK: - 待发队列

enum PinejayOutboxOp: String, Codable, Equatable, Sendable {
    case put
    case delete
}

struct PinejayOutboxEntry: Codable, Equatable, Sendable {
    let fingerprint: String
    var op: PinejayOutboxOp
    var stateJSON: String?
    var unknownSlicesJSON: String?
    var summary: PinejayEditSummary?
    var baseVersion: Int
    var baseEpoch: String?
    var updatedAtMs: Int64
    var generation: UInt64
    var lastError: String?
    var photoID: Int?
}

struct PinejayPulledPageActions: Sendable {
    let conflicts: [(PinejayOutboxEntry, PinejayRemoteEditRecord)]
    let openPhotoUpdate: PinejayRemoteEditRecord?
    let consumedSelfWriteKeys: [String]
}

// MARK: - 同步状态与画布横幅状态

enum PinejaySyncFooterState: Equatable, Sendable {
    case empty
    case synced
    case pending(Int)
    case failed(Int, String)
    /// 编辑都同步了，正在传修好的图，还剩几张。
    case sendingRenders(Int)
    /// 有一张修好的图松鸦不收，附一句原因。
    case renderRefused(String)
}

struct PinejayPendingPreviousPrompt: Equatable, Sendable {
    let libraryID: String
    let photoID: Int
    let fileID: Int
    let fileName: String
    let fingerprint: String
    let epoch: String
    let previous: PinejayPreviousEdit
}

struct PinejaySyncNoticeBanner: Equatable, Sendable {
    enum Kind: Equatable, Sendable {
        case conflictKeptLocal
        case conflictAdoptedRemote
        case readOnlyUnsupported
        case autoRecipe
        /// 侧栏看不到时，画布顶部显示的打开出错提示。
        case openFailed
    }
    let id = UUID()
    let fingerprint: String
    let kind: Kind
    let message: String
}

// MARK: - 编辑编解码、未知字段保护、摘要提取与时间解析

enum PinejayEditCodec {
    enum DecodeOutcome {
        case decoded(PhotoEditState)
        case unsupportedReadOnly(String)
    }

    private static let knownStateKeys: Set<String> = ["settings", "filmID", "masterRecipeID", "updatedAt"]
    private static let knownAdjustmentKeys: Set<String> = [
        "settingsVersion", "schemaVersion", "toneCurveConfig", "colorGrading", "atmosphere", "toneControls",
        "processing", "rawDetail", "captureSharpening", "inputProfile", "x3fMode", "hdr", "proRAWDecodeVersion",
        "exposureMode", "exposure", "temperature", "tint", "whiteBalanceMode", "asShotWhiteBalance", "strength",
        "contrast", "highlights", "shadows", "toneCurve", "saturation", "sharpening",
        "rawNoiseReduction", "chromaNoiseReduction", "waveletNoiseReduction",
        "aiDenoiseEnabled", "aiDenoiseBlend", "aiDenoiseMode", "hdrCameraAI", "photoEffects", "hsl",
        "lensCorrection", "geometry", "localMasks", "spotHeal",
        "supportsRawNoiseReduction", "masterRecipeID", "masterRecipeSettingsVersion",
        "lutID", "lutStrength", "denoise", "displayChromaDenoise",
        "cameraCalibration", "pointColor", "selectiveColor", "bwMixer", "sharpenV2", "filmOptics"
    ]

    /// 将 `PhotoEditState` 编码为紧凑 JSON 对象字符串，并保留既有 `stateJSON` 中本版本不认识的字段。
    static func encodeStateJSON(_ state: PhotoEditState, preservingUnknownFrom existingStateJSON: String? = nil) throws -> String {
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.sortedKeys]
        let encoded = try encoder.encode(state)
        let merged = mergeUnknownFields(from: existingStateJSON, into: encoded)
        return String(decoding: merged, as: UTF8.self)
    }

    /// 解码松鸦下发的 `stateJSON`：若包含无法识别的必需版本/字段，返回 `.unsupportedReadOnly` 以只读打开而不丢数据。
    static func decodeStateJSON(_ stateJSON: String, unknownSlicesJSON: String? = nil) -> DecodeOutcome {
        guard let data = stateJSON.data(using: .utf8) else {
            return .unsupportedReadOnly(L10n.text("这份编辑包含当前版本无法识别的内容，已按只读方式打开，原记录不会被覆盖。"))
        }
        if hasRequiredUnsupportedMarker(in: data) || hasRequiredUnsupportedMarker(in: unknownSlicesJSON?.data(using: .utf8)) {
            return .unsupportedReadOnly(L10n.text("这份编辑来自更新版本的 RawLab，包含当前版本不支持的必需效果，已按只读方式打开。"))
        }
        let decoder = JSONDecoder()
        decoder.userInfo[Adjustments.legacyFormatHintKey] = Adjustments.LegacyWireFlavor.mac
        do {
            let state = try decoder.decode(PhotoEditState.self, from: data)
            try state.settings.validateResetValues()
            if state.settings.isHDREditing {
                var sdr = state.settings
                sdr.hdr?.mode = .sdr
                try sdr.validateResetValues()
            } else if state.settings.hdr?.isValid == false {
                return .unsupportedReadOnly(L10n.text("这份编辑包含当前版本无法识别的内容，已按只读方式打开，原记录不会被覆盖。"))
            }
            return .decoded(state)
        } catch {
            return .unsupportedReadOnly(L10n.text("这份编辑包含当前版本无法识别的内容，已按只读方式打开，原记录不会被覆盖。"))
        }
    }

    static func hasRequiredUnsupportedMarker(in data: Data?) -> Bool {
        guard let data,
              let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            return false
        }
        if let required = obj["required_features"] as? [Any], !required.isEmpty { return true }
        if let required = obj["requiredFeatures"] as? [Any], !required.isEmpty { return true }
        if let minVer = obj["min_supported_version"] as? Int, minVer > 25 { return true }
        if let settings = obj["settings"] as? [String: Any] {
            if let required = settings["required_features"] as? [Any], !required.isEmpty { return true }
            if let required = settings["requiredFeatures"] as? [Any], !required.isEmpty { return true }
        }
        return false
    }

    private static func mergeUnknownFields(from existingJSON: String?, into encodedData: Data) -> Data {
        guard let existingJSON,
              let existingData = existingJSON.data(using: .utf8),
              let existingRoot = (try? JSONSerialization.jsonObject(with: existingData)) as? [String: Any],
              var encodedRoot = (try? JSONSerialization.jsonObject(with: encodedData)) as? [String: Any] else {
            return encodedData
        }
        for (k, v) in existingRoot where !knownStateKeys.contains(k) && encodedRoot[k] == nil {
            encodedRoot[k] = v
        }
        if let srcSettings = existingRoot["settings"] as? [String: Any],
           var dstSettings = encodedRoot["settings"] as? [String: Any] {
            for (k, v) in srcSettings where !knownAdjustmentKeys.contains(k) && dstSettings[k] == nil {
                dstSettings[k] = v
            }
            encodedRoot["settings"] = dstSettings
        }
        return (try? JSONSerialization.data(withJSONObject: encodedRoot, options: [.sortedKeys])) ?? encodedData
    }

    /// 提取供松鸦详情与搜索使用的只读摘要（`look` / `monochrome` / `hdr` / `local_adjustments` / `crop_aspect`）。
    static func extractSummary(from state: PhotoEditState, lookDisplayName: String? = nil) -> PinejayEditSummary {
        let s = state.settings
        let resolvedLook: String? = {
            if let explicit = lookDisplayName?.trimmingCharacters(in: .whitespacesAndNewlines), !explicit.isEmpty {
                return String(explicit.prefix(200))
            }
            if let recipeID = s.masterRecipeID, !recipeID.isEmpty {
                return String((MasterRecipe.recipe(for: recipeID)?.title ?? recipeID).prefix(200))
            }
            if let hdrName = s.hdr?.lookSettings.name, !hdrName.isEmpty {
                return String(hdrName.prefix(200))
            }
            if let film = state.filmID, !film.isEmpty {
                let cleaned = film.hasPrefix("builtin:") ? String(film.dropFirst("builtin:".count)) : film
                let stem = URL(fileURLWithPath: cleaned).deletingPathExtension().lastPathComponent
                return String((stem.isEmpty ? cleaned : stem).prefix(200))
            }
            return nil
        }()

        let isMonochrome = (s.bwMixer?.enabled == true) || (s.saturation <= -0.99)
        let isHDR = s.isHDREditing
        let hasLocal = !s.localMaskSettings.layers.isEmpty || !s.spotHealSettings.items.isEmpty
        let cropAspect: String? = {
            let g = s.geometrySettings
            let hasCrop = g.cropWidth < 0.999 || g.cropHeight < 0.999 || g.cropX > 0.001 || g.cropY > 0.001
            guard hasCrop else { return nil }
            let w = abs(g.cropWidth)
            let h = abs(g.cropHeight)
            guard w > 0.001, h > 0.001 else { return nil }
            return String(format: "%.2f", w / h)
        }()

        return PinejayEditSummary(
            look: resolvedLook,
            monochrome: isMonochrome,
            hdr: isHDR,
            localAdjustments: hasLocal,
            cropAspect: cropAspect
        )
    }

    static func parseJSONObjectString(_ raw: Any?) -> String? {
        guard let dict = raw as? [String: Any] else { return nil }
        guard let data = try? JSONSerialization.data(withJSONObject: dict, options: [.sortedKeys]) else { return nil }
        return String(decoding: data, as: UTF8.self)
    }

    static func parseJSONObjectDict(_ json: String?) -> [String: Any]? {
        guard let json, let data = json.data(using: .utf8) else { return nil }
        return (try? JSONSerialization.jsonObject(with: data)) as? [String: Any]
    }

    static func parseISO8601Date(_ raw: String?) -> Date? {
        guard let raw, !raw.isEmpty else { return nil }
        let withFrac = ISO8601DateFormatter()
        withFrac.formatOptions = [.withInternetDateTime, .withFractionalSeconds]
        if let d = withFrac.date(from: raw) { return d }
        let plain = ISO8601DateFormatter()
        plain.formatOptions = [.withInternetDateTime]
        return plain.date(from: raw)
    }

    /// 按解析后的 JSON 结构比对待发编辑与松鸦当前记录是否语义一致（不比原始字符串顺序/格式），
    /// 用于识别“写回成功但回包丢失”后的 409 或增量回拉，避免造出假冲突与重复快照。
    static func areSemanticallyEqual(outbox: PinejayOutboxEntry, remote: PinejayRemoteEditRecord) -> Bool {
        switch outbox.op {
        case .delete:
            return remote.cleared || (remote.version == 0 && remote.stateJSON == nil)
        case .put:
            guard !remote.cleared,
                  let localState = parseJSONObjectDict(outbox.stateJSON),
                  let remoteState = parseJSONObjectDict(remote.stateJSON) else {
                return false
            }
            guard jsonValuesEqual(localState, remoteState) else { return false }
            let localUnknown = parseJSONObjectDict(outbox.unknownSlicesJSON) ?? [:]
            let remoteUnknown = parseJSONObjectDict(remote.unknownSlicesJSON) ?? [:]
            return jsonValuesEqual(localUnknown, remoteUnknown)
        }
    }

    static func jsonValuesEqual(_ lhs: Any, _ rhs: Any) -> Bool {
        if lhs is NSNull && rhs is NSNull { return true }
        if let l = lhs as? [String: Any], let r = rhs as? [String: Any] {
            guard l.count == r.count else { return false }
            for (k, lv) in l {
                guard let rv = r[k], jsonValuesEqual(lv, rv) else { return false }
            }
            return true
        }
        if let l = lhs as? [Any], let r = rhs as? [Any] {
            guard l.count == r.count else { return false }
            for (lv, rv) in zip(l, r) {
                guard jsonValuesEqual(lv, rv) else { return false }
            }
            return true
        }
        if let l = lhs as? String, let r = rhs as? String {
            return l == r
        }
        if let l = lhs as? NSNumber, let r = rhs as? NSNumber {
            let lIsBool = CFGetTypeID(l) == CFBooleanGetTypeID()
            let rIsBool = CFGetTypeID(r) == CFBooleanGetTypeID()
            if lIsBool != rIsBool { return false }
            if lIsBool { return l.boolValue == r.boolValue }
            let ld = l.doubleValue
            let rd = r.doubleValue
            if ld == rd { return true }
            return abs(ld - rd) <= 1e-9
        }
        return false
    }
}
