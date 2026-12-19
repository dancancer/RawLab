import Foundation
import XCTest
@testable import RawLabKit

private final class MockSnapshotCoreEditStore: CoreEditStoreInstance {
    var notifySeq: UInt64 = 1
    var records: [String: CoreEditStoreEntry] = [:]
    var migrations: [String: Data] = [:]
    var snapshots: [String: CoreEditSnapshotRecord] = [:]
    var quarantined: [String: CoreQuarantinedSnapshot] = [:]

    var lazyQuarantineOnListID: String?
    var lazyQuarantineOnGetID: String?
    var listSnapshotCalls: [(photoKey: String, rendition: String)] = []
    var createSnapshotRequests: [String] = []
    var getSnapshotCalls: [String] = []
    var renameSnapshotCalls: [(id: String, newName: String)] = []
    var deleteSnapshotCalls: [String] = []

    func notifySequence() throws -> UInt64 { notifySeq }

    func getEdit(photoKey: String, includeTombstone: Bool) throws -> CoreEditStoreEntry? {
        guard let entry = records[photoKey] else { return nil }
        if entry.deletedTombstone && !includeTombstone { return nil }
        return entry
    }

    func upsertEdit(photoKey: String, recordJSON: String) throws {
        let data = Data(recordJSON.utf8)
        let obj = (try? JSONSerialization.jsonObject(with: data) as? [String: Any]) ?? [:]
        let idData = try JSONSerialization.data(withJSONObject: obj["identity"] ?? [:], options: [])
        let stateData = try JSONSerialization.data(withJSONObject: obj["state"] ?? [:], options: [])
        let unkData = try JSONSerialization.data(withJSONObject: obj["unknown_slices"] ?? [:], options: [])
        let sourceKind = (obj["source_kind"] as? String).flatMap(EditSourceKind.init(rawValue:)) ?? .user
        let sourceNote = obj["source_note"] as? String ?? ""
        let sourceTimestampMs = (obj["source_timestamp_ms"] as? NSNumber)?.int64Value ?? 0
        records[photoKey] = CoreEditStoreEntry(
            photoKey: photoKey,
            platformKind: "macos",
            identityJSON: idData,
            stateJSON: stateData,
            unknownSlicesJSON: unkData,
            rawUnusableBlob: "",
            isUnusable: false,
            deletedTombstone: false,
            updatedAtMs: 1_734_110_000_000,
            provenance: EditProvenance(
                sourceKind: sourceKind,
                sourceNote: sourceNote,
                sourceTimestampMs: sourceTimestampMs
            )
        )
        notifySeq &+= 1
    }

    func deleteEdit(photoKey: String, writeTombstone: Bool, clearMigration: Bool) throws {
        if writeTombstone {
            records[photoKey] = CoreEditStoreEntry(
                photoKey: photoKey,
                platformKind: "macos",
                identityJSON: Data(),
                stateJSON: Data(),
                unknownSlicesJSON: Data(),
                rawUnusableBlob: "",
                isUnusable: false,
                deletedTombstone: true,
                updatedAtMs: 1_734_110_000_000
            )
        } else {
            records.removeValue(forKey: photoKey)
        }
        if clearMigration {
            migrations.removeValue(forKey: photoKey)
        }
        notifySeq &+= 1
    }

    func listEdits() throws -> CoreEditStoreList {
        CoreEditStoreList(
            keys: records.values.filter { !$0.deletedTombstone && !$0.isUnusable }.map(\.photoKey),
            deleted: records.values.filter { $0.deletedTombstone }.map(\.photoKey),
            unusable: records.values.filter { $0.isUnusable }.map(\.photoKey)
        )
    }

    func exportSnapshot() throws -> Data {
        Data("{\"schema_version\":1,\"records\":{},\"snapshot_count\":\(snapshots.count + quarantined.count)}".utf8)
    }

    func getMigration(photoKey: String) throws -> Data? { migrations[photoKey] }
    func upsertMigration(photoKey: String, migrationJSON: String) throws {
        migrations[photoKey] = Data(migrationJSON.utf8)
        notifySeq &+= 1
    }

