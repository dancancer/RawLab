import CryptoKit
import Foundation
import os

public enum EditPersistenceError: LocalizedError, Sendable {
    case invalidIdentity, corruptStore, legacyAssetEditNeedsDecision
    public var errorDescription: String? {
        switch self {
        case .invalidIdentity: return L10n.text("无法识别原始照片，调整尚未保存。")
        case .corruptStore: return L10n.text("无法读取已保存的调整，原有记录未被覆盖。")
        case .legacyAssetEditNeedsDecision: return L10n.text("请先打开这张照片，确认是否恢复旧调整。")
        }
    }
}

public extension UnusableEditRecordError {
    init(underlying: Error? = nil) {
        self.init(L10n.text("无法读取已保存的调整，原有记录未被覆盖。"), underlying: underlying)
    }
}

public struct OpenX3fRepairResult<Record> {
    public let record: Record
    public let repaired: Bool
    public let writeError: Error?
    public init(record: Record, repaired: Bool, writeError: Error? = nil) {
        self.record = record
        self.repaired = repaired
        self.writeError = writeError
    }
}

public extension PhotoEditState {
    func repairingLegacyNormalX3f(isX3f: Bool) -> (state: PhotoEditState, changed: Bool) {
        var updated = self
        let changed = updated.settings.repairLegacyNormalX3f(isX3f: isX3f)
        return (updated, changed)
    }
}

public struct PhotoEditRecord: Equatable {
    public let identity: PhotoIdentity
    public let state: PhotoEditState?
    public init(identity: PhotoIdentity, state: PhotoEditState?) { self.identity = identity; self.state = state }
    public func hasSameAdjustments(as other: PhotoEditRecord?) -> Bool {
        guard let other, identity == other.identity else { return false }
        switch (state, other.state) {
        case (nil, nil): return true
        case let (lhs?, rhs?): return lhs.hasSameAdjustments(as: rhs)
        default: return false
        }
    }
    public func repairingLegacyNormalX3f(isX3f: Bool) -> (record: PhotoEditRecord, changed: Bool) {
        guard let state else { return (self, false) }
        let repaired = state.repairingLegacyNormalX3f(isX3f: isX3f)
        guard repaired.changed else { return (self, false) }
        return (PhotoEditRecord(identity: identity, state: repaired.state), true)
    }
}

public struct MacPhotoEditRecord: Equatable {
    public let identity: OriginalFileIdentity
    public let state: PhotoEditState?
    public init(identity: OriginalFileIdentity, state: PhotoEditState?) { self.identity = identity; self.state = state }
    public func repairingLegacyNormalX3f() -> (record: MacPhotoEditRecord, changed: Bool) {
        guard let state else { return (self, false) }
        let isX3f = URL(fileURLWithPath: identity.path).pathExtension.lowercased() == "x3f"
        let repaired = state.repairingLegacyNormalX3f(isX3f: isX3f)
        guard repaired.changed else { return (self, false) }
        return (MacPhotoEditRecord(identity: identity, state: repaired.state), true)
    }
}

internal enum EditRecordCodec {
    struct StoredMigration<Identity: Codable>: Codable {
        let identity: Identity
        var receipt: ProcessingMigrationReceipt<PhotoEditState>
    }

    static var defaultDirectory: URL {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("RawLab/Edits", isDirectory: true)
    }

    static func decoder(flavor: Adjustments.LegacyWireFlavor) -> JSONDecoder {
        let decoder = JSONDecoder(); decoder.userInfo[Adjustments.legacyFormatHintKey] = flavor; return decoder
    }

    static func encoder(legacyV1: Bool) -> JSONEncoder {
        let encoder = JSONEncoder(); encoder.outputFormatting = [.sortedKeys]
        if legacyV1 { encoder.userInfo[Adjustments.legacyV1EncodingKey] = true }
        return encoder
    }

    private static let knownRecordKeys: Set<String> = ["identity", "state"]
    private static let knownStateKeys: Set<String> = ["settings", "filmID", "masterRecipeID", "updatedAt"]
    private static let knownAdjustmentKeys: Set<String> = [
        "settingsVersion", "schemaVersion", "toneCurveConfig", "colorGrading", "atmosphere", "toneControls",
        "processing", "rawDetail", "inputProfile", "x3fMode", "hdr", "proRAWDecodeVersion", "exposureMode", "exposure",
        "temperature", "tint", "whiteBalanceMode", "asShotWhiteBalance", "strength",
        "contrast", "highlights", "shadows", "toneCurve", "saturation", "sharpening",
        "rawNoiseReduction", "chromaNoiseReduction", "waveletNoiseReduction",
        "aiDenoiseEnabled", "aiDenoiseBlend", "aiDenoiseMode", "hdrCameraAI", "photoEffects", "hsl",
        "lensCorrection", "geometry", "localMasks", "spotHeal",
        "supportsRawNoiseReduction", "masterRecipeID", "masterRecipeSettingsVersion",
        "lutID", "lutStrength", "denoise", "displayChromaDenoise",
        "cameraCalibration", "pointColor", "selectiveColor", "bwMixer", "sharpenV2", "filmOptics"
    ]

    static func mergingUnknownFields(from existingData: Data?, into encodedData: Data, hasIdentityWrapper: Bool) -> Data {
        guard let existingData,
              let existingRoot = (try? JSONSerialization.jsonObject(with: existingData)) as? [String: Any],
              var encodedRoot = (try? JSONSerialization.jsonObject(with: encodedData)) as? [String: Any] else {
            return encodedData
        }

        func mergeUnknown(from src: [String: Any], into dst: inout [String: Any], known: Set<String>) {
            for (k, v) in src where !known.contains(k) && dst[k] == nil {
                dst[k] = v
            }
        }

        func mergeState(from srcState: [String: Any], into dstState: inout [String: Any]) {
            mergeUnknown(from: srcState, into: &dstState, known: knownStateKeys)
            if let srcSettings = srcState["settings"] as? [String: Any],
               var dstSettings = dstState["settings"] as? [String: Any] {
                mergeUnknown(from: srcSettings, into: &dstSettings, known: knownAdjustmentKeys)
                dstState["settings"] = dstSettings
            }
        }

        if hasIdentityWrapper {
            mergeUnknown(from: existingRoot, into: &encodedRoot, known: knownRecordKeys)
            if let srcState = existingRoot["state"] as? [String: Any],
               var dstState = encodedRoot["state"] as? [String: Any] {
                mergeState(from: srcState, into: &dstState)
                encodedRoot["state"] = dstState
            }
        } else {
            mergeState(from: existingRoot, into: &encodedRoot)
        }

        return (try? JSONSerialization.data(withJSONObject: encodedRoot, options: [.sortedKeys])) ?? encodedData
    }

    static func validateState(_ state: PhotoEditState, isMac: Bool, rawData: Data? = nil) throws {
        guard state.updatedAt.timeIntervalSince1970.isFinite else {
            throw isMac ? EditorResetBlockedReason.invalidSnapshot("updatedAt") : EditPersistenceError.corruptStore
        }
        do {
            try state.settings.validateResetValues()
            if state.settings.isHDREditing {
                var sdr = state.settings; sdr.hdr?.mode = .sdr; try sdr.validateResetValues()
            } else if state.settings.hdr?.isValid == false {
                throw EditorResetBlockedReason.invalidSnapshot("hdr")
            }
        } catch {
            throw isMac ? error : EditPersistenceError.corruptStore
        }
        if isMac {
            guard state.masterRecipeID == state.settings.masterRecipeID else {
                throw EditorResetBlockedReason.invalidSnapshot("metadata")
            }
        } else if let rawData,
                  let root = (try? JSONSerialization.jsonObject(with: rawData)) as? [String: Any],
                  let settingsDict = root["settings"] as? [String: Any] {
            if let mode = settingsDict["exposureMode"] as? Int, !(0...2).contains(mode) { throw EditPersistenceError.corruptStore }
            if let chroma = settingsDict["displayChromaDenoise"] as? Int, !(0...2).contains(chroma) { throw EditPersistenceError.corruptStore }
            if let effects = settingsDict["photoEffects"] as? [String: Any] {
                for p in PhotoEffectParameter.allCases where (effects[p.rawValue] as? Double).map({ !$0.isFinite || !p.range.contains($0) }) == true {
                    throw EditPersistenceError.corruptStore
                }
            }
        }
    }

    static func parseMigration<Identity: Codable>(
        _ data: Data?, flavor: Adjustments.LegacyWireFlavor, isMac: Bool, matches: (Identity) -> Bool = { _ in true }
    ) -> StoredMigration<Identity>? {
        guard let data, let stored = try? decoder(flavor: flavor).decode(StoredMigration<Identity>.self, from: data),
              matches(stored.identity), (try? validateState(stored.receipt.original, isMac: isMac)) != nil else { return nil }
        return stored
    }

    static func commitMigration<Schema: EditRegistrySchema, Identity: Codable>(
        core: EditRegistryStore<Schema>, key: String, identity: Identity, original: PhotoEditState, candidate: PhotoEditState?,
        quality: ProcessingMigrationQuality, maxSourceVersion: Int, isMac: Bool,
        existingMigration: (EditRegistryEnvelope) -> StoredMigration<Identity>?,
        encodeRecord: (PhotoEditState) throws -> Data, encodeMigration: (StoredMigration<Identity>) throws -> Data
    ) throws {
        guard original.settings.processing.version <= maxSourceVersion, quality.isValid else { throw AdjustmentCommitError.expired }
        var envelope = try core.readEnvelope(allowCache: !isMac, holdingWriteLock: true)
        if let previous = existingMigration(envelope), !previous.receipt.shouldAttempt(current: original, sourceVersion: original.settings.processing.version) {
            throw AdjustmentCommitError.expired
        }
        if let candidate {
            if isMac { try validateState(candidate, isMac: true) }
            guard candidate.settings.processing == .v3, quality.passes else { throw AdjustmentCommitError.expired }
            envelope.records[key] = try encodeRecord(candidate)
            if !isMac { envelope.deleted?.remove(key) }
        }
        var receipts = envelope.processingMigrations ?? [:]
        receipts[key] = try encodeMigration(StoredMigration(identity: identity, receipt: .init(status: candidate == nil ? .kept : .migrated, original: original, quality: quality)))
        envelope.processingMigrations = receipts
        try core.writeEnvelope(&envelope)
    }

    static func rollbackMigration<Schema: EditRegistrySchema, Identity: Codable>(
        core: EditRegistryStore<Schema>, key: String, isMac: Bool, isX3f: Bool, envelope: inout EditRegistryEnvelope, stored: StoredMigration<Identity>,
        encodeRecord: (PhotoEditState) throws -> Data, encodeMigration: (StoredMigration<Identity>) throws -> Data
    ) throws {
        var receipt = stored.receipt
        guard receipt.status == .migrated else { throw AdjustmentCommitError.expired }
        let restored = receipt.original.repairingLegacyNormalX3f(isX3f: isX3f).state
        if isMac { try validateState(restored, isMac: true) }
        envelope.records[key] = try encodeRecord(restored)
        if !isMac { envelope.deleted?.remove(key) }
        receipt.status = .rolledBack
        var receipts = envelope.processingMigrations ?? [:]
        receipts[key] = try encodeMigration(StoredMigration(identity: stored.identity, receipt: receipt))
        envelope.processingMigrations = receipts
        try core.writeEnvelope(&envelope)
    }

    static func encodeSnapshotCreateRequest(
        photoKey: String,
        rendition: EditSnapshotRendition,
        name: String,
        schemaVersion: Int,
        payloadData: Data
    ) throws -> String {
        let trimmed = name.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else { throw EditSnapshotError.emptyName }
        guard let payloadObj = (try? JSONSerialization.jsonObject(with: payloadData)) as? [String: Any] else {
            throw EditSnapshotError.invalidPayload("")
        }
        let req: [String: Any] = [
            "photo_key": photoKey,
            "rendition": rendition.rawValue,
            "name": name,
            "schema_version": schemaVersion,
            "payload": payloadObj,
        ]
        let reqData = try JSONSerialization.data(withJSONObject: req, options: [.sortedKeys])
        return String(decoding: reqData, as: UTF8.self)
    }

    static func provenanceDictionary(
        _ provenance: EditProvenance?,
        preserving existing: CoreEditStoreEntry?,
        fallbackTimestampMs: Int64
    ) throws -> [String: Any] {
        let resolved: EditProvenance
        if let provenance {
            resolved = try EditProvenance.validated(
                sourceKind: provenance.sourceKind,
                sourceNote: provenance.sourceNote,
                sourceTimestampMs: provenance.sourceTimestampMs > 0 ? provenance.sourceTimestampMs : fallbackTimestampMs
            )
        } else if let existing {
            resolved = existing.provenance
        } else {
            resolved = EditProvenance(sourceKind: .user, sourceNote: "", sourceTimestampMs: fallbackTimestampMs)
        }
        return [
            "source_kind": resolved.sourceKind.rawValue,
            "source_note": resolved.sourceNote,
            "source_timestamp_ms": resolved.sourceTimestampMs,
        ]
    }

