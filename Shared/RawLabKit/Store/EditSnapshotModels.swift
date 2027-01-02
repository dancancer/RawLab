import Foundation

public enum EditSnapshotRendition: String, Codable, CaseIterable, Sendable {
    case sdr
    case hdr

    public var badgeTitle: String {
        switch self {
        case .sdr: return "SDR"
        case .hdr: return "HDR"
        }
    }
}

public struct EditSnapshotEntry: Identifiable, Equatable, Sendable {
    public let snapshotID: String
    public let photoKey: String
    public let rendition: EditSnapshotRendition
    public let name: String
    public let schemaVersion: Int
    public let payloadJSON: Data
    public let createdAtMs: Int64
    public let updatedAtMs: Int64

    public var id: String { snapshotID }

    public init(
        snapshotID: String,
        photoKey: String,
        rendition: EditSnapshotRendition,
        name: String,
        schemaVersion: Int,
        payloadJSON: Data,
        createdAtMs: Int64,
        updatedAtMs: Int64
    ) {
        self.snapshotID = snapshotID
        self.photoKey = photoKey
        self.rendition = rendition
        self.name = name
        self.schemaVersion = schemaVersion
        self.payloadJSON = payloadJSON
        self.createdAtMs = createdAtMs
        self.updatedAtMs = updatedAtMs
    }

    public init?(coreRecord: CoreEditSnapshotRecord) {
        guard let rendition = EditSnapshotRendition(rawValue: coreRecord.rendition) else {
            return nil
        }
        self.init(
            snapshotID: coreRecord.snapshotID,
            photoKey: coreRecord.photoKey,
            rendition: rendition,
            name: coreRecord.name,
            schemaVersion: coreRecord.schemaVersion,
            payloadJSON: coreRecord.payloadJSON,
            createdAtMs: coreRecord.createdAtMs,
            updatedAtMs: coreRecord.updatedAtMs
        )
    }

    public func decodeState(flavor: Adjustments.LegacyWireFlavor = .mac) throws -> PhotoEditState {
        let state = try EditRecordCodec.decoder(flavor: flavor).decode(PhotoEditState.self, from: payloadJSON)
        try EditRecordCodec.validateState(state, isMac: flavor == .mac, rawData: payloadJSON)
        return state
    }

    public static func encodeCanonicalPayload(
        _ state: PhotoEditState,
        rendition: EditSnapshotRendition
    ) throws -> Data {
        var copy = state
        if rendition == .sdr {
            copy.settings.hdr = nil
        }
        copy = copy.withUpdatedAt(Date(timeIntervalSince1970: 0))
        return try EditRecordCodec.encoder(legacyV1: false).encode(copy)
    }

    public static func recommendedSchemaVersion(
        for state: PhotoEditState,
        rendition: EditSnapshotRendition,
        defaultVersion: Int = 23
    ) -> Int {
        if rendition == .sdr && state.settings.curveSettings.usesHuePreserving {
            return 30
        }
        return defaultVersion
    }
}

public struct QuarantinedEditSnapshot: Identifiable, Equatable, Sendable {
    public let snapshotID: String
    public let photoKey: String
    public let rendition: String
    public let name: String
    public let reason: String
    public let rawUnusableBlob: String

    public var id: String { snapshotID }

    public init(
        snapshotID: String,
        photoKey: String,
        rendition: String,
        name: String,
        reason: String,
        rawUnusableBlob: String
    ) {
        self.snapshotID = snapshotID
        self.photoKey = photoKey
        self.rendition = rendition
        self.name = name
        self.reason = reason
        self.rawUnusableBlob = rawUnusableBlob
    }

    public init(coreQuarantined: CoreQuarantinedSnapshot) {
        self.init(
            snapshotID: coreQuarantined.snapshotID,
            photoKey: coreQuarantined.photoKey,
            rendition: coreQuarantined.rendition,
            name: coreQuarantined.name,
            reason: coreQuarantined.reason,
            rawUnusableBlob: coreQuarantined.rawUnusableBlob
        )
    }
}

public struct EditSnapshotListResult: Equatable, Sendable {
    public let snapshots: [EditSnapshotEntry]
    public let quarantined: [QuarantinedEditSnapshot]

    public init(snapshots: [EditSnapshotEntry] = [], quarantined: [QuarantinedEditSnapshot] = []) {
        self.snapshots = snapshots
        self.quarantined = quarantined
    }

    public init(coreList: CoreEditSnapshotList) {
        self.snapshots = coreList.snapshots.compactMap(EditSnapshotEntry.init(coreRecord:))
        self.quarantined = coreList.quarantined.map(QuarantinedEditSnapshot.init(coreQuarantined:))
    }
}

public enum EditSnapshotError: LocalizedError, Equatable, Sendable {
    case storeUnavailable
    case emptyName
    case duplicateName
    case invalidPayload(String)
    case quarantined(String)
    case notFound
    case storeError(String)

    public var errorDescription: String? {
        switch self {
        case .storeUnavailable:
            return L10n.text("当前存储不支持调色快照。")
        case .emptyName:
            return L10n.text("请输入快照名称。")
        case .duplicateName:
            return L10n.text("同名快照已存在，请使用其他名称。")
        case .invalidPayload(let detail):
            return detail.isEmpty ? L10n.text("快照数据无效。") : detail
        case .quarantined(let detail):
            return detail.isEmpty ? L10n.text("此快照已损坏并被隔离，无法应用。") : detail
        case .notFound:
            return L10n.text("未找到此快照，可能已被删除。")
        case .storeError(let message):
            return message.isEmpty ? L10n.text("快照操作失败，请重试。") : message
        }
    }
}