    func listSnapshots(photoKey: String, rendition: String) throws -> CoreEditSnapshotList {
        listSnapshotCalls.append((photoKey, rendition))
        if let qID = lazyQuarantineOnListID, let bad = snapshots.removeValue(forKey: qID) {
            quarantined[qID] = CoreQuarantinedSnapshot(
                snapshotID: bad.snapshotID,
                photoKey: bad.photoKey,
                rendition: bad.rendition,
                name: bad.name,
                reason: "corrupt_payload_json",
                rawUnusableBlob: String(decoding: bad.payloadJSON, as: UTF8.self)
            )
            notifySeq &+= 1
            lazyQuarantineOnListID = nil
        }
        let matched = snapshots.values
            .filter { $0.photoKey == photoKey && (rendition.isEmpty || $0.rendition == rendition) }
            .sorted { ($0.createdAtMs, $0.snapshotID) < ($1.createdAtMs, $1.snapshotID) }
        let matchedQuarantined = quarantined.values
            .filter { $0.photoKey == photoKey && (rendition.isEmpty || $0.rendition == rendition) }
            .sorted { $0.snapshotID < $1.snapshotID }
        return CoreEditSnapshotList(
            schemaVersion: 2,
            photoKey: photoKey,
            rendition: rendition.isEmpty ? nil : rendition,
            snapshots: matched,
            quarantined: matchedQuarantined
        )
    }

    func createSnapshot(requestJSON: String) throws -> CoreEditSnapshotRecord {
        createSnapshotRequests.append(requestJSON)
        let data = Data(requestJSON.utf8)
        guard let obj = try JSONSerialization.jsonObject(with: data) as? [String: Any],
              let photoKey = obj["photo_key"] as? String,
              let rendition = obj["rendition"] as? String,
              let rawName = obj["name"] as? String else {
            throw CoreBackendError(status: 1, reason: "invalid_argument", message: "invalid request")
        }
        let name = rawName.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !name.isEmpty else {
            throw CoreBackendError(status: 1, reason: "invalid_argument", message: "snapshot name must not be empty")
        }
        if snapshots.values.contains(where: { $0.photoKey == photoKey && $0.rendition == rendition && $0.name == name }) {
            throw CoreBackendError(status: 1, reason: "invalid_argument", message: "Duplicate snapshot name already exists")
        }
        let payloadData = try JSONSerialization.data(withJSONObject: obj["payload"] ?? [:], options: [.sortedKeys])
        let nowMs: Int64 = 1_734_110_000_000 + Int64(snapshots.count)
        let record = CoreEditSnapshotRecord(
            snapshotID: UUID().uuidString.lowercased(),
            photoKey: photoKey,
            rendition: rendition,
            name: name,
            schemaVersion: (obj["schema_version"] as? Int) ?? 23,
            payloadJSON: payloadData,
            createdAtMs: nowMs,
            updatedAtMs: nowMs
        )
        snapshots[record.snapshotID] = record
        notifySeq &+= 1
        return record
    }

    func getSnapshot(snapshotID: String) throws -> CoreEditSnapshotRecord? {
        getSnapshotCalls.append(snapshotID)
        if let qID = lazyQuarantineOnGetID, qID == snapshotID, let bad = snapshots.removeValue(forKey: qID) {
            quarantined[qID] = CoreQuarantinedSnapshot(
                snapshotID: bad.snapshotID,
                photoKey: bad.photoKey,
                rendition: bad.rendition,
                name: bad.name,
                reason: "corrupt_payload_json",
                rawUnusableBlob: String(decoding: bad.payloadJSON, as: UTF8.self)
            )
            notifySeq &+= 1
            lazyQuarantineOnGetID = nil
            throw CoreBackendError(status: 3, reason: "io_error", message: "Snapshot is corrupt and quarantined")
        }
        if quarantined[snapshotID] != nil {
            throw CoreBackendError(status: 3, reason: "io_error", message: "Snapshot is corrupt and quarantined")
        }
        return snapshots[snapshotID]
    }