    static func mapSnapshotError(_ error: Error) -> Error {
        if let snapshotError = error as? EditSnapshotError { return snapshotError }
        guard let coreError = error as? CoreBackendError else { return error }
        let msg = coreError.message
        if coreError.status == 1 {
            if msg.localizedCaseInsensitiveContains("already exists") {
                return EditSnapshotError.duplicateName
            }
            if msg.localizedCaseInsensitiveContains("cannot be empty") {
                return EditSnapshotError.emptyName
            }
            return EditSnapshotError.invalidPayload(msg)
        }
        if coreError.status == 3 {
            return EditSnapshotError.quarantined(msg)
        }
        return EditSnapshotError.storeError(msg)
    }
}

private enum IOSEditSchema: EditRegistrySchema {
    typealias IdentityKey = PhotoIdentity; typealias State = PhotoEditState; typealias Record = PhotoEditRecord
    static var requiresExistingDirectoryOnRead: Bool { true }; static var createDirectoryOnLock: Bool { false }
    static var requiresVersionOnDecode: Bool { false }; static var supportsDeletedTombstones: Bool { true }; static var allowUTF8BOM: Bool { true }
    static func futureVersionError() -> Error { EditPersistenceError.corruptStore }
    static func rootCorruptError(underlying: Error) -> Error { EditPersistenceError.corruptStore }
    static func didQuarantine(at url: URL, error: Error) { EditPersistence.onQuarantine?(url, error) }
}

private enum MacEditSchema: EditRegistrySchema {
    typealias IdentityKey = OriginalFileIdentity; typealias State = PhotoEditState; typealias Record = MacPhotoEditRecord
    static var requiresExistingDirectoryOnRead: Bool { false }; static var createDirectoryOnLock: Bool { true }
    static var requiresVersionOnDecode: Bool { true }; static var supportsDeletedTombstones: Bool { false }; static var allowUTF8BOM: Bool { true }
    static func futureVersionError() -> Error { CocoaError(.fileReadCorruptFile) }
    static func rootCorruptError(underlying: Error) -> Error { CocoaError(.fileReadCorruptFile) }
    static func didQuarantine(at url: URL, error: Error) { MacEditPersistence.onQuarantine?(url, error) }
}

public final class EditPersistence: @unchecked Sendable {
    public static var willSaveRecord: ((PhotoIdentity, PhotoEditState?) throws -> Void)?
    public static var onSaveRecord: ((PhotoIdentity, PhotoEditState?) -> Void)?
    private typealias StoredMigration = EditRecordCodec.StoredMigration<PhotoIdentity>

    public static var registryDiskReadCount: Int { EditRegistryStore<IOSEditSchema>.registryDiskReadCount }
    public static func registryDiskReadCount(forDirectory directory: URL) -> Int {
        EditRegistryStore<IOSEditSchema>.registryDiskReadCount(forDirectory: directory)
    }

    public let directory: URL
    private let core: EditRegistryStore<IOSEditSchema>
    private let sqlStore: CoreEditStoreInstance?
    private let customWriteHook: ((Data, URL) throws -> Void)?
    private let writeLock = NSLock()
    private var autoSnapshotSessionBaselines: [String: String] = [:]
    internal static var onQuarantine: ((URL, Error) -> Void)?

    public static var defaultDirectory: URL { EditRecordCodec.defaultDirectory }
    public var lastQuarantinedURL: URL? { core.lastQuarantinedURL }
    public func consumeQuarantinedError() -> Error? { core.consumeQuarantinedError() }
    @discardableResult public static func removeStaleAtomicTempFiles(in directory: URL = defaultDirectory) -> Int {
        EditRegistryStore<IOSEditSchema>.removeStaleAtomicTempFiles(in: directory)
    }

    public init(directory: URL, writeData: ((Data, URL) throws -> Void)? = nil) throws {
        self.directory = directory
        self.customWriteHook = writeData
        let openedSQL = try RawLabCoreBackends.editStore?.open(directory: directory, isMac: false)
        self.sqlStore = openedSQL
        let writer = writeData ?? { try $0.write(to: $1, options: .atomic) }
        self.core = EditRegistryStore<IOSEditSchema>(directory: directory, useOSFileLock: openedSQL == nil, writeData: writer)
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        if openedSQL == nil {
            _ = try core.readEnvelope()
        }
    }

    public static func appStore() throws -> EditPersistence {
        let root = try FileManager.default.url(for: .applicationSupportDirectory, in: .userDomainMask, appropriateFor: nil, create: true)
        return try EditPersistence(directory: root.appendingPathComponent("RawLab/Edits", isDirectory: true))
    }

    public func state(for identity: PhotoIdentity) throws -> PhotoEditState? {
        if sqlStore != nil {
            return try readState(for: identity, isX3f: false).state
        }
        do { return try readState(for: identity, isX3f: false).state }
        catch let error as UnusableEditRecordError { throw error }
        catch { return try record(identity, from: core.lastReadableEnvelope).state }
    }

    public func state(for url: URL) throws -> PhotoEditState? {
        guard let identity = try? PhotoIdentity.fallback(for: url) else { return nil }
        return try state(for: identity)
    }

    public func save(_ identity: PhotoIdentity, state: PhotoEditState) throws {
        try validate(identity)
        if let sqlStore {
            writeLock.lock(); defer { writeLock.unlock() }
            _ = try writeCore(state, identity: identity, clearsProcessingMigration: false, sqlStore: sqlStore)
            return
        }
        try core.withWriteLock { var s = try core.readEnvelope(holdingWriteLock: true); _ = try write(state, identity: identity, store: &s) }
    }

    public func save(_ url: URL, state: PhotoEditState) throws { try save(try PhotoIdentity.fallback(for: url), state: state) }

    public func reset(_ identity: PhotoIdentity) throws {
        try validate(identity)
        if let sqlStore {
            writeLock.lock(); defer { writeLock.unlock() }
            _ = try writeCore(nil, identity: identity, clearsProcessingMigration: true, sqlStore: sqlStore)
            return
        }
        try core.withWriteLock { var s = try core.readEnvelope(holdingWriteLock: true); _ = try write(nil, identity: identity, clearsProcessingMigration: true, store: &s) }
    }

    public func reset(_ url: URL) throws { try reset(try PhotoIdentity.fallback(for: url)) }

    @discardableResult
    public func resetToUnmodified(_ identity: PhotoIdentity) throws -> PhotoEditRecord {
        try validate(identity)
        if let sqlStore {
            writeLock.lock(); defer { writeLock.unlock() }
            let resolved = try resolveCoreEntry(identity, sqlStore: sqlStore)
            let hadFallback = resolved.entry != nil
            let ownEntry = try sqlStore.getEdit(photoKey: identity.editKey, includeTombstone: true)
            let hadOwn = ownEntry != nil && ownEntry?.deletedTombstone == false
            let unverifiedEntry = (identity.editKey != identity.key && ownEntry?.deletedTombstone != true)
                ? try sqlStore.getEdit(photoKey: identity.key, includeTombstone: false) : nil
            let hadUnverified = unverifiedEntry != nil
            let hasMigration = (try storedMigrationCore(identity, sqlStore: sqlStore)) != nil
            if hadOwn || hadFallback || hadUnverified || hasMigration {
                try runCustomWriteHook()
                try sqlStore.deleteEdit(photoKey: identity.editKey, writeTombstone: true, clearMigration: true)
                if identity.editKey != identity.key,
                   let migData = try sqlStore.getMigration(photoKey: identity.key),
                   let stored = Self.tryParseMigration(migData),
                   matchesMigrationIdentity(stored.identity, identity) {
                    try sqlStore.deleteEdit(photoKey: identity.key, writeTombstone: false, clearMigration: true)
                }
            }
            return PhotoEditRecord(identity: identity, state: nil)
        }
        return try core.withWriteLock {
            var store = try core.readEnvelope(holdingWriteLock: true)
            let resolvedKey = recordKey(identity, from: store)
            let hadFallback = store.records[resolvedKey] != nil
            let hadOwn = store.records.removeValue(forKey: identity.editKey) != nil
            let hadUnverified = identity.editKey != identity.key && store.deleted?.contains(identity.editKey) != true && store.records[identity.key] != nil
            let cleared = clearProcessingMigration(for: identity, in: &store)
            if hadOwn || hadFallback || hadUnverified || cleared {
                store.deleted = (store.deleted ?? []).union([identity.editKey])
                try core.writeEnvelope(&store)
            }
            return PhotoEditRecord(identity: identity, state: nil)
        }
    }

    public func readState(for identity: PhotoIdentity, requiringLegacyDecision: Bool = false, isX3f: Bool) throws -> PhotoEditRecord {
        try validate(identity)
        if let sqlStore {
            if requiringLegacyDecision, try unverifiedAssetEditCore(for: identity, sqlStore: sqlStore) != nil {
                throw EditPersistenceError.legacyAssetEditNeedsDecision
            }
            return try coreRecord(identity, sqlStore: sqlStore).repairingLegacyNormalX3f(isX3f: isX3f).record
        }
        let store = try core.readEnvelope()
        if requiringLegacyDecision, try unverifiedAssetEdit(for: identity, from: store) != nil {
            throw EditPersistenceError.legacyAssetEditNeedsDecision
        }
        return try record(identity, from: store).repairingLegacyNormalX3f(isX3f: isX3f).record
    }

    @discardableResult
    public func repairLegacyNormalX3fOnOpen(for identity: PhotoIdentity, isX3f: Bool) throws -> OpenX3fRepairResult<PhotoEditRecord> {
        try validate(identity)
        if let sqlStore {
            let initial = try coreRecord(identity, sqlStore: sqlStore)
            let checked = initial.repairingLegacyNormalX3f(isX3f: isX3f)
            guard checked.changed else { return OpenX3fRepairResult(record: initial, repaired: false) }
            do {
                let outcome: (record: PhotoEditRecord, repaired: Bool) = try {
                    writeLock.lock(); defer { writeLock.unlock() }
                    let rawCurrent = try coreRecord(identity, sqlStore: sqlStore)
                    let repaired = rawCurrent.repairingLegacyNormalX3f(isX3f: true)
                    guard repaired.changed, let repairedState = repaired.record.state else { return (repaired.record, false) }
                    return (try writeCore(repairedState, identity: identity, clearsProcessingMigration: false, sqlStore: sqlStore), true)
                }()
                return OpenX3fRepairResult(record: outcome.record, repaired: outcome.repaired)
            } catch let error as UnusableEditRecordError {
                throw error
            } catch {
                return OpenX3fRepairResult(record: checked.record, repaired: true, writeError: error)
            }
        }
        let initial = try record(identity, from: core.readEnvelope())
        let checked = initial.repairingLegacyNormalX3f(isX3f: isX3f)
        guard checked.changed else { return OpenX3fRepairResult(record: initial, repaired: false) }
        do {
            let outcome = try core.withWriteLock { () -> (record: PhotoEditRecord, repaired: Bool) in
                var store = try core.readEnvelope(holdingWriteLock: true)
                let rawCurrent = try record(identity, from: store)
                let repaired = rawCurrent.repairingLegacyNormalX3f(isX3f: true)
                guard repaired.changed, let repairedState = repaired.record.state else { return (repaired.record, false) }
                return (try write(repairedState, identity: identity, store: &store), true)
            }
            return OpenX3fRepairResult(record: outcome.record, repaired: outcome.repaired)
        } catch let error as UnusableEditRecordError {
            throw error
        } catch {
            return OpenX3fRepairResult(record: checked.record, repaired: true, writeError: error)
        }
    }

    public func readStates(for identities: [PhotoIdentity], requiringLegacyDecision: Bool = false) throws -> [PhotoIdentity: Result<PhotoEditRecord, Error>] {
        if let sqlStore {
            var results = [PhotoIdentity: Result<PhotoEditRecord, Error>](minimumCapacity: identities.count)
            for identity in identities where results[identity] == nil {
                do {
                    try validate(identity)
                    if requiringLegacyDecision, try unverifiedAssetEditCore(for: identity, sqlStore: sqlStore) != nil {
                        results[identity] = .failure(EditPersistenceError.legacyAssetEditNeedsDecision)
                    } else {
                        results[identity] = .success(try coreRecord(identity, sqlStore: sqlStore))
                    }
                } catch { results[identity] = .failure(error) }
            }
            return results
        }
        let store = try core.readEnvelope()
        var results = [PhotoIdentity: Result<PhotoEditRecord, Error>](minimumCapacity: identities.count)
        for identity in identities where results[identity] == nil {
            do {
                try validate(identity)
                if requiringLegacyDecision, try unverifiedAssetEdit(for: identity, from: store) != nil {
                    results[identity] = .failure(EditPersistenceError.legacyAssetEditNeedsDecision)
                } else {
                    results[identity] = .success(try record(identity, from: store))
                }
            } catch { results[identity] = .failure(error) }
        }
        return results
    }

