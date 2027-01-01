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
        "processing", "rawDetail", "captureSharpening", "inputProfile", "x3fMode", "hdr", "proRAWDecodeVersion", "exposureMode", "exposure",
        "temperature", "tint", "whiteBalanceMode", "asShotWhiteBalance", "strength",
        "contrast", "highlights", "shadows", "toneCurve", "saturation", "sharpening",
        "rawNoiseReduction", "chromaNoiseReduction", "waveletNoiseReduction",
        "aiDenoiseEnabled", "aiDenoiseBlend", "aiDenoiseMode", "hdrCameraAI", "photoEffects", "hsl",
        "lensCorrection", "geometry", "localMasks", "spotHeal",
        "supportsRawNoiseReduction", "masterRecipeID", "masterRecipeSettingsVersion", "recipeOverlay",
        "lutID", "lutStrength", "denoise", "displayChromaDenoise",
        "cameraCalibration", "pointColor", "selectiveColor", "bwMixer", "sharpenV2", "filmOptics",
        "opticalDiffusion", "filmEmulsion"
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
            if let mode = settingsDict["exposureMode"] as? Int, !(0...3).contains(mode) { throw EditPersistenceError.corruptStore }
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

internal enum IOSEditSchema: EditRegistrySchema {
    typealias IdentityKey = PhotoIdentity; typealias State = PhotoEditState; typealias Record = PhotoEditRecord
    static var requiresExistingDirectoryOnRead: Bool { true }; static var createDirectoryOnLock: Bool { false }
    static var requiresVersionOnDecode: Bool { false }; static var supportsDeletedTombstones: Bool { true }; static var allowUTF8BOM: Bool { true }
    static func futureVersionError() -> Error { EditPersistenceError.corruptStore }
    static func rootCorruptError(underlying: Error) -> Error { EditPersistenceError.corruptStore }
    static func didQuarantine(at url: URL, error: Error) { EditPersistence.onQuarantine?(url, error) }
}

internal enum MacEditSchema: EditRegistrySchema {
    typealias IdentityKey = OriginalFileIdentity; typealias State = PhotoEditState; typealias Record = MacPhotoEditRecord
    static var requiresExistingDirectoryOnRead: Bool { false }; static var createDirectoryOnLock: Bool { true }
    static var requiresVersionOnDecode: Bool { true }; static var supportsDeletedTombstones: Bool { false }; static var allowUTF8BOM: Bool { true }
    static func futureVersionError() -> Error { CocoaError(.fileReadCorruptFile) }
    static func rootCorruptError(underlying: Error) -> Error { CocoaError(.fileReadCorruptFile) }
    static func didQuarantine(at url: URL, error: Error) { MacEditPersistence.onQuarantine?(url, error) }
}