    func renameSnapshot(snapshotID: String, newName: String) throws -> CoreEditSnapshotRecord {
        renameSnapshotCalls.append((snapshotID, newName))
        guard let existing = snapshots[snapshotID] else {
            if quarantined[snapshotID] != nil {
                throw CoreBackendError(status: 3, reason: "io_error", message: "Snapshot is corrupt and quarantined")
            }
            throw CoreBackendError(status: 1, reason: "invalid_argument", message: "Snapshot not found")
        }
        let trimmed = newName.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else {
            throw CoreBackendError(status: 1, reason: "invalid_argument", message: "empty name")
        }
        if snapshots.values.contains(where: {
            $0.snapshotID != snapshotID && $0.photoKey == existing.photoKey && $0.rendition == existing.rendition && $0.name == trimmed
        }) {
            throw CoreBackendError(status: 1, reason: "invalid_argument", message: "Duplicate snapshot name")
        }
        let updated = CoreEditSnapshotRecord(
            snapshotID: existing.snapshotID,
            photoKey: existing.photoKey,
            rendition: existing.rendition,
            name: trimmed,
            schemaVersion: existing.schemaVersion,
            payloadJSON: existing.payloadJSON,
            createdAtMs: existing.createdAtMs,
            updatedAtMs: existing.updatedAtMs + 10
        )
        snapshots[snapshotID] = updated
        notifySeq &+= 1
        return updated
    }

    func deleteSnapshot(snapshotID: String) throws -> Bool {
        deleteSnapshotCalls.append(snapshotID)
        let removedHealthy = snapshots.removeValue(forKey: snapshotID) != nil
        let removedQuarantined = quarantined.removeValue(forKey: snapshotID) != nil
        if removedHealthy || removedQuarantined {
            notifySeq &+= 1
            return true
        }
        return false
    }
}

private final class MockCoreEditStoreFactory: CoreEditStoreFactory {
    let instance: MockSnapshotCoreEditStore
    init(instance: MockSnapshotCoreEditStore) { self.instance = instance }
    func open(directory: URL, isMac: Bool) throws -> CoreEditStoreInstance? { instance }
}

final class EditSnapshotsAndReferenceTests: XCTestCase {
    private var temporaryRoot: URL!
    private var previousEditStoreFactory: CoreEditStoreFactory?