    public func unverifiedAssetEdit(for identity: PhotoIdentity) throws -> PhotoEditState? {
        if let sqlStore { return try unverifiedAssetEditCore(for: identity, sqlStore: sqlStore) }
        return try unverifiedAssetEdit(for: identity, from: core.readEnvelope())
    }

    public func resolveUnverifiedAssetEdit(for identity: PhotoIdentity, expected: PhotoEditState, restore: Bool) throws {
        if let sqlStore {
            writeLock.lock(); defer { writeLock.unlock() }
            guard try unverifiedAssetEditCore(for: identity, sqlStore: sqlStore) == expected else { throw AdjustmentCommitError.expired }
            if restore {
                _ = try writeCore(expected, identity: identity, clearsProcessingMigration: false, sqlStore: sqlStore)
            } else {
                try runCustomWriteHook()
                try sqlStore.deleteEdit(photoKey: identity.editKey, writeTombstone: true, clearMigration: false)
            }
            return
        }
        try core.withWriteLock {
            var store = try core.readEnvelope(holdingWriteLock: true)
            guard try unverifiedAssetEdit(for: identity, from: store) == expected else { throw AdjustmentCommitError.expired }
            if restore { _ = try write(expected, identity: identity, store: &store) }
            else { store.deleted = (store.deleted ?? []).union([identity.editKey]); try core.writeEnvelope(&store) }
        }
    }

    private func unverifiedAssetEdit(for identity: PhotoIdentity, from store: EditRegistryEnvelope) throws -> PhotoEditState? {
        guard identity.editKey != identity.key else { return nil }
        let existing = recordKey(identity, from: store)
        guard store.records[existing] == nil, store.deleted?.contains(existing) != true else { return nil }
        return try store.records[identity.key].map(Self.parseState)
    }

    public func processingMigration(for identity: PhotoIdentity) throws -> ProcessingMigrationReceipt<PhotoEditState>? {
        try validate(identity)
        if let sqlStore { return try storedMigrationCore(identity, sqlStore: sqlStore)?.receipt }
        return storedMigration(identity, from: try core.readEnvelope())?.receipt
    }

    public func commitProcessingMigration(expected: PhotoEditRecord, candidate: PhotoEditState?, quality: ProcessingMigrationQuality) throws -> PhotoEditRecord {
        try validate(expected.identity)
        if let sqlStore {
            writeLock.lock(); defer { writeLock.unlock() }
            guard try coreRecord(expected.identity, sqlStore: sqlStore) == expected, let original = expected.state else {
                throw AdjustmentCommitError.expired
            }
            guard original.settings.processing.version <= 2, quality.isValid else { throw AdjustmentCommitError.expired }
            if let existing = try storedMigrationCore(expected.identity, sqlStore: sqlStore),
               !existing.receipt.shouldAttempt(current: original, sourceVersion: original.settings.processing.version) {
                throw AdjustmentCommitError.expired
            }
            if let candidate {
                guard candidate.settings.processing == .v3, quality.passes else { throw AdjustmentCommitError.expired }
            }
            let receipt = ProcessingMigrationReceipt(status: candidate == nil ? .kept : .migrated, original: original, quality: quality)
            let stored = StoredMigration(identity: expected.identity, receipt: receipt)
            let migData = try EditRecordCodec.encoder(legacyV1: false).encode(stored)
            try runCustomWriteHook()
            if let candidate {
                try upsertCoreState(candidate, identity: expected.identity, sqlStore: sqlStore)
            }
            try sqlStore.upsertMigration(photoKey: expected.identity.editKey, migrationJSON: String(decoding: migData, as: UTF8.self))
            return try coreRecord(expected.identity, sqlStore: sqlStore)
        }
        return try core.withWriteLock {
            let store = try core.readEnvelope(holdingWriteLock: true)
            guard try record(expected.identity, from: store) == expected, let original = expected.state else { throw AdjustmentCommitError.expired }
            try EditRecordCodec.commitMigration(
                core: core, key: expected.identity.editKey, identity: expected.identity, original: original, candidate: candidate,
                quality: quality, maxSourceVersion: 2, isMac: false,
                existingMigration: { storedMigration(expected.identity, from: $0) },
                encodeRecord: Self.encodeState, encodeMigration: { try EditRecordCodec.encoder(legacyV1: false).encode($0) }
            )
            return try record(expected.identity, from: core.readEnvelope(holdingWriteLock: true))
        }
    }

    public func rollbackProcessingMigration(expected: PhotoEditRecord, isX3f: Bool) throws -> PhotoEditRecord {
        try validate(expected.identity)
        if let sqlStore {
            writeLock.lock(); defer { writeLock.unlock() }
            guard try coreRecord(expected.identity, sqlStore: sqlStore).repairingLegacyNormalX3f(isX3f: isX3f).record == expected,
                  let stored = try storedMigrationCore(expected.identity, sqlStore: sqlStore) else {
                throw AdjustmentCommitError.expired
            }
            var receipt = stored.receipt
            guard receipt.status == .migrated else { throw AdjustmentCommitError.expired }
            let restored = receipt.original.repairingLegacyNormalX3f(isX3f: isX3f).state
            try EditRecordCodec.validateState(restored, isMac: false)
            receipt.status = .rolledBack
            let updatedMig = StoredMigration(identity: expected.identity, receipt: receipt)
            let migData = try EditRecordCodec.encoder(legacyV1: false).encode(updatedMig)
            try runCustomWriteHook()
            try upsertCoreState(restored, identity: expected.identity, sqlStore: sqlStore)
            try sqlStore.upsertMigration(photoKey: expected.identity.editKey, migrationJSON: String(decoding: migData, as: UTF8.self))
            return try coreRecord(expected.identity, sqlStore: sqlStore)
        }
        return try core.withWriteLock {
            var store = try core.readEnvelope(holdingWriteLock: true)
            guard try record(expected.identity, from: store).repairingLegacyNormalX3f(isX3f: isX3f).record == expected,
                  let stored = storedMigration(expected.identity, from: store) else { throw AdjustmentCommitError.expired }
            try EditRecordCodec.rollbackMigration(
                core: core, key: expected.identity.editKey, isMac: false, isX3f: isX3f, envelope: &store,
                stored: StoredMigration(identity: expected.identity, receipt: stored.receipt),
                encodeRecord: Self.encodeState, encodeMigration: { try EditRecordCodec.encoder(legacyV1: false).encode($0) }
            )
            return try record(expected.identity, from: store)
        }
    }

    public func resolvingLegacyContent(for identity: PhotoIdentity, load: () async -> String?) async -> PhotoIdentity {
        guard identity.resourceIdentifier != nil, identity.legacyContentIdentifier == nil else { return identity }
        if let sqlStore {
            guard let resolved = try? resolveCoreEntry(identity, sqlStore: sqlStore),
                  resolved.entry == nil, !resolved.isDeleted,
                  let list = try? sqlStore.listEdits(),
                  list.keys.contains(where: { $0.hasPrefix("content:") }),
                  let legacy = await load() else { return identity }
            return PhotoIdentity(resourceIdentifier: identity.resourceIdentifier, contentIdentifier: identity.contentIdentifier, legacyContentIdentifier: legacy)
        }
        guard let store = try? core.readEnvelope() else { return identity }
        let key = recordKey(identity, from: store)
        guard store.records[key] == nil, store.deleted?.contains(key) != true,
              store.records.keys.contains(where: { $0.hasPrefix("content:") }),
              let legacy = await load() else { return identity }
        return PhotoIdentity(resourceIdentifier: identity.resourceIdentifier, contentIdentifier: identity.contentIdentifier, legacyContentIdentifier: legacy)
    }

    @discardableResult
    public func saveState(
        identity: PhotoIdentity,
        state: PhotoEditState?,
        clearsProcessingMigration: Bool = false,
        provenance: EditProvenance? = nil,
        autoSnapshot: PreAgentAutoSnapshotOptions? = nil
    ) throws -> PhotoEditRecord {
        try validate(identity)
        if let sqlStore {
            writeLock.lock(); defer { writeLock.unlock() }
            return try writeCore(
                state,
                identity: identity,
                clearsProcessingMigration: clearsProcessingMigration,
                sqlStore: sqlStore,
                provenance: provenance,
                autoSnapshot: autoSnapshot
            )
        }
        return try core.withWriteLock {
            var store = try core.readEnvelope(holdingWriteLock: true)
            return try write(state, identity: identity, clearsProcessingMigration: clearsProcessingMigration, store: &store)
        }
    }

    public func provenance(for identity: PhotoIdentity) throws -> EditProvenance? {
        try validate(identity)
        guard let sqlStore else { return nil }
        return try resolveCoreEntry(identity, sqlStore: sqlStore).entry?.provenance
    }

    @discardableResult
    public func ensurePreAgentBaselineSnapshot(
        for identity: PhotoIdentity,
        options: PreAgentAutoSnapshotOptions
    ) throws -> EditSnapshotEntry {
        try validate(identity)
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        writeLock.lock(); defer { writeLock.unlock() }
        let resolved = try resolveCoreEntry(identity, sqlStore: sqlStore)
        let preState = try coreRecord(identity, sqlStore: sqlStore).state
        return try createOrReusePreAgentSnapshotLocked(
            photoKey: resolved.resolvedKey,
            preEditState: preState,
            options: options,
            sqlStore: sqlStore
        )
    }

    public func saveTransferredState(_ state: PhotoEditState, expected: PhotoEditRecord, isX3f: Bool) throws -> PhotoEditRecord {
        let identity = expected.identity; try validate(identity)
        if let sqlStore {
            writeLock.lock(); defer { writeLock.unlock() }
            guard try unverifiedAssetEditCore(for: identity, sqlStore: sqlStore) == nil else {
                throw EditPersistenceError.legacyAssetEditNeedsDecision
            }
            guard try coreRecord(identity, sqlStore: sqlStore).repairingLegacyNormalX3f(isX3f: isX3f).record.hasSameAdjustments(as: expected) else {
                throw AdjustmentCommitError.expired
            }
            return try writeCore(state, identity: identity, clearsProcessingMigration: false, sqlStore: sqlStore)
        }
        return try core.withWriteLock {
            var store = try core.readEnvelope(holdingWriteLock: true)
            guard try unverifiedAssetEdit(for: identity, from: store) == nil else { throw EditPersistenceError.legacyAssetEditNeedsDecision }
            guard try record(identity, from: store).repairingLegacyNormalX3f(isX3f: isX3f).record.hasSameAdjustments(as: expected) else {
                throw AdjustmentCommitError.expired
            }
            return try write(state, identity: identity, store: &store)
        }
    }

    private func validate(_ identity: PhotoIdentity) throws {
        guard identity.resourceIdentifier != nil || identity.contentIdentifier != nil else { throw EditPersistenceError.invalidIdentity }
    }

    private func record(_ identity: PhotoIdentity, from store: EditRegistryEnvelope) throws -> PhotoEditRecord {
        .init(identity: identity, state: try store.records[recordKey(identity, from: store)].map(Self.parseState))
    }

    private func recordKey(_ identity: PhotoIdentity, from store: EditRegistryEnvelope) -> String {
        var key = identity.editKey
        if identity.resourceIdentifier != nil {
            if store.records[key] == nil, store.deleted?.contains(key) != true, store.deleted?.contains(identity.key) == true { return identity.key }
            for content in [identity.contentIdentifier, identity.legacyContentIdentifier].compactMap({ $0 }) {
                guard store.records[key] == nil, store.deleted?.contains(key) != true else { break }
                key = PhotoIdentity(contentIdentifier: content).key
            }
        }
        return key
    }

    private func storedMigration(_ identity: PhotoIdentity, from store: EditRegistryEnvelope) -> StoredMigration? {
        let receipts = store.processingMigrations ?? [:]
        if let primary = Self.tryParseMigration(receipts[identity.editKey]) ?? Self.tryParseMigration(receipts[identity.key]),
           matchesMigrationIdentity(primary.identity, identity) { return primary }
        let key = recordKey(identity, from: store)
        guard let stored = Self.tryParseMigration(receipts[key]), stored.identity.resourceIdentifier == nil, stored.identity.key == key else { return nil }
        return stored
    }

    private static func parseState(_ data: Data) throws -> PhotoEditState {
        do {
            let state = try EditRecordCodec.decoder(flavor: .ios).decode(PhotoEditState.self, from: data)
            try EditRecordCodec.validateState(state, isMac: false, rawData: data); return state
        } catch let error as UnusableEditRecordError { throw error }
        catch { throw UnusableEditRecordError(underlying: error) }
    }

    private static func tryParseMigration(_ data: Data?) -> StoredMigration? {
        EditRecordCodec.parseMigration(data, flavor: .ios, isMac: false)
    }

    private static func encodeState(_ state: PhotoEditState) throws -> Data {
        let encoded = try EditRecordCodec.encoder(legacyV1: false).encode(state)
        try EditRecordCodec.validateState(state, isMac: false); return encoded
    }

    private func matchesMigrationIdentity(_ stored: PhotoIdentity, _ identity: PhotoIdentity) -> Bool {
        stored.resourceIdentifier == identity.resourceIdentifier && stored.contentIdentifier == identity.contentIdentifier
    }

    private func hasClearableProcessingMigration(_ identity: PhotoIdentity, in store: EditRegistryEnvelope) -> Bool {
        let receipts = store.processingMigrations ?? [:]
        if receipts[identity.editKey] != nil { return true }
        return identity.editKey != identity.key &&
            Self.tryParseMigration(receipts[identity.key]).map { matchesMigrationIdentity($0.identity, identity) } == true
    }

    @discardableResult
    private func clearProcessingMigration(for identity: PhotoIdentity, in store: inout EditRegistryEnvelope) -> Bool {
        guard var receipts = store.processingMigrations else { return false }
        var removed = receipts.removeValue(forKey: identity.editKey) != nil
        if identity.editKey != identity.key, let stored = Self.tryParseMigration(receipts[identity.key]),
           matchesMigrationIdentity(stored.identity, identity) {
            removed = receipts.removeValue(forKey: identity.key) != nil || removed
        }
        store.processingMigrations = receipts.isEmpty ? nil : receipts; return removed
    }

    private func write(_ state: PhotoEditState?, identity: PhotoIdentity, clearsProcessingMigration: Bool = false,
                       store: inout EditRegistryEnvelope) throws -> PhotoEditRecord {
        let current = try record(identity, from: store)
        let clearsMigration = clearsProcessingMigration && hasClearableProcessingMigration(identity, in: store)
        if !clearsMigration {
            if let previous = current.state, let state, previous.hasSameAdjustments(as: state) { return current }
            if current.state == nil && state == nil { return current }
        }
        try Self.willSaveRecord?(identity, state)
        let encodedState = try state.map(Self.encodeState)
        store.version = 1
        if clearsProcessingMigration { clearProcessingMigration(for: identity, in: &store) }
        else if state != nil, store.processingMigrations?[identity.editKey] == nil, let previous = storedMigration(identity, from: store) {
            var receipts = store.processingMigrations ?? [:]
            receipts[identity.editKey] = try EditRecordCodec.encoder(legacyV1: false).encode(StoredMigration(identity: identity, receipt: previous.receipt))
            store.processingMigrations = receipts
        }
        if let encodedState {
            store.records[identity.editKey] = EditRecordCodec.mergingUnknownFields(
                from: store.records[identity.editKey],
                into: encodedState,
                hasIdentityWrapper: false
            )
            Self.onSaveRecord?(identity, state); store.deleted?.remove(identity.editKey)
        } else {
            store.records.removeValue(forKey: identity.editKey); store.deleted = (store.deleted ?? []).union([identity.editKey])
        }
        try core.writeEnvelope(&store)
        return try record(identity, from: store)
    }

    // MARK: - iOS Core SQLite Helpers

    private func runCustomWriteHook() throws {
        guard let customWriteHook else { return }
        let probeURL = directory.appendingPathComponent(".sqlite-write-hook.tmp")
        defer { try? FileManager.default.removeItem(at: probeURL) }
        try customWriteHook(Data(), probeURL)
    }

    private func resolveCoreEntry(_ identity: PhotoIdentity, sqlStore: CoreEditStoreInstance) throws -> (resolvedKey: String, entry: CoreEditStoreEntry?, isDeleted: Bool) {
        if let direct = try sqlStore.getEdit(photoKey: identity.editKey, includeTombstone: true) {
            return direct.deletedTombstone
                ? (identity.editKey, nil, true)
                : (identity.editKey, direct, false)
        }
        if identity.resourceIdentifier != nil {
            if let keyTomb = try sqlStore.getEdit(photoKey: identity.key, includeTombstone: true), keyTomb.deletedTombstone {
                return (identity.key, nil, true)
            }
            for content in [identity.contentIdentifier, identity.legacyContentIdentifier].compactMap({ $0 }) {
                let ck = PhotoIdentity(contentIdentifier: content).key
                if let contentEntry = try sqlStore.getEdit(photoKey: ck, includeTombstone: true) {
                    return contentEntry.deletedTombstone ? (ck, nil, true) : (ck, contentEntry, false)
                }
            }
        }
        return (identity.editKey, nil, false)
    }

    private func decodeCoreState(_ entry: CoreEditStoreEntry?) throws -> PhotoEditState? {
        guard let entry else { return nil }
        if entry.isUnusable {
            return try Self.parseState(Data(entry.rawUnusableBlob.utf8))
        }
        return try Self.parseState(entry.stateJSON)
    }

    private func coreRecord(_ identity: PhotoIdentity, sqlStore: CoreEditStoreInstance) throws -> PhotoEditRecord {
        let resolved = try resolveCoreEntry(identity, sqlStore: sqlStore)
        return PhotoEditRecord(identity: identity, state: try decodeCoreState(resolved.entry))
    }

    private func unverifiedAssetEditCore(for identity: PhotoIdentity, sqlStore: CoreEditStoreInstance) throws -> PhotoEditState? {
        guard identity.editKey != identity.key else { return nil }
        let resolved = try resolveCoreEntry(identity, sqlStore: sqlStore)
        guard resolved.entry == nil, !resolved.isDeleted else { return nil }
        guard let unverified = try sqlStore.getEdit(photoKey: identity.key, includeTombstone: true),
              !unverified.deletedTombstone else { return nil }
        return try decodeCoreState(unverified)
    }

    private func storedMigrationCore(_ identity: PhotoIdentity, sqlStore: CoreEditStoreInstance) throws -> StoredMigration? {
        if let data = try sqlStore.getMigration(photoKey: identity.editKey),
           let primary = Self.tryParseMigration(data),
           matchesMigrationIdentity(primary.identity, identity) {
            return primary
        }
        if let data = try sqlStore.getMigration(photoKey: identity.key),
           let primary = Self.tryParseMigration(data),
           matchesMigrationIdentity(primary.identity, identity) {
            return primary
        }
        let resolved = try resolveCoreEntry(identity, sqlStore: sqlStore)
        if resolved.resolvedKey != identity.editKey, resolved.resolvedKey != identity.key,
           let data = try sqlStore.getMigration(photoKey: resolved.resolvedKey),
           let stored = Self.tryParseMigration(data),
           stored.identity.resourceIdentifier == nil, stored.identity.key == resolved.resolvedKey {
            return stored
        }
        return nil
    }

    private func upsertCoreState(
        _ state: PhotoEditState,
        identity: PhotoIdentity,
        sqlStore: CoreEditStoreInstance,
        provenance: EditProvenance? = nil
    ) throws {
        let encodedState = try Self.encodeState(state)
        let stateObj = try JSONSerialization.jsonObject(with: encodedState)
        var payload: [String: Any] = ["state": stateObj]
        let existing = try sqlStore.getEdit(photoKey: identity.editKey, includeTombstone: false)
        if let existing,
           let unk = try? JSONSerialization.jsonObject(with: existing.unknownSlicesJSON) as? [String: Any],
           !unk.isEmpty {
            payload["unknown_slices"] = unk
        }
        let fallbackTs = Int64(state.updatedAt.timeIntervalSince1970 * 1000.0)
        for (k, v) in try EditRecordCodec.provenanceDictionary(provenance, preserving: existing, fallbackTimestampMs: max(0, fallbackTs)) {
            payload[k] = v
        }
        let jsonData = try JSONSerialization.data(withJSONObject: payload, options: [.sortedKeys])
        try sqlStore.upsertEdit(photoKey: identity.editKey, recordJSON: String(decoding: jsonData, as: UTF8.self))
    }

    private func createOrReusePreAgentSnapshotLocked(
        photoKey: String,
        preEditState: PhotoEditState?,
        options: PreAgentAutoSnapshotOptions,
        sqlStore: CoreEditStoreInstance
    ) throws -> EditSnapshotEntry {
        let rendition = options.rendition ?? ((preEditState?.settings.hdr?.mode == .hdr) ? .hdr : .sdr)
        if let sessionID = options.sessionID {
            let trimmed = sessionID.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !trimmed.isEmpty else {
                throw EditSnapshotError.storeError("snapshot_session_id must not be empty")
            }
            let sessionKey = "\(trimmed)|\(rendition.rawValue)|\(photoKey)"
            if let existingID = autoSnapshotSessionBaselines[sessionKey],
               let existingRec = try? sqlStore.getSnapshot(snapshotID: existingID),
               let entry = EditSnapshotEntry(coreRecord: existingRec) {
                return entry
            }
            let created = try createAutoSnapshotRecordLocked(
                photoKey: photoKey,
                rendition: rendition,
                preEditState: preEditState,
                requestedName: options.snapshotName,
                sqlStore: sqlStore
            )
            autoSnapshotSessionBaselines[sessionKey] = created.snapshotID
            return created
        }
        return try createAutoSnapshotRecordLocked(
            photoKey: photoKey,
            rendition: rendition,
            preEditState: preEditState,
            requestedName: options.snapshotName,
            sqlStore: sqlStore
        )
    }

    private func createAutoSnapshotRecordLocked(
        photoKey: String,
        rendition: EditSnapshotRendition,
        preEditState: PhotoEditState?,
        requestedName: String?,
        sqlStore: CoreEditStoreInstance
    ) throws -> EditSnapshotEntry {
        let baselineState = preEditState ?? PhotoEditState(settings: Adjustments(), filmID: "")
        let payloadData = try EditSnapshotEntry.encodeCanonicalPayload(baselineState, rendition: rendition)
        let chosenName: String
        if let requestedName {
            chosenName = requestedName
        } else {
            let existingNames = Set((try sqlStore.listSnapshots(photoKey: photoKey, rendition: rendition.rawValue)).snapshots.map(\.name))
            var candidate = "Before agent edit"
            var suffix = 2
            while existingNames.contains(candidate) {
                candidate = "Before agent edit (\(suffix))"
                suffix += 1
            }
            chosenName = candidate
        }
        let requestJSON = try EditRecordCodec.encodeSnapshotCreateRequest(
            photoKey: photoKey,
            rendition: rendition,
            name: chosenName,
            schemaVersion: 25,
            payloadData: payloadData
        )
        do {
            let created = try sqlStore.createSnapshot(requestJSON: requestJSON)
            guard let entry = EditSnapshotEntry(coreRecord: created) else {
                throw EditSnapshotError.invalidPayload("")
            }
            return entry
        } catch {
            throw EditRecordCodec.mapSnapshotError(error)
        }
    }

    private func writeCore(
        _ state: PhotoEditState?,
        identity: PhotoIdentity,
        clearsProcessingMigration: Bool,
        sqlStore: CoreEditStoreInstance,
        provenance: EditProvenance? = nil,
        autoSnapshot: PreAgentAutoSnapshotOptions? = nil
    ) throws -> PhotoEditRecord {
        let current = try coreRecord(identity, sqlStore: sqlStore)
        let existingMig = try storedMigrationCore(identity, sqlStore: sqlStore)
        let clearsMigration = clearsProcessingMigration && existingMig != nil
        if !clearsMigration && provenance == nil {
            if let previous = current.state, let state, previous.hasSameAdjustments(as: state) { return current }
            if current.state == nil && state == nil { return current }
        }
        try Self.willSaveRecord?(identity, state)
        if let state {
            _ = try Self.encodeState(state)
        }
        try runCustomWriteHook()
        if let autoSnapshot {
            let resolvedKey = (try? resolveCoreEntry(identity, sqlStore: sqlStore).resolvedKey) ?? identity.editKey
            _ = try createOrReusePreAgentSnapshotLocked(
                photoKey: resolvedKey,
                preEditState: current.state,
                options: autoSnapshot,
                sqlStore: sqlStore
            )
        }
        if state != nil, !clearsProcessingMigration,
           (try sqlStore.getMigration(photoKey: identity.editKey)) == nil,
           let previous = existingMig {
            let copied = StoredMigration(identity: identity, receipt: previous.receipt)
            let migData = try EditRecordCodec.encoder(legacyV1: false).encode(copied)
            try sqlStore.upsertMigration(photoKey: identity.editKey, migrationJSON: String(decoding: migData, as: UTF8.self))
        }
        if let state {
            try upsertCoreState(state, identity: identity, sqlStore: sqlStore, provenance: provenance)
            Self.onSaveRecord?(identity, state)
        } else {
            try sqlStore.deleteEdit(photoKey: identity.editKey, writeTombstone: true, clearMigration: clearsProcessingMigration)
        }
        return try coreRecord(identity, sqlStore: sqlStore)
    }