    override func setUpWithError() throws {
        try super.setUpWithError()
        temporaryRoot = FileManager.default.temporaryDirectory
            .appendingPathComponent("RawLabKitSnapshotTests-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: temporaryRoot, withIntermediateDirectories: true)
        previousEditStoreFactory = RawLabCoreBackends.editStore
    }

    override func tearDownWithError() throws {
        RawLabCoreBackends.editStore = previousEditStoreFactory
        if let temporaryRoot {
            try? FileManager.default.removeItem(at: temporaryRoot)
        }
        try super.tearDownWithError()
    }

    private func makePhotoState(exposure: Double, contrast: Double = 1.0, hdrExposure: Double? = nil, hdrMode: HDRSettings.Mode = .hdr) -> PhotoEditState {
        var settings = Adjustments()
        settings.exposure = exposure
        settings.contrast = contrast
        if let hdrExposure {
            var hdr = HDRSettings()
            hdr.mode = hdrMode
            hdr.exposure = hdrExposure
            settings.hdr = hdr
        }
        return PhotoEditState(settings: settings, filmID: "CLASSIC_CHROME")
    }

    func testEditSnapshotModelsEncodingDecodingAndMapping() throws {
        XCTAssertEqual(EditSnapshotRendition.sdr.badgeTitle, "SDR")
        XCTAssertEqual(EditSnapshotRendition.hdr.badgeTitle, "HDR")

        // SDR canonical payload strips dormant HDR block and resets updatedAt
        let stateWithDormantHDR = makePhotoState(exposure: 0.75, contrast: 1.2, hdrExposure: -0.5, hdrMode: .sdr)
        let sdrData = try EditSnapshotEntry.encodeCanonicalPayload(stateWithDormantHDR, rendition: .sdr)
        let sdrRawObj = try XCTUnwrap(JSONSerialization.jsonObject(with: sdrData) as? [String: Any])
        let sdrSettingsObj = try XCTUnwrap(sdrRawObj["settings"] as? [String: Any])
        XCTAssertNil(sdrSettingsObj["hdr"], "SDR snapshot payload must strip dormant hdr block")

        let coreSDR = CoreEditSnapshotRecord(
            snapshotID: "11111111-1111-4111-8111-111111111111",
            photoKey: "/tmp/a.dng",
            rendition: "sdr",
            name: "Warm Film",
            schemaVersion: 23,
            payloadJSON: sdrData,
            createdAtMs: 100,
            updatedAtMs: 200
        )
        let sdrEntry = try XCTUnwrap(EditSnapshotEntry(coreRecord: coreSDR))
        let decodedSDR = try sdrEntry.decodeState(flavor: .mac)
        XCTAssertEqual(decodedSDR.settings.exposure, 0.75, accuracy: 1e-6)
        XCTAssertNil(decodedSDR.settings.hdr)

        // HDR canonical payload retains HDR block
        let hdrState = makePhotoState(exposure: 0.25, hdrExposure: 0.875, hdrMode: .hdr)
        let hdrData = try EditSnapshotEntry.encodeCanonicalPayload(hdrState, rendition: .hdr)
        let coreHDR = CoreEditSnapshotRecord(
            snapshotID: "22222222-2222-4222-8222-222222222222",
            photoKey: "/tmp/a.dng",
            rendition: "hdr",
            name: "HDR Look",
            schemaVersion: 23,
            payloadJSON: hdrData,
            createdAtMs: 300,
            updatedAtMs: 400
        )
        let hdrEntry = try XCTUnwrap(EditSnapshotEntry(coreRecord: coreHDR))
        let decodedHDR = try hdrEntry.decodeState(flavor: .mac)
        XCTAssertEqual(decodedHDR.settings.hdr?.mode, .hdr)
        XCTAssertEqual(decodedHDR.settings.hdr?.exposure ?? 0, 0.875, accuracy: 1e-6)

        // Unknown rendition yields nil
        let invalidCore = CoreEditSnapshotRecord(
            snapshotID: "33333333-3333-4333-8333-333333333333",
            photoKey: "/tmp/a.dng",
            rendition: "unknown",
            name: "Bad",
            schemaVersion: 23,
            payloadJSON: sdrData,
            createdAtMs: 1,
            updatedAtMs: 1
        )
        XCTAssertNil(EditSnapshotEntry(coreRecord: invalidCore))

        let coreList = CoreEditSnapshotList(
            schemaVersion: 2,
            photoKey: "/tmp/a.dng",
            rendition: "sdr",
            snapshots: [coreSDR, invalidCore],
            quarantined: [
                CoreQuarantinedSnapshot(
                    snapshotID: "44444444-4444-4444-8444-444444444444",
                    photoKey: "/tmp/a.dng",
                    rendition: "sdr",
                    name: "Broken",
                    reason: "corrupt_payload_json",
                    rawUnusableBlob: "{bad"
                )
            ]
        )
        let mapped = EditSnapshotListResult(coreList: coreList)
        XCTAssertEqual(mapped.snapshots.count, 1)
        XCTAssertEqual(mapped.quarantined.count, 1)
        XCTAssertEqual(mapped.quarantined.first?.reason, "corrupt_payload_json")

        for err: EditSnapshotError in [
            .storeUnavailable,
            .emptyName,
            .duplicateName,
            .invalidPayload(""),
            .quarantined(""),
            .notFound,
            .storeError(""),
        ] {
            XCTAssertFalse((err.errorDescription ?? "").isEmpty)
        }
    }

    func testReferenceViewStateLifecycleAndResetForPhotoSwitch() {
        var state = ReferenceViewState(split: .nan)
        XCTAssertFalse(state.isActive)
        XCTAssertNil(state.source)
        XCTAssertEqual(state.layoutMode, .sideBySide)
        XCTAssertEqual(state.split, 0.5)
        XCTAssertTrue(state.synchronizedViewport)

        state.setSplit(-0.5)
        XCTAssertEqual(state.split, 0.0)
        state.setSplit(1.75)
        XCTAssertEqual(state.split, 1.0)
        state.setSplit(0.32)
        state.setSplit(.infinity)
        XCTAssertEqual(state.split, 0.32)

        let url = URL(fileURLWithPath: "/tmp/ref.dng")
        state.pin(.folderPhoto(url), layoutMode: .wipe)
        XCTAssertTrue(state.isActive)
        XCTAssertEqual(state.source, .folderPhoto(url))
        XCTAssertEqual(state.layoutMode, .wipe)

        state.close()
        XCTAssertFalse(state.isActive)
        XCTAssertNil(state.source)
        XCTAssertEqual(state.split, 0.32)

        state.pin(.externalImage(url), layoutMode: .sideBySide)
        state.setSplit(0.72)
        state.resetForPhotoSwitch()
        XCTAssertFalse(state.isActive)
        XCTAssertNil(state.source)
        XCTAssertEqual(state.split, 0.5)
    }

    func testMacEditPersistenceSnapshotsCRUDAndLazyQuarantineFingerprintFence() throws {
        let mock = MockSnapshotCoreEditStore()
        RawLabCoreBackends.editStore = MockCoreEditStoreFactory(instance: mock)

        let storeDir = temporaryRoot.appendingPathComponent("mac-store", isDirectory: true)
        try FileManager.default.createDirectory(at: storeDir, withIntermediateDirectories: true)
        let notifyURL = storeDir.appendingPathComponent(".edits.notify")
        try Data("1\n".utf8).write(to: notifyURL)
        let notifyPath = ExternalStoreFileWatcher.canonicalTargetPath(for: notifyURL)

        let persistence = try MacEditPersistence(directory: storeDir)
        let photoKey = "/tmp/photos/IMG_0001.DNG"
        let sdrPayload = try EditSnapshotEntry.encodeCanonicalPayload(makePhotoState(exposure: 0.4), rendition: .sdr)
        let hdrPayload = try EditSnapshotEntry.encodeCanonicalPayload(makePhotoState(exposure: 0.1, hdrExposure: 0.9), rendition: .hdr)

        // Create SDR & HDR snapshots with same name independently
        let sdr = try persistence.createSnapshot(for: photoKey, rendition: .sdr, name: "Look A", payloadData: sdrPayload)
        let hdr = try persistence.createSnapshot(for: photoKey, rendition: .hdr, name: "Look A", payloadData: hdrPayload)
        XCTAssertNotEqual(sdr.snapshotID, hdr.snapshotID)
        XCTAssertTrue(persistence.isSelfWrite(changedPath: notifyPath), "createSnapshot records self-write fingerprint")

        // Duplicate name in same rendition maps to EditSnapshotError.duplicateName
        XCTAssertThrowsError(
            try persistence.createSnapshot(for: photoKey, rendition: .sdr, name: "Look A", payloadData: sdrPayload)
        ) { error in
            XCTAssertEqual(error as? EditSnapshotError, .duplicateName)
        }

        // Empty name throws .emptyName
        XCTAssertThrowsError(try persistence.renameSnapshot(id: sdr.snapshotID, newName: "   ")) { error in
            XCTAssertEqual(error as? EditSnapshotError, .emptyName)
        }

        // Rename & Get
        let renamed = try persistence.renameSnapshot(id: sdr.snapshotID, newName: "Look A Warm")
        XCTAssertEqual(renamed.name, "Look A Warm")
        XCTAssertEqual(try persistence.getSnapshot(id: sdr.snapshotID)?.name, "Look A Warm")

        // Simulate external store bump -> isSelfWrite must become false
        mock.notifySeq &+= 1
        XCTAssertFalse(persistence.isSelfWrite(changedPath: notifyPath), "External notifySequence bump invalidates self-write")

        // Lazy quarantine during listSnapshots bumps notifySequence -> recordCoreWriteFingerprint must run!
        let corruptCandidate = try persistence.createSnapshot(for: photoKey, rendition: .sdr, name: "Soon Corrupt", payloadData: sdrPayload)
        mock.notifySeq &+= 1 // external bump clears self-write before lazy quarantine test
        XCTAssertFalse(persistence.isSelfWrite(changedPath: notifyPath))

        mock.lazyQuarantineOnListID = corruptCandidate.snapshotID
        let listedAfterQuarantine = try persistence.listSnapshots(for: photoKey, rendition: .sdr)
        XCTAssertEqual(listedAfterQuarantine.snapshots.map(\.snapshotID), [sdr.snapshotID])
        XCTAssertEqual(listedAfterQuarantine.quarantined.map(\.snapshotID), [corruptCandidate.snapshotID])
        XCTAssertTrue(
            persistence.isSelfWrite(changedPath: notifyPath),
            "listSnapshots lazy quarantine bump must invoke recordCoreWriteFingerprint so watcher treats it as self-write"
        )

        // Lazy quarantine during getSnapshot (throws .quarantined AND bumps notifySequence) -> recordCoreWriteFingerprint must run!
        let secondCorrupt = try persistence.createSnapshot(for: photoKey, rendition: .sdr, name: "Corrupt On Get", payloadData: sdrPayload)
        mock.notifySeq &+= 1
        XCTAssertFalse(persistence.isSelfWrite(changedPath: notifyPath))

        mock.lazyQuarantineOnGetID = secondCorrupt.snapshotID
        XCTAssertThrowsError(try persistence.getSnapshot(id: secondCorrupt.snapshotID)) { error in
            XCTAssertEqual(error as? EditSnapshotError, .quarantined("Snapshot is corrupt and quarantined"))
        }
        XCTAssertTrue(
            persistence.isSelfWrite(changedPath: notifyPath),
            "getSnapshot lazy quarantine bump must invoke recordCoreWriteFingerprint even on error path"
        )

        // Delete healthy & quarantined snapshots
        XCTAssertTrue(try persistence.deleteSnapshot(id: corruptCandidate.snapshotID))
        XCTAssertTrue(try persistence.deleteSnapshot(id: secondCorrupt.snapshotID))
        XCTAssertTrue(try persistence.deleteSnapshot(id: hdr.snapshotID))
        XCTAssertFalse(try persistence.deleteSnapshot(id: "00000000-0000-4000-8000-000000000000"))
    }

    func testIOSEditPersistenceSnapshotCRUDAndPhotoIdentityResolution() throws {
        let mock = MockSnapshotCoreEditStore()
        RawLabCoreBackends.editStore = MockCoreEditStoreFactory(instance: mock)

        let storeDir = temporaryRoot.appendingPathComponent("ios-store", isDirectory: true)
        try FileManager.default.createDirectory(at: storeDir, withIntermediateDirectories: true)
        let persistence = try EditPersistence(directory: storeDir)

        let identity = PhotoIdentity(
            resourceIdentifier: "ph-asset-123",
            contentIdentifier: "content-hash-abc",
            legacyContentIdentifier: nil
        )
        let payload = try EditSnapshotEntry.encodeCanonicalPayload(makePhotoState(exposure: 0.55), rendition: .sdr)

        // Seed snapshot under fallback identity.key to verify fallback lookup in listSnapshots(for: PhotoIdentity)
        let fallbackCreated = try persistence.createSnapshot(for: identity.key, rendition: .sdr, name: "Fallback Key Snap", payloadData: payload)
        let listed = try persistence.listSnapshots(for: identity, rendition: .sdr)
        XCTAssertEqual(listed.snapshots.map(\.snapshotID), [fallbackCreated.snapshotID])

        // Creating via PhotoIdentity writes under resolvedKey (identity.editKey)
        let createdForIdentity = try persistence.createSnapshot(for: identity, rendition: .sdr, name: "Identity Key Snap", payloadData: payload)
        XCTAssertEqual(createdForIdentity.photoKey, identity.editKey)

        let renamed = try persistence.renameSnapshot(id: createdForIdentity.snapshotID, newName: "Renamed iOS Snap")
        XCTAssertEqual(renamed.name, "Renamed iOS Snap")
        XCTAssertEqual(try persistence.getSnapshot(id: createdForIdentity.snapshotID)?.name, "Renamed iOS Snap")
        XCTAssertTrue(try persistence.deleteSnapshot(id: createdForIdentity.snapshotID))
    }

    func testEditTransferSessionApplySnapshotSingleStepUndoRedoTwentyCycles() throws {
        RawLabCoreBackends.editStore = nil
        let dir = temporaryRoot.appendingPathComponent("transfer-cycles", isDirectory: true)
        let photoURL = temporaryRoot.appendingPathComponent("sample.raw")
        try Data("raw-photo-bytes".utf8).write(to: photoURL)

        let store = try MacEditPersistence(directory: dir)
        let session = AdjustmentTransferSession(store: store)
        var baseState = makePhotoState(exposure: 0.2, contrast: 1.05)
        let identity = try OriginalFileIdentity(photoURL)
        let initialSaved = try store.saveState(identity: identity, state: baseState)
        session.adoptProcessingMigration(initialSaved)

        for cycle in 1...20 {
            let expectedExposure = 0.2 + Double(cycle) * 0.05
            let targetState = makePhotoState(exposure: expectedExposure, contrast: 1.05 + Double(cycle) * 0.01)
            let currentRecord = session.knownRecord(forPath: initialSaved.identity.path) ?? initialSaved

            let applyOutcome = session.applySnapshotOperation(
                expected: currentRecord,
                state: targetState,
                displayName: "Snapshot \(cycle)"
            )
            XCTAssertEqual(applyOutcome.status, .applied, "Cycle \(cycle): applySnapshotOperation succeeded")
            XCTAssertEqual(session.transactions.count, cycle, "Cycle \(cycle): single history transaction added")
            XCTAssertEqual(
                applyOutcome.saved?.state?.settings.exposure ?? -99,
                expectedExposure,
                accuracy: 1e-6,
                "Cycle \(cycle): applied exposure matches snapshot"
            )
            XCTAssertTrue(session.canUndoPhoto(photoURL), "Cycle \(cycle): can undo immediately after snapshot apply")

            // Single-step Undo reverts entire snapshot application
            let undoOutcomes = session.undoPhoto(photoURL)
            XCTAssertEqual(undoOutcomes.count, 1, "Cycle \(cycle): single-step undo produces 1 outcome")
            XCTAssertEqual(undoOutcomes.first?.status, .applied)
            XCTAssertEqual(
                undoOutcomes.first?.saved?.state?.settings.exposure ?? -99,
                baseState.settings.exposure,
                accuracy: 1e-6,
                "Cycle \(cycle): single-step undo restores exact pre-snapshot exposure"
            )
            XCTAssertEqual(
                undoOutcomes.first?.saved?.state?.settings.contrast ?? -99,
                baseState.settings.contrast,
                accuracy: 1e-6,
                "Cycle \(cycle): single-step undo restores exact pre-snapshot contrast"
            )
            XCTAssertTrue(session.canRedoPhoto(photoURL), "Cycle \(cycle): can redo after undo")

            // Single-step Redo reapplies snapshot cleanly
            let redoOutcomes = session.redoPhoto(photoURL)
            XCTAssertEqual(redoOutcomes.count, 1, "Cycle \(cycle): single-step redo produces 1 outcome")
            XCTAssertEqual(redoOutcomes.first?.status, .applied)
            XCTAssertEqual(
                redoOutcomes.first?.saved?.state?.settings.exposure ?? -99,
                expectedExposure,
                accuracy: 1e-6,
                "Cycle \(cycle): single-step redo restores snapshot exposure"
            )
            XCTAssertEqual(
                try store.state(for: photoURL)?.settings.exposure ?? -99,
                expectedExposure,
                accuracy: 1e-6,
                "Cycle \(cycle): disk state matches redone snapshot"
            )

            baseState = targetState
        }
    }

    func testAgentProvenanceAndPreAgentSessionBaselineSnapshots() throws {
        let mock = MockSnapshotCoreEditStore()
        RawLabCoreBackends.editStore = MockCoreEditStoreFactory(instance: mock)
        defer { RawLabCoreBackends.editStore = nil }

        let dir = temporaryRoot.appendingPathComponent("mac-prov-snap", isDirectory: true)
        let photoURL = temporaryRoot.appendingPathComponent("agent-sample.arw")
        try Data("raw-photo-bytes".utf8).write(to: photoURL)
        let identity = try OriginalFileIdentity(photoURL)
        let persistence = try MacEditPersistence(directory: dir)

        // 1. User seed edit
        _ = try persistence.saveState(
            identity: identity,
            state: makePhotoState(exposure: 0.35),
            provenance: EditProvenance(sourceKind: .user, sourceNote: "User start", sourceTimestampMs: 1_000)
        )
        XCTAssertEqual(try persistence.provenance(for: photoURL)?.sourceKind, .user)
        XCTAssertEqual(try persistence.listSnapshots(for: identity.path, rendition: .sdr).snapshots.count, 0)

        // 2. Window takeover session creates exactly 1 baseline snapshot across multiple saves
        for step in 1...3 {
            let note512 = String(repeating: "测", count: 512)
            _ = try persistence.saveState(
                identity: identity,
                state: makePhotoState(exposure: 0.35 + Double(step) * 0.2),
                provenance: EditProvenance(
                    sourceKind: .agentAssistant,
                    sourceNote: step == 1 ? note512 : "Refined step \(step)",
                    sourceTimestampMs: Int64(2_000 + step)
                ),
                autoSnapshot: PreAgentAutoSnapshotOptions(sessionID: "takeover-swift-1")
            )
        }
        let sessionSnaps = try persistence.listSnapshots(for: identity.path, rendition: .sdr).snapshots
        XCTAssertEqual(sessionSnaps.count, 1)
        XCTAssertEqual(sessionSnaps.first?.name, "Before agent edit")
        XCTAssertEqual(try sessionSnaps.first?.decodeState().settings.exposure ?? -99, 0.35, accuracy: 1e-6)
        XCTAssertEqual(try persistence.provenance(for: photoURL)?.sourceKind, .agentAssistant)
        XCTAssertEqual(try persistence.provenance(for: photoURL)?.sourceNote, "Refined step 3")

        // 3. Standalone apply without sessionID creates a 2nd pre-apply snapshot
        _ = try persistence.saveState(
            identity: identity,
            state: makePhotoState(exposure: 1.25),
            provenance: EditProvenance(sourceKind: .agentMCP, sourceNote: "Standalone MCP", sourceTimestampMs: 5_000),
            autoSnapshot: PreAgentAutoSnapshotOptions()
        )
        let allSnaps = try persistence.listSnapshots(for: identity.path, rendition: .sdr).snapshots
        XCTAssertEqual(allSnaps.count, 2)
        XCTAssertEqual(allSnaps.last?.name, "Before agent edit (2)")
        XCTAssertEqual(try allSnaps.last?.decodeState().settings.exposure ?? -99, 0.95, accuracy: 1e-6)

        // 4. Reject oversized (>512 scalars), NUL byte, or negative timestamp
        XCTAssertThrowsError(
            try EditProvenance.validated(
                sourceKind: .agentCLI,
                sourceNote: String(repeating: "x", count: 513),
                sourceTimestampMs: 10
            )
        )
        XCTAssertThrowsError(
            try EditProvenance.validated(sourceKind: .agentCLI, sourceNote: "bad\0note", sourceTimestampMs: 10)
        )
        XCTAssertThrowsError(
            try EditProvenance.validated(sourceKind: .agentCLI, sourceNote: "ok", sourceTimestampMs: -1)
        )
    }
}