    // MARK: - iOS Edit Snapshots

    public func listSnapshots(for photoKey: String, rendition: EditSnapshotRendition) throws -> EditSnapshotListResult {
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        do {
            return EditSnapshotListResult(coreList: try sqlStore.listSnapshots(photoKey: photoKey, rendition: rendition.rawValue))
        } catch {
            throw EditRecordCodec.mapSnapshotError(error)
        }
    }

    public func listSnapshots(for identity: PhotoIdentity, rendition: EditSnapshotRendition) throws -> EditSnapshotListResult {
        try validate(identity)
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        let resolvedKey = (try? resolveCoreEntry(identity, sqlStore: sqlStore).resolvedKey) ?? identity.editKey
        let primary = try listSnapshots(for: resolvedKey, rendition: rendition)
        if !primary.snapshots.isEmpty || !primary.quarantined.isEmpty || identity.resourceIdentifier == nil {
            return primary
        }
        var fallbackKeys = [identity.key]
        for content in [identity.contentIdentifier, identity.legacyContentIdentifier].compactMap({ $0 }) {
            fallbackKeys.append(PhotoIdentity(contentIdentifier: content).key)
        }
        for key in fallbackKeys where key != resolvedKey {
            let candidate = try listSnapshots(for: key, rendition: rendition)
            if !candidate.snapshots.isEmpty || !candidate.quarantined.isEmpty {
                return candidate
            }
        }
        return primary
    }

    @discardableResult
    public func createSnapshot(
        for photoKey: String,
        rendition: EditSnapshotRendition,
        name: String,
        schemaVersion: Int = 23,
        payloadData: Data
    ) throws -> EditSnapshotEntry {
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        let requestJSON = try EditRecordCodec.encodeSnapshotCreateRequest(
            photoKey: photoKey,
            rendition: rendition,
            name: name,
            schemaVersion: schemaVersion,
            payloadData: payloadData
        )
        writeLock.lock(); defer { writeLock.unlock() }
        do {
            try runCustomWriteHook()
            let created = try sqlStore.createSnapshot(requestJSON: requestJSON)
            guard let entry = EditSnapshotEntry(coreRecord: created) else {
                throw EditSnapshotError.invalidPayload("")
            }
            return entry
        } catch {
            throw EditRecordCodec.mapSnapshotError(error)
        }
    }

    @discardableResult
    public func createSnapshot(
        for identity: PhotoIdentity,
        rendition: EditSnapshotRendition,
        name: String,
        schemaVersion: Int = 23,
        payloadData: Data
    ) throws -> EditSnapshotEntry {
        try validate(identity)
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        writeLock.lock(); defer { writeLock.unlock() }
        let resolvedKey = try resolveCoreEntry(identity, sqlStore: sqlStore).resolvedKey
        let requestJSON = try EditRecordCodec.encodeSnapshotCreateRequest(
            photoKey: resolvedKey,
            rendition: rendition,
            name: name,
            schemaVersion: schemaVersion,
            payloadData: payloadData
        )
        do {
            try runCustomWriteHook()
            let created = try sqlStore.createSnapshot(requestJSON: requestJSON)
            guard let entry = EditSnapshotEntry(coreRecord: created) else {
                throw EditSnapshotError.invalidPayload("")
            }
            return entry
        } catch {
            throw EditRecordCodec.mapSnapshotError(error)
        }
    }

    public func getSnapshot(id: String) throws -> EditSnapshotEntry? {
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        do {
            guard let record = try sqlStore.getSnapshot(snapshotID: id) else { return nil }
            guard let entry = EditSnapshotEntry(coreRecord: record) else {
                throw EditSnapshotError.invalidPayload("")
            }
            return entry
        } catch {
            throw EditRecordCodec.mapSnapshotError(error)
        }
    }

    @discardableResult
    public func renameSnapshot(id: String, newName: String) throws -> EditSnapshotEntry {
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        guard !newName.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else {
            throw EditSnapshotError.emptyName
        }
        writeLock.lock(); defer { writeLock.unlock() }
        do {
            try runCustomWriteHook()
            let updated = try sqlStore.renameSnapshot(snapshotID: id, newName: newName)
            guard let entry = EditSnapshotEntry(coreRecord: updated) else {
                throw EditSnapshotError.invalidPayload("")
            }
            return entry
        } catch {
            throw EditRecordCodec.mapSnapshotError(error)
        }
    }

    @discardableResult
    public func deleteSnapshot(id: String) throws -> Bool {
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        writeLock.lock(); defer { writeLock.unlock() }
        do {
            try runCustomWriteHook()
            return try sqlStore.deleteSnapshot(snapshotID: id)
        } catch {
            throw EditRecordCodec.mapSnapshotError(error)
        }
    }
}

public final class MacEditPersistence: @unchecked Sendable {
    public static let didChangeRecordsNotification = Notification.Name("RawLab.EditPersistence.didChangeRecords")
    public static let didInvalidateEditedNotification = Notification.Name("RawLab.EditPersistence.didInvalidateEdited")
    public static let directoryPathUserInfoKey = "directoryPath", changedRecordsUserInfoKey = "changedRecords"
    public static let invalidatedPathsUserInfoKey = "invalidatedPaths", editedRevisionsUserInfoKey = "editedRevisions", fileIdentitiesUserInfoKey = "fileIdentities"
    private struct Record: Codable { let identity: OriginalFileIdentity; let state: PhotoEditState }
    private typealias StoredMigration = EditRecordCodec.StoredMigration<OriginalFileIdentity>
    public static var defaultDirectory: URL { EditRecordCodec.defaultDirectory }
    public static let registryCacheCapacity = EditStoreRegistryCache<EditRegistryEnvelope>.maximumEntriesDefault
    public struct FilmReferenceScanResult: Equatable, Sendable {
        public let matchedPaths: Set<String>, corruptPaths: Set<String>; public let registryUnreadable: Bool; public let diagnostics: [String]
        public init(matchedPaths: Set<String>, corruptPaths: Set<String>, registryUnreadable: Bool, diagnostics: [String]) {
            self.matchedPaths = matchedPaths; self.corruptPaths = corruptPaths; self.registryUnreadable = registryUnreadable; self.diagnostics = diagnostics
        }
        public var pathsToInvalidate: Set<String> { matchedPaths.union(corruptPaths) }
    }
    private struct PreparedRecordsChange { let changes: [String: MacPhotoEditRecord]; let editedRevisions: [String: String]; let fileIdentities: [String: (UInt64, Date, UInt64)] }
    private let directory: URL; private let core: EditRegistryStore<MacEditSchema>; private let diagnostics: ErrorDiagnostics?; private let onDiagnostic: ((String) -> Void)?
    private let sqlStore: CoreEditStoreInstance?
    private let customWriteHook: ((Data, URL) throws -> Void)?
    private let writeFingerprintLock = NSLock()
    private var _lastCoreWriteNotifySequence: UInt64?
    private var _lastCoreWriteFingerprint: FileStatFingerprint?
    private var autoSnapshotSessionBaselines: [String: String] = [:]
    internal static var onQuarantine: ((URL, Error) -> Void)?
    private static let logger = Logger(subsystem: "com.rawlab.mac", category: "MacEditPersistence")
    public var lastWriteFingerprint: FileStatFingerprint? {
        if sqlStore != nil {
            writeFingerprintLock.lock()
            let fp = _lastCoreWriteFingerprint
            writeFingerprintLock.unlock()
            return fp
        }
        return core.lastWriteFingerprint
    }
    public func isSelfWrite(changedPath: String) -> Bool {
        let notifyURL = directory.appendingPathComponent(".edits.notify")
        let notifyPath = ExternalStoreFileWatcher.canonicalTargetPath(for: notifyURL)
        if changedPath == notifyPath, let sqlStore {
            writeFingerprintLock.lock()
            let recordedSeq = _lastCoreWriteNotifySequence
            writeFingerprintLock.unlock()
            if let recordedSeq, let currentSeq = try? sqlStore.notifySequence(), currentSeq == recordedSeq {
                return true
            }
            return false
        }
        let currentFP = FileStatFingerprint(resolvedPath: changedPath)
        if let lastWrite = lastWriteFingerprint, let currentFP, lastWrite == currentFP {
            return true
        }
        return false
    }
    public var lastQuarantinedURL: URL? { core.lastQuarantinedURL }
    public func consumeQuarantinedError() -> Error? { core.consumeQuarantinedError() }
    public static var registryDiskReadCount: Int { EditRegistryStore<MacEditSchema>.registryDiskReadCount }
    public static func registryDiskReadCount(forDirectory directory: URL) -> Int { EditRegistryStore<MacEditSchema>.registryDiskReadCount(forDirectory: directory) }

    public init(directory: URL = MacEditPersistence.defaultDirectory,
                writeData: ((Data, URL) throws -> Void)? = nil,
                diagnostics: ErrorDiagnostics? = nil, onDiagnostic: ((String) -> Void)? = nil) throws {
        self.directory = directory
        self.customWriteHook = writeData
        let openedSQL = try RawLabCoreBackends.editStore?.open(directory: directory, isMac: true)
        self.sqlStore = openedSQL
        let writer = writeData ?? { try $0.write(to: $1, options: .atomic) }
        self.core = EditRegistryStore<MacEditSchema>(directory: directory, useOSFileLock: openedSQL == nil, writeData: writer)
        self.diagnostics = diagnostics; self.onDiagnostic = onDiagnostic
        if openedSQL == nil {
            _ = try core.readEnvelope()
        }
    }

    private static func makeLegacyV1Encoder() -> JSONEncoder { EditRecordCodec.encoder(legacyV1: true) }

    private static func encodeRecord(_ identity: OriginalFileIdentity, state: PhotoEditState) throws -> Data {
        try makeLegacyV1Encoder().encode(Record(identity: identity, state: state))
    }

    private static func encodeCanonicalRecord(_ identity: OriginalFileIdentity, state: PhotoEditState) throws -> Data {
        try EditRecordCodec.encoder(legacyV1: false).encode(Record(identity: identity, state: state))
    }

    private static func parseRecord(_ data: Data) throws -> Record {
        do {
            let record = try EditRecordCodec.decoder(flavor: .mac).decode(Record.self, from: data)
            try EditRecordCodec.validateState(record.state, isMac: true); return record
        } catch let error as UnusableEditRecordError { throw error }
        catch {
            let message = String(describing: error).localizedCaseInsensitiveContains("processing identity")
                ? L10n.text("不支持此处理版本，原有记录未被覆盖。") : L10n.format("无法读取调整记录：%@", error.localizedDescription)
            throw UnusableEditRecordError(message, underlying: error)
        }
    }

    private static func tryParseMigration(_ data: Data?, identity: OriginalFileIdentity) -> StoredMigration? {
        EditRecordCodec.parseMigration(data, flavor: .mac, isMac: true) { $0 == identity }
    }

    public func state(for url: URL) throws -> PhotoEditState? { try readState(for: url).state }
    public func readState(for url: URL) throws -> MacPhotoEditRecord {
        let identity = try OriginalFileIdentity(url)
        if let sqlStore { return try coreSnapshot(identity: identity, sqlStore: sqlStore) }
        return try snapshot(identity: identity, registry: try core.readEnvelope())
    }
    @discardableResult
    public func repairLegacyNormalX3fOnOpen(for url: URL) throws -> OpenX3fRepairResult<MacPhotoEditRecord> {
        let identity = try OriginalFileIdentity(url)
        if let sqlStore {
            let initial = try rawCoreSnapshot(identity: identity, sqlStore: sqlStore)
            let checked = initial.repairingLegacyNormalX3f()
            guard checked.changed else { return OpenX3fRepairResult(record: initial, repaired: false) }
            do {
                let pair = try core.performSync(clearingFailedKeys: { _ in [identity.path] }) {
                    try core.withWriteLock { () -> (record: MacPhotoEditRecord, repaired: Bool, notification: PreparedRecordsChange?) in
                        let currentIdentity = try OriginalFileIdentity(url)
                        let rawCurrent = try rawCoreSnapshot(identity: currentIdentity, sqlStore: sqlStore)
                        let repaired = rawCurrent.repairingLegacyNormalX3f()
                        guard repaired.changed, let repairedState = repaired.record.state else {
                            return (repaired.record, false, nil)
                        }
                        try EditRecordCodec.validateState(repairedState, isMac: true)
                        try runCustomWriteHook()
                        try upsertCoreRecord(identity: currentIdentity, state: repairedState, sqlStore: sqlStore)
                        recordCoreWriteFingerprint(sqlStore)
                        return (repaired.record, true, Self.prepareRecordsChanged([currentIdentity.path: repaired.record]))
                    }
                }
                postPreparedRecordsChanged(pair.notification)
                return OpenX3fRepairResult(record: pair.record, repaired: pair.repaired)
            } catch let error as UnusableEditRecordError {
                throw error
            } catch {
                return OpenX3fRepairResult(record: checked.record, repaired: true, writeError: error)
            }
        }
        let initial = try rawSnapshot(identity: identity, registry: try core.readEnvelope())
        let checked = initial.repairingLegacyNormalX3f()
        guard checked.changed else { return OpenX3fRepairResult(record: initial, repaired: false) }
        do {
            let pair = try core.performSync(clearingFailedKeys: { _ in [identity.path] }) {
                try core.withWriteLock { () -> (record: MacPhotoEditRecord, repaired: Bool, notification: PreparedRecordsChange?) in
                    var updated = try core.readEnvelope(allowCache: false, holdingWriteLock: true)
                    let currentIdentity = try OriginalFileIdentity(url)
                    let rawCurrent = try rawSnapshot(identity: currentIdentity, registry: updated)
                    let repaired = rawCurrent.repairingLegacyNormalX3f()
                    guard repaired.changed, let repairedState = repaired.record.state else {
                        return (repaired.record, false, nil)
                    }
                    try EditRecordCodec.validateState(repairedState, isMac: true)
                    updated.records[currentIdentity.path] = try Self.encodeRecord(currentIdentity, state: repairedState)
                    try core.writeEnvelope(&updated)
                    return (repaired.record, true, Self.prepareRecordsChanged([currentIdentity.path: repaired.record]))
                }
            }
            postPreparedRecordsChanged(pair.notification)
            return OpenX3fRepairResult(record: pair.record, repaired: pair.repaired)
        } catch let error as UnusableEditRecordError {
            throw error
        } catch {
            return OpenX3fRepairResult(record: checked.record, repaired: true, writeError: error)
        }
    }
    public func processingMigration(for url: URL) throws -> ProcessingMigrationReceipt<PhotoEditState>? {
        let identity = try OriginalFileIdentity(url)
        if let sqlStore { return Self.tryParseMigration(try sqlStore.getMigration(photoKey: identity.path), identity: identity)?.receipt }
        return Self.tryParseMigration((try core.readEnvelope()).processingMigrations?[identity.path], identity: identity)?.receipt
    }
    public var canonicalDirectoryPath: String { core.canonicalDirectoryPath }

    public func scanPathsReferencingFilms(_ identifiers: Set<String>) -> FilmReferenceScanResult {
        guard !identifiers.isEmpty else { return .init(matchedPaths: [], corruptPaths: [], registryUnreadable: false, diagnostics: []) }
        func fail(_ error: Error, _ message: String, _ stage: String) -> String {
            Self.logger.error("\(message, privacy: .public)"); diagnostics?.record(error as NSError, operation: .editPersistence, stage: stage)
            onDiagnostic?(message); return message
        }
        if let sqlStore {
            let snapData: Data
            let snapObj: [String: Any]
            do {
                snapData = try sqlStore.exportSnapshot()
                guard let parsed = try JSONSerialization.jsonObject(with: snapData) as? [String: Any] else {
                    throw CocoaError(.fileReadCorruptFile)
                }
                snapObj = parsed
            } catch {
                return .init(matchedPaths: [], corruptPaths: [], registryUnreadable: true,
                             diagnostics: [fail(error, "Failed to read edit registry during film invalidation: \(error.localizedDescription)", "scanPathsReferencingFilms.readRegistry")])
            }
            var matched = Set<String>(), corrupt = Set<String>(), recorded = [String]()
            if let records = snapObj["records"] as? [String: Any] {
                for (path, rawObj) in records {
                    do {
                        guard let recDict = rawObj as? [String: Any],
                              let idObj = recDict["identity"],
                              let stateObj = recDict["state"] else {
                            throw CocoaError(.fileReadCorruptFile)
                        }
                        let combined = try JSONSerialization.data(withJSONObject: ["identity": idObj, "state": stateObj], options: [])
                        let record = try Self.parseRecord(combined)
                        guard record.identity.path == path else {
                            recorded.append(fail(CocoaError(.fileReadCorruptFile), "Mismatched record path during film invalidation for \(path)", "scanPathsReferencingFilms.pathMismatch"))
                            corrupt.insert(path); continue
                        }
                        if let filmID = record.state.filmID, identifiers.contains(filmID) { matched.insert(path) }
                    } catch {
                        recorded.append(fail(error, "Corrupt or unreadable edit record during film invalidation for \(path): \(error.localizedDescription)", "scanPathsReferencingFilms.parseRecord"))
                        corrupt.insert(path)
                    }
                }
            }
            if let unusable = snapObj["unusable"] as? [String: String] {
                for (path, rawBlob) in unusable {
                    do {
                        _ = try Self.parseRecord(Data(rawBlob.utf8))
                        corrupt.insert(path)
                    } catch {
                        recorded.append(fail(error, "Corrupt or unreadable edit record during film invalidation for \(path): \(error.localizedDescription)", "scanPathsReferencingFilms.parseRecord"))
                        corrupt.insert(path)
                    }
                }
            }
            return .init(matchedPaths: matched, corruptPaths: corrupt, registryUnreadable: false, diagnostics: recorded)
        }
        let registry: EditRegistryEnvelope
        do { registry = try core.readEnvelope() } catch {
            return .init(matchedPaths: [], corruptPaths: [], registryUnreadable: true,
                         diagnostics: [fail(error, "Failed to read edit registry during film invalidation: \(error.localizedDescription)", "scanPathsReferencingFilms.readRegistry")])
        }
        var matched = Set<String>(), corrupt = Set<String>(), recorded = [String]()
        for (path, raw) in registry.records {
            do {
                let record = try Self.parseRecord(raw)
                guard record.identity.path == path else {
                    recorded.append(fail(CocoaError(.fileReadCorruptFile), "Mismatched record path during film invalidation for \(path)", "scanPathsReferencingFilms.pathMismatch"))
                    corrupt.insert(path); continue
                }
                if let filmID = record.state.filmID, identifiers.contains(filmID) { matched.insert(path) }
            } catch {
                recorded.append(fail(error, "Corrupt or unreadable edit record during film invalidation for \(path): \(error.localizedDescription)", "scanPathsReferencingFilms.parseRecord"))
                corrupt.insert(path)
            }
        }
        return .init(matchedPaths: matched, corruptPaths: corrupt, registryUnreadable: false, diagnostics: recorded)
    }

    public func pathsReferencingFilms(_ identifiers: Set<String>) -> Set<String> { scanPathsReferencingFilms(identifiers).pathsToInvalidate }
    public func notifyEditedInvalidation(forPaths paths: Set<String>) {
        guard !paths.isEmpty else { return }
        NotificationCenter.default.post(name: Self.didInvalidateEditedNotification, object: nil,
                                        userInfo: [Self.directoryPathUserInfoKey: canonicalDirectoryPath, Self.invalidatedPathsUserInfoKey: paths])
    }

    public static func stateRevisionDigest(for state: PhotoEditState) -> String {
        let data = (try? EditRecordCodec.encoder(legacyV1: false).encode(state)) ?? Data(String(describing: state).utf8)
        return SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
    }

    /// 由 App 启动时按 Analog 引擎是否注册写入；存储层广播的已编辑版本号要与界面判定一致。
    public static var analogAvailable = true

    public static func editedRevision(for state: PhotoEditState?, atPath path: String, analogAvailable: Bool) -> String? {
        guard let state else { return nil }
        let url = URL(fileURLWithPath: path)
        let isX3f = url.pathExtension.lowercased() == "x3f"
        let repaired = state.repairingLegacyNormalX3f(isX3f: isX3f).state
        let raw = !PhotoInputClassification.isRasterInput(url)
        let ctx = EditorAdjustmentContext(isRaw: raw, defaultExposureMode: raw ? Adjustments().exposureMode : .sensor, neutralFilmID: "",
                                       analogAvailable: analogAvailable)
        return EditorAdjustmentRules.isModified(scope: .all, snapshot: repaired, context: ctx) ? stateRevisionDigest(for: repaired) : nil
    }

    private static func prepareRecordsChanged(_ changes: [String: MacPhotoEditRecord]) -> PreparedRecordsChange? {
        guard !changes.isEmpty else { return nil }
        var revisions = [String: String](), identities = [String: (UInt64, Date, UInt64)]()
        for (path, record) in changes {
            identities[path] = (record.identity.size, record.identity.modified, record.identity.fileNumber)
            if let revision = Self.editedRevision(for: record.state, atPath: path, analogAvailable: Self.analogAvailable) { revisions[path] = revision }
        }
        return PreparedRecordsChange(changes: changes, editedRevisions: revisions, fileIdentities: identities)
    }

    private func postPreparedRecordsChanged(_ prepared: PreparedRecordsChange?) {
        guard let prepared else { return }
        NotificationCenter.default.post(name: Self.didChangeRecordsNotification, object: nil, userInfo: [
            Self.directoryPathUserInfoKey: canonicalDirectoryPath, Self.changedRecordsUserInfoKey: prepared.changes,
            Self.invalidatedPathsUserInfoKey: Set(prepared.changes.keys), Self.editedRevisionsUserInfoKey: prepared.editedRevisions,
            Self.fileIdentitiesUserInfoKey: prepared.fileIdentities
        ])
    }

    public var hasPendingCommits: Bool { core.hasPendingCommits }
    public var pendingCommitCount: Int { core.pendingCommitCount }
    public func waitForPendingIO() { core.waitForPendingIO() }
    @discardableResult public func deliverReadyCompletedCommits() -> Bool { core.deliverReadyCompletedCommits() }
    @discardableResult public func flushPendingCommits() -> Bool { core.flushPendingCommits() }

    public func enqueueSaveState(identity: OriginalFileIdentity, state: PhotoEditState?, clearsProcessingMigration: Bool = false,
                               postNotification: Bool = true, chainIfUndeliveredFailure: Bool = false,
                               completion: ((Result<MacPhotoEditRecord, Error>) -> Void)? = nil) throws {
        if let state { try EditRecordCodec.validateState(state, isMac: true) }
        core.enqueueCommit(key: identity.path, postDelivery: postNotification, chainIfUndeliveredFailure: chainIfUndeliveredFailure, operation: { [weak self] in
            guard let self else { throw AdjustmentCommitError.expired }
            let pair = try self.performSaveStateCore(identity: identity, state: state, clearsProcessingMigration: clearsProcessingMigration)
            return (pair.record, pair.notification.map { n in { [weak self] in self?.postPreparedRecordsChanged(n) } })
        }, completion: completion)
    }

    private func withSyncLockedEnvelope<T>(clearingKeys: @escaping (T) -> [String] = { _ in [] }, _ body: (inout EditRegistryEnvelope) throws -> T) throws -> T {
        try core.performSync(clearingFailedKeys: clearingKeys) {
            try core.withWriteLock {
                var envelope = try core.readEnvelope(allowCache: false, holdingWriteLock: true)
                return try body(&envelope)
            }
        }
    }

    public func commitProcessingMigration(expected: MacPhotoEditRecord, candidate: PhotoEditState?, quality: ProcessingMigrationQuality) throws -> MacPhotoEditRecord {
        if let sqlStore {
            let result = try core.performSync {
                try core.withWriteLock {
                    try expected.identity.requireCurrent()
                    guard try coreSnapshot(identity: expected.identity, sqlStore: sqlStore) == expected,
                          let original = expected.state else { throw AdjustmentCommitError.expired }
                    guard original.settings.processing.version <= 2, quality.isValid else { throw AdjustmentCommitError.expired }
                    if let existing = Self.tryParseMigration(try sqlStore.getMigration(photoKey: expected.identity.path), identity: expected.identity),
                       !existing.receipt.shouldAttempt(current: original, sourceVersion: original.settings.processing.version) {
                        throw AdjustmentCommitError.expired
                    }
                    if let candidate {
                        try EditRecordCodec.validateState(candidate, isMac: true)
                        guard candidate.settings.processing == .v3, quality.passes else { throw AdjustmentCommitError.expired }
                    }
                    let receipt = ProcessingMigrationReceipt(status: candidate == nil ? .kept : .migrated, original: original, quality: quality)
                    let stored = StoredMigration(identity: expected.identity, receipt: receipt)
                    let migData = try Self.makeLegacyV1Encoder().encode(stored)
                    try runCustomWriteHook()
                    if let candidate {
                        try upsertCoreRecord(identity: expected.identity, state: candidate, sqlStore: sqlStore)
                    }
                    try sqlStore.upsertMigration(photoKey: expected.identity.path, migrationJSON: String(decoding: migData, as: UTF8.self))
                    recordCoreWriteFingerprint(sqlStore)
                    return try coreSnapshot(identity: expected.identity, sqlStore: sqlStore)
                }
            }
            if let candidate, expected.state != candidate { postPreparedRecordsChanged(Self.prepareRecordsChanged([expected.identity.path: result])) }
            return result
        }
        let result = try withSyncLockedEnvelope { updated in
            try expected.identity.requireCurrent()
            guard try snapshot(identity: expected.identity, registry: updated) == expected, let original = expected.state else { throw AdjustmentCommitError.expired }
            let enc = Self.makeLegacyV1Encoder()
            try EditRecordCodec.commitMigration(
                core: core, key: expected.identity.path, identity: expected.identity, original: original, candidate: candidate, quality: quality,
                maxSourceVersion: 2, isMac: true, existingMigration: { Self.tryParseMigration($0.processingMigrations?[expected.identity.path], identity: expected.identity) },
                encodeRecord: { try Self.encodeRecord(expected.identity, state: $0) }, encodeMigration: { try enc.encode($0) }
            )
            return try snapshot(identity: expected.identity, registry: try core.readEnvelope(allowCache: false, holdingWriteLock: true))
        }
        if let candidate, expected.state != candidate { postPreparedRecordsChanged(Self.prepareRecordsChanged([expected.identity.path: result])) }
        return result
    }

    public func rollbackProcessingMigration(expected: MacPhotoEditRecord) throws -> MacPhotoEditRecord {
        let isX3f = URL(fileURLWithPath: expected.identity.path).pathExtension.lowercased() == "x3f"
        if let sqlStore {
            let result = try core.performSync {
                try core.withWriteLock {
                    try expected.identity.requireCurrent()
                    guard try coreSnapshot(identity: expected.identity, sqlStore: sqlStore) == expected,
                          let stored = Self.tryParseMigration(try sqlStore.getMigration(photoKey: expected.identity.path), identity: expected.identity) else {
                        throw AdjustmentCommitError.expired
                    }
                    var receipt = stored.receipt
                    guard receipt.status == .migrated else { throw AdjustmentCommitError.expired }
                    let restored = receipt.original.repairingLegacyNormalX3f(isX3f: isX3f).state
                    try EditRecordCodec.validateState(restored, isMac: true)
                    receipt.status = .rolledBack
                    let updatedMig = StoredMigration(identity: expected.identity, receipt: receipt)
                    let migData = try Self.makeLegacyV1Encoder().encode(updatedMig)
                    try runCustomWriteHook()
                    try upsertCoreRecord(identity: expected.identity, state: restored, sqlStore: sqlStore)
                    try sqlStore.upsertMigration(photoKey: expected.identity.path, migrationJSON: String(decoding: migData, as: UTF8.self))
                    recordCoreWriteFingerprint(sqlStore)
                    return try coreSnapshot(identity: expected.identity, sqlStore: sqlStore)
                }
            }
            if expected.state != result.state { postPreparedRecordsChanged(Self.prepareRecordsChanged([expected.identity.path: result])) }
            return result
        }
        let result = try withSyncLockedEnvelope { updated in
            try expected.identity.requireCurrent()
            guard try snapshot(identity: expected.identity, registry: updated) == expected,
                  let stored = Self.tryParseMigration(updated.processingMigrations?[expected.identity.path], identity: expected.identity) else { throw AdjustmentCommitError.expired }
            let enc = Self.makeLegacyV1Encoder()
            try EditRecordCodec.rollbackMigration(
                core: core, key: expected.identity.path, isMac: true, isX3f: isX3f, envelope: &updated, stored: stored,
                encodeRecord: { try Self.encodeRecord(expected.identity, state: $0) }, encodeMigration: { try enc.encode($0) }
            )
            return try snapshot(identity: expected.identity, registry: updated)
        }
        if expected.state != result.state { postPreparedRecordsChanged(Self.prepareRecordsChanged([expected.identity.path: result])) }
        return result
    }

    private func rawSnapshot(identity: OriginalFileIdentity, registry: EditRegistryEnvelope) throws -> MacPhotoEditRecord {
        guard let raw = registry.records[identity.path] else { return MacPhotoEditRecord(identity: identity, state: nil) }
        let record = try Self.parseRecord(raw)
        return MacPhotoEditRecord(identity: identity, state: record.identity == identity ? record.state : nil)
    }

    private func snapshot(identity: OriginalFileIdentity, registry: EditRegistryEnvelope) throws -> MacPhotoEditRecord {
        try rawSnapshot(identity: identity, registry: registry).repairingLegacyNormalX3f().record
    }

    public func save(_ url: URL, state: PhotoEditState) throws { try save([url], state: state) }
    public func save(_ urls: [URL], state: PhotoEditState) throws {
        if let sqlStore {
            let prepared = try core.performSync(clearingFailedKeys: { Array($0?.changes.keys ?? [:].keys) }) {
                try core.withWriteLock { () -> PreparedRecordsChange? in
                    try EditRecordCodec.validateState(state, isMac: true)
                    var changed = [String: MacPhotoEditRecord]()
                    for url in urls {
                        let identity = try OriginalFileIdentity(url)
                        if try rawCoreSnapshot(identity: identity, sqlStore: sqlStore).state == state { continue }
                        changed[identity.path] = MacPhotoEditRecord(identity: identity, state: state)
                    }
                    if !changed.isEmpty {
                        try runCustomWriteHook()
                        for (_, rec) in changed {
                            try upsertCoreRecord(identity: rec.identity, state: state, sqlStore: sqlStore)
                        }
                        recordCoreWriteFingerprint(sqlStore)
                    }
                    return Self.prepareRecordsChanged(changed)
                }
            }
            postPreparedRecordsChanged(prepared)
            return
        }
        let prepared = try withSyncLockedEnvelope(clearingKeys: { Array($0?.changes.keys ?? [:].keys) }) { updated -> PreparedRecordsChange? in
            try EditRecordCodec.validateState(state, isMac: true)
            var changed = [String: MacPhotoEditRecord]()
            for url in urls {
                let identity = try OriginalFileIdentity(url)
                if try rawSnapshot(identity: identity, registry: updated).state == state { continue }
                updated.records[identity.path] = try Self.encodeRecord(identity, state: state)
                changed[identity.path] = MacPhotoEditRecord(identity: identity, state: state)
            }
            if !changed.isEmpty { try core.writeEnvelope(&updated) }
            return Self.prepareRecordsChanged(changed)
        }
        postPreparedRecordsChanged(prepared)
    }

    private func performSaveStateCore(
        identity: OriginalFileIdentity,
        state: PhotoEditState?,
        clearsProcessingMigration: Bool,
        expected: MacPhotoEditRecord? = nil,
        provenance: EditProvenance? = nil,
        autoSnapshot: PreAgentAutoSnapshotOptions? = nil
    ) throws -> (record: MacPhotoEditRecord, notification: PreparedRecordsChange?) {
        if let sqlStore {
            var stateChanged = false
            let result = try core.withWriteLock { () -> MacPhotoEditRecord in
                if let state { try EditRecordCodec.validateState(state, isMac: true) }
                try identity.requireCurrent()
                let rawCurrent = try rawCoreSnapshot(identity: identity, sqlStore: sqlStore)
                let current = rawCurrent.repairingLegacyNormalX3f().record
                if let expected { guard current == expected else { throw AdjustmentCommitError.expired } }
                stateChanged = rawCurrent.state != state
                let hasMigration = (try sqlStore.getMigration(photoKey: identity.path)) != nil
                let clearsMigration = clearsProcessingMigration && hasMigration
                guard stateChanged || clearsMigration || provenance != nil else { return current }
                try runCustomWriteHook()
                if let autoSnapshot {
                    _ = try createOrReusePreAgentSnapshotLocked(
                        photoKey: identity.path,
                        preEditState: rawCurrent.state,
                        options: autoSnapshot,
                        sqlStore: sqlStore
                    )
                }
                if let state {
                    if clearsMigration {
                        try sqlStore.deleteEdit(photoKey: identity.path, writeTombstone: false, clearMigration: true)
                    }
                    try upsertCoreRecord(identity: identity, state: state, sqlStore: sqlStore, provenance: provenance)
                } else {
                    try sqlStore.deleteEdit(photoKey: identity.path, writeTombstone: false, clearMigration: clearsMigration)
                }
                recordCoreWriteFingerprint(sqlStore)
                return MacPhotoEditRecord(identity: identity, state: state)
            }
            return (result, stateChanged ? Self.prepareRecordsChanged([identity.path: result]) : nil)
        }
        var stateChanged = false
        let result = try core.withWriteLock {
            if let state { try EditRecordCodec.validateState(state, isMac: true) }
            var updated = try core.readEnvelope(allowCache: false, holdingWriteLock: true)
            try identity.requireCurrent()
            let rawCurrent = try rawSnapshot(identity: identity, registry: updated)
            let current = rawCurrent.repairingLegacyNormalX3f().record
            if let expected { guard current == expected else { throw AdjustmentCommitError.expired } }
            stateChanged = rawCurrent.state != state
            let clearsMigration = clearsProcessingMigration && updated.processingMigrations?[identity.path] != nil
            guard stateChanged || clearsMigration else { return current }
            if let state {
                let encoded = try Self.encodeRecord(identity, state: state)
                updated.records[identity.path] = EditRecordCodec.mergingUnknownFields(
                    from: updated.records[identity.path],
                    into: encoded,
                    hasIdentityWrapper: true
                )
            }
            else { updated.records.removeValue(forKey: identity.path) }
            if clearsMigration {
                updated.processingMigrations?.removeValue(forKey: identity.path)
                if updated.processingMigrations?.isEmpty == true { updated.processingMigrations = nil }
            }
            try core.writeEnvelope(&updated)
            return MacPhotoEditRecord(identity: identity, state: state)
        }
        return (result, stateChanged ? Self.prepareRecordsChanged([identity.path: result]) : nil)
    }

    @discardableResult
    public func saveState(
        identity: OriginalFileIdentity,
        state: PhotoEditState?,
        clearsProcessingMigration: Bool = false,
        provenance: EditProvenance? = nil,
        autoSnapshot: PreAgentAutoSnapshotOptions? = nil
    ) throws -> MacPhotoEditRecord {
        let pair = try core.performSync(clearingFailedKeys: { _ in [identity.path] }) {
            try performSaveStateCore(
                identity: identity,
                state: state,
                clearsProcessingMigration: clearsProcessingMigration,
                provenance: provenance,
                autoSnapshot: autoSnapshot
            )
        }
        postPreparedRecordsChanged(pair.notification); return pair.record
    }

    public func provenance(for url: URL) throws -> EditProvenance? {
        guard let sqlStore else { return nil }
        let identity = try OriginalFileIdentity(url)
        return try sqlStore.getEdit(photoKey: identity.path, includeTombstone: false)?.provenance
    }

    @discardableResult
    public func ensurePreAgentBaselineSnapshot(
        for identity: OriginalFileIdentity,
        options: PreAgentAutoSnapshotOptions
    ) throws -> EditSnapshotEntry {
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        return try core.performSync {
            try core.withWriteLock {
                let preState = try? rawCoreSnapshot(identity: identity, sqlStore: sqlStore).state
                let entry = try createOrReusePreAgentSnapshotLocked(
                    photoKey: identity.path,
                    preEditState: preState,
                    options: options,
                    sqlStore: sqlStore
                )
                recordCoreWriteFingerprint(sqlStore)
                return entry
            }
        }
    }

    @discardableResult public func saveTransferredState(_ state: PhotoEditState, expected: MacPhotoEditRecord) throws -> MacPhotoEditRecord {
        let pair = try core.performSync(clearingFailedKeys: { _ in [expected.identity.path] }) {
            try performSaveStateCore(identity: expected.identity, state: state, clearsProcessingMigration: false, expected: expected)
        }
        postPreparedRecordsChanged(pair.notification); return pair.record
    }

    @discardableResult public func resetToUnmodified(_ url: URL) throws -> MacPhotoEditRecord {
        if let sqlStore {
            let (result, prepared) = try core.performSync(clearingFailedKeys: { [$0.0.identity.path] }) {
                try core.withWriteLock { () -> (MacPhotoEditRecord, PreparedRecordsChange?) in
                    let identity = try OriginalFileIdentity(url)
                    let hadRecord = (try sqlStore.getEdit(photoKey: identity.path, includeTombstone: false)) != nil
                    let hadMigration = (try sqlStore.getMigration(photoKey: identity.path)) != nil
                    if hadRecord || hadMigration {
                        try runCustomWriteHook()
                        try sqlStore.deleteEdit(photoKey: identity.path, writeTombstone: false, clearMigration: true)
                        recordCoreWriteFingerprint(sqlStore)
                    }
                    let record = MacPhotoEditRecord(identity: identity, state: nil)
                    return (record, hadRecord ? Self.prepareRecordsChanged([identity.path: record]) : nil)
                }
            }
            postPreparedRecordsChanged(prepared); return result
        }
        let (result, prepared) = try withSyncLockedEnvelope(clearingKeys: { [$0.0.identity.path] }) { updated in
            let identity = try OriginalFileIdentity(url)
            let hadRecord = updated.records.removeValue(forKey: identity.path) != nil
            let hadMigration = updated.processingMigrations?.removeValue(forKey: identity.path) != nil
            if updated.processingMigrations?.isEmpty == true { updated.processingMigrations = nil }
            if hadRecord || hadMigration { try core.writeEnvelope(&updated) }
            let record = MacPhotoEditRecord(identity: identity, state: nil)
            return (record, hadRecord ? Self.prepareRecordsChanged([identity.path: record]) : nil)
        }
        postPreparedRecordsChanged(prepared); return result
    }

    // MARK: - Mac Core SQLite Helpers

    private func runCustomWriteHook() throws {
        guard let customWriteHook else { return }
        let probeURL = directory.appendingPathComponent(".sqlite-write-hook.tmp")
        defer { try? FileManager.default.removeItem(at: probeURL) }
        try customWriteHook(Data(), probeURL)
    }

    private func recordCoreWriteFingerprint(_ sqlStore: CoreEditStoreInstance) {
        let seq = try? sqlStore.notifySequence()
        let notifyURL = directory.appendingPathComponent(".edits.notify")
        let resolvedNotify = notifyURL.resolvingSymlinksInPath().standardizedFileURL.path
        let notifyFP = FileStatFingerprint(resolvedPath: resolvedNotify)
        let editsFP = FileStatFingerprint(resolvedPath: directory.appendingPathComponent("edits.json").resolvingSymlinksInPath().standardizedFileURL.path)
        writeFingerprintLock.lock()
        _lastCoreWriteNotifySequence = seq
        _lastCoreWriteFingerprint = notifyFP ?? editsFP
        writeFingerprintLock.unlock()
    }

    private func rawCoreSnapshot(identity: OriginalFileIdentity, sqlStore: CoreEditStoreInstance) throws -> MacPhotoEditRecord {
        guard let entry = try sqlStore.getEdit(photoKey: identity.path, includeTombstone: false) else {
            return MacPhotoEditRecord(identity: identity, state: nil)
        }
        if entry.isUnusable {
            let record = try Self.parseRecord(Data(entry.rawUnusableBlob.utf8))
            return MacPhotoEditRecord(identity: identity, state: record.identity == identity ? record.state : nil)
        }
        let idObj = try JSONSerialization.jsonObject(with: entry.identityJSON)
        let stateObj = try JSONSerialization.jsonObject(with: entry.stateJSON)
        let combined = try JSONSerialization.data(withJSONObject: ["identity": idObj, "state": stateObj], options: [])
        let record = try Self.parseRecord(combined)
        return MacPhotoEditRecord(identity: identity, state: record.identity == identity ? record.state : nil)
    }

    private func coreSnapshot(identity: OriginalFileIdentity, sqlStore: CoreEditStoreInstance) throws -> MacPhotoEditRecord {
        try rawCoreSnapshot(identity: identity, sqlStore: sqlStore).repairingLegacyNormalX3f().record
    }

    private func upsertCoreRecord(
        identity: OriginalFileIdentity,
        state: PhotoEditState,
        sqlStore: CoreEditStoreInstance,
        provenance: EditProvenance? = nil
    ) throws {
        let encoded = try Self.encodeCanonicalRecord(identity, state: state)
        var payload = (try JSONSerialization.jsonObject(with: encoded) as? [String: Any]) ?? [:]
        let existing = try sqlStore.getEdit(photoKey: identity.path, includeTombstone: false)
        if let existing,
           let unk = try? JSONSerialization.jsonObject(with: existing.unknownSlicesJSON) as? [String: Any],
           !unk.isEmpty {
            payload["unknown_slices"] = unk
        }
        let nowMs = Int64(Date().timeIntervalSince1970 * 1000.0)
        for (k, v) in try EditRecordCodec.provenanceDictionary(provenance, preserving: existing, fallbackTimestampMs: nowMs) {
            payload[k] = v
        }
        let jsonData = try JSONSerialization.data(withJSONObject: payload, options: [.sortedKeys])
        try sqlStore.upsertEdit(photoKey: identity.path, recordJSON: String(decoding: jsonData, as: UTF8.self))
    }

    private func createOrReusePreAgentSnapshotLocked(
        photoKey: String,
        preEditState: PhotoEditState?,
        options: PreAgentAutoSnapshotOptions,
        sqlStore: CoreEditStoreInstance
    ) throws -> EditSnapshotEntry {
        let rendition = options.rendition ?? ((preEditState?.settings.hdr?.mode == .hdr) ? .hdr : .sdr)
        if let sessionID = options.sessionID {
            let trimmed = sessionID.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !trimmed.isEmpty else {
                throw EditSnapshotError.storeError("snapshot_session_id must not be empty")
            }
            let sessionKey = "\(trimmed)|\(rendition.rawValue)|\(photoKey)"
            if let existingID = autoSnapshotSessionBaselines[sessionKey],
               let existingRec = try? sqlStore.getSnapshot(snapshotID: existingID),
               let entry = EditSnapshotEntry(coreRecord: existingRec) {
                return entry
            }
            let created = try createAutoSnapshotRecordLocked(
                photoKey: photoKey,
                rendition: rendition,
                preEditState: preEditState,
                requestedName: options.snapshotName,
                sqlStore: sqlStore
            )
            autoSnapshotSessionBaselines[sessionKey] = created.snapshotID
            return created
        }
        return try createAutoSnapshotRecordLocked(
            photoKey: photoKey,
            rendition: rendition,
            preEditState: preEditState,
            requestedName: options.snapshotName,
            sqlStore: sqlStore
        )
    }

    private func createAutoSnapshotRecordLocked(
        photoKey: String,
        rendition: EditSnapshotRendition,
        preEditState: PhotoEditState?,
        requestedName: String?,
        sqlStore: CoreEditStoreInstance
    ) throws -> EditSnapshotEntry {
        let baselineState = preEditState ?? PhotoEditState(settings: Adjustments(), filmID: "")
        let payloadData = try EditSnapshotEntry.encodeCanonicalPayload(baselineState, rendition: rendition)
        let chosenName: String
        if let requestedName {
            chosenName = requestedName
        } else {
            let existingNames = Set((try sqlStore.listSnapshots(photoKey: photoKey, rendition: rendition.rawValue)).snapshots.map(\.name))
            var candidate = "Before agent edit"
            var suffix = 2
            while existingNames.contains(candidate) {
                candidate = "Before agent edit (\(suffix))"
                suffix += 1
            }
            chosenName = candidate
        }
        let requestJSON = try EditRecordCodec.encodeSnapshotCreateRequest(
            photoKey: photoKey,
            rendition: rendition,
            name: chosenName,
            schemaVersion: 25,
            payloadData: payloadData
        )
        do {
            let created = try sqlStore.createSnapshot(requestJSON: requestJSON)
            guard let entry = EditSnapshotEntry(coreRecord: created) else {
                throw EditSnapshotError.invalidPayload("")
            }
            return entry
        } catch {
            throw EditRecordCodec.mapSnapshotError(error)
        }
    }

    // MARK: - Mac Edit Snapshots

    public func listSnapshots(for photoKey: String, rendition: EditSnapshotRendition) throws -> EditSnapshotListResult {
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        let seqBefore = try? sqlStore.notifySequence()
        do {
            let list = try sqlStore.listSnapshots(photoKey: photoKey, rendition: rendition.rawValue)
            let seqAfter = try? sqlStore.notifySequence()
            if let seqAfter, seqBefore == nil || seqAfter > seqBefore! {
                recordCoreWriteFingerprint(sqlStore)
            }
            return EditSnapshotListResult(coreList: list)
        } catch {
            let seqAfter = try? sqlStore.notifySequence()
            if let seqAfter, seqBefore == nil || seqAfter > seqBefore! {
                recordCoreWriteFingerprint(sqlStore)
            }
            throw EditRecordCodec.mapSnapshotError(error)
        }
    }

    @discardableResult
    public func createSnapshot(
        for photoKey: String,
        rendition: EditSnapshotRendition,
        name: String,
        schemaVersion: Int = 23,
        payloadData: Data
    ) throws -> EditSnapshotEntry {
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        let requestJSON = try EditRecordCodec.encodeSnapshotCreateRequest(
            photoKey: photoKey,
            rendition: rendition,
            name: name,
            schemaVersion: schemaVersion,
            payloadData: payloadData
        )
        return try core.performSync {
            try core.withWriteLock {
                do {
                    try runCustomWriteHook()
                    let created = try sqlStore.createSnapshot(requestJSON: requestJSON)
                    recordCoreWriteFingerprint(sqlStore)
                    guard let entry = EditSnapshotEntry(coreRecord: created) else {
                        throw EditSnapshotError.invalidPayload("")
                    }
                    return entry
                } catch {
                    throw EditRecordCodec.mapSnapshotError(error)
                }
            }
        }
    }

    public func getSnapshot(id: String) throws -> EditSnapshotEntry? {
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        let seqBefore = try? sqlStore.notifySequence()
        do {
            let record = try sqlStore.getSnapshot(snapshotID: id)
            let seqAfter = try? sqlStore.notifySequence()
            if let seqAfter, seqBefore == nil || seqAfter > seqBefore! {
                recordCoreWriteFingerprint(sqlStore)
            }
            guard let record else { return nil }
            guard let entry = EditSnapshotEntry(coreRecord: record) else {
                throw EditSnapshotError.invalidPayload("")
            }
            return entry
        } catch {
            let seqAfter = try? sqlStore.notifySequence()
            if let seqAfter, seqBefore == nil || seqAfter > seqBefore! {
                recordCoreWriteFingerprint(sqlStore)
            }
            throw EditRecordCodec.mapSnapshotError(error)
        }
    }

    @discardableResult
    public func renameSnapshot(id: String, newName: String) throws -> EditSnapshotEntry {
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        guard !newName.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else {
            throw EditSnapshotError.emptyName
        }
        return try core.performSync {
            try core.withWriteLock {
                let seqBefore = try? sqlStore.notifySequence()
                do {
                    try runCustomWriteHook()
                    let updated = try sqlStore.renameSnapshot(snapshotID: id, newName: newName)
                    recordCoreWriteFingerprint(sqlStore)
                    guard let entry = EditSnapshotEntry(coreRecord: updated) else {
                        throw EditSnapshotError.invalidPayload("")
                    }
                    return entry
                } catch {
                    let seqAfter = try? sqlStore.notifySequence()
                    if let seqAfter, seqBefore == nil || seqAfter > seqBefore! {
                        recordCoreWriteFingerprint(sqlStore)
                    }
                    throw EditRecordCodec.mapSnapshotError(error)
                }
            }
        }
    }

    @discardableResult
    public func deleteSnapshot(id: String) throws -> Bool {
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        return try core.performSync {
            try core.withWriteLock {
                let seqBefore = try? sqlStore.notifySequence()
                do {
                    try runCustomWriteHook()
                    let deleted = try sqlStore.deleteSnapshot(snapshotID: id)
                    let seqAfter = try? sqlStore.notifySequence()
                    if deleted || (seqAfter != nil && (seqBefore == nil || seqAfter! > seqBefore!)) {
                        recordCoreWriteFingerprint(sqlStore)
                    }
                    return deleted
                } catch {
                    throw EditRecordCodec.mapSnapshotError(error)
                }
            }
        }
    }
}

public final class MacResourceDigestCache: @unchecked Sendable {
    public static let defaultMaximumEntries = 128
    public static let shared = MacResourceDigestCache()
    public struct Result { public let identity: OriginalFileIdentity; public let digest: Data; public init(identity: OriginalFileIdentity, digest: Data) { self.identity = identity; self.digest = digest } }
    private let backingCache: FileDigestCache
    public var rawDigestCache: FileDigestCache { backingCache }
    public var maximumEntries: Int { backingCache.maximumEntries }
    public init(maximumEntries: Int = MacResourceDigestCache.defaultMaximumEntries) { self.backingCache = FileDigestCache(maximumEntries: max(1, maximumEntries)) }
    public var entryCount: Int { backingCache.entryCount }
    public var sha256Count: Int { backingCache.digestComputeCount }
    public func invalidate(url: URL) { backingCache.invalidate(for: url) }
    public func fingerprintDigest(for url: URL, maxBytes: Int? = nil, onHash: (() -> Void)? = nil, readData: ((URL) throws -> Data)? = nil) throws -> Result {
        let r = try backingCache.digestAndFingerprint(for: url, maximumBytes: maxBytes, returnOnUnstableThirdAttempt: true, onHash: onHash, readData: readData)
        return Result(identity: r.identity, digest: r.digest)
    }
}
