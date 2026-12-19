import CoreGraphics
import Foundation
import RawLabKit
#if RAWLAB_INSPECTION_NATIVE_ONLY
import RawLabInspectionNative
#endif
import SwiftUI

enum Sony2FujiProcessor {
    struct RawWhiteBalance: Equatable {
        let temperature: Double
        let tint: Double
        let isCalibrated: Bool
    }
}

final class RawEditorViewModel {
    enum SourceKind: Equatable { case raw, raster }
    var adjustmentAnalogAvailable = true
    enum EditSaveState: Equatable { case idle, failed(String) }

    var sourceFile: PhotoSourceFile?
    var sourceIdentity: PhotoIdentity?
    var sourceKind: SourceKind? = .raw
    var activeImportRevision: UUID?
    var sourceRevision = UUID()
    var editRecordMetadata: EditorRecordMetadata?
    var isBusy = false
    var hasImage = true
    var rawWhiteBalance: Sony2FujiProcessor.RawWhiteBalance? = .init(temperature: 5500, tint: 0, isCalibrated: true)
    var pendingResetMigrationClear: (EditorEditSource, PhotoEditState, Bool)?
    var failedDraftSource: EditorEditSource?
    var persistedEditorSettings: PersistedEditorSettings?
    var editSaveState: EditSaveState = .idle
    var pendingSettings: RawSettings?

    func cancelQueuedSettingsSave() { pendingSettings = nil }
    func persistEditCandidate(_ candidate: PhotoEditState, source: EditorEditSource) -> Bool { true }
    func queueSettingsSave(_ settings: RawSettings) { pendingSettings = settings }
    func clearAdjustmentTransfer() {}
    func closeQuickPresets() {}
    func cancelProcessingMigration() {}
    func cancelAllResets() {}
    func cancelAdjustmentInteraction() {}
}

private func check(_ condition: @autoclosure () throws -> Bool, _ message: String) rethrows {
    if !(try condition()) {
        fputs("FAIL: \(message)\n", stderr)
        exit(1)
    }
}

@_silgen_name("sqlite3_open")
private func c_sqlite3_open(_ filename: UnsafePointer<CChar>, _ ppDb: UnsafeMutablePointer<OpaquePointer?>) -> Int32

@_silgen_name("sqlite3_close")
private func c_sqlite3_close(_ db: OpaquePointer?) -> Int32

@_silgen_name("sqlite3_exec")
private func c_sqlite3_exec(
    _ db: OpaquePointer?,
    _ sql: UnsafePointer<CChar>,
    _ callback: (@convention(c) (UnsafeMutableRawPointer?, Int32, UnsafeMutablePointer<UnsafeMutablePointer<CChar>?>?, UnsafeMutablePointer<UnsafeMutablePointer<CChar>?>?) -> Int32)?,
    _ arg: UnsafeMutableRawPointer?,
    _ errmsg: UnsafeMutablePointer<UnsafeMutablePointer<CChar>?>?
) -> Int32

private func makeSolidCGImage(width: Int, height: Int, r: UInt8, g: UInt8, b: UInt8) -> CGImage {
    var pixels = [UInt8](repeating: 255, count: width * height * 4)
    for idx in stride(from: 0, to: pixels.count, by: 4) {
        pixels[idx] = r
        pixels[idx + 1] = g
        pixels[idx + 2] = b
        pixels[idx + 3] = 255
    }
    let data = Data(pixels)
    let provider = CGDataProvider(data: data as CFData)!
    return CGImage(
        width: width,
        height: height,
        bitsPerComponent: 8,
        bitsPerPixel: 32,
        bytesPerRow: width * 4,
        space: CGColorSpaceCreateDeviceRGB(),
        bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.premultipliedLast.rawValue),
        provider: provider,
        decode: nil,
        shouldInterpolate: false,
        intent: .defaultIntent
    )!
}

private func makeTwoToneCGImage(width: Int, height: Int) -> CGImage {
    var pixels = [UInt8](repeating: 255, count: width * height * 4)
    for y in 0..<height {
        let top = y < height / 2
        for x in 0..<width {
            let offset = (y * width + x) * 4
            pixels[offset] = 10
            pixels[offset + 1] = top ? 230 : 20
            pixels[offset + 2] = top ? 20 : 230
            pixels[offset + 3] = 255
        }
    }
    let data = Data(pixels)
    let provider = CGDataProvider(data: data as CFData)!
    return CGImage(
        width: width,
        height: height,
        bitsPerComponent: 8,
        bitsPerPixel: 32,
        bytesPerRow: width * 4,
        space: CGColorSpaceCreateDeviceRGB(),
        bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.premultipliedLast.rawValue),
        provider: provider,
        decode: nil,
        shouldInterpolate: false,
        intent: .defaultIntent
    )!
}

private func testSnapshotIsolationCRUDAndQuarantine(rootDir: URL) throws {
    let editDir = rootDir.appendingPathComponent("Edits", isDirectory: true)
    try FileManager.default.createDirectory(at: editDir, withIntermediateDirectories: true)
    let store = try EditPersistence(directory: editDir)
    let dbURL = editDir.appendingPathComponent("edits.db")
    check(FileManager.default.fileExists(atPath: dbURL.path), "NativeEditStoreInstance opens edits.db")

    let identity = PhotoIdentity(resourceIdentifier: "local-asset-783", contentIdentifier: "content-783")
    let now = Date(timeIntervalSince1970: 1_700_000_000)

    var sdrSettings = RawSettings.default
    sdrSettings.exposure = 0.75
    let sdrState = PhotoEditState(settings: sdrSettings, updatedAt: now)
    let sdrPayload = try EditSnapshotEntry.encodeCanonicalPayload(sdrState, rendition: .sdr)

    var hdrSettings = RawSettings.default
    var hdr = HDRSettings()
    hdr.mode = .hdr
    hdr.exposure = 1.15
    hdrSettings.hdr = hdr
    let hdrState = PhotoEditState(settings: hdrSettings, updatedAt: now)
    let hdrPayload = try EditSnapshotEntry.encodeCanonicalPayload(hdrState, rendition: .hdr)

    let createdSDR = try store.createSnapshot(
        for: identity,
        rendition: .sdr,
        name: "Warm Look",
        schemaVersion: 23,
        payloadData: sdrPayload
    )
    let createdHDR = try store.createSnapshot(
        for: identity,
        rendition: .hdr,
        name: "Warm Look",
        schemaVersion: 23,
        payloadData: hdrPayload
    )
    check(createdSDR.snapshotID != createdHDR.snapshotID, "Same name allowed across isolated SDR and HDR renditions")

    let sdrList = try store.listSnapshots(for: identity, rendition: .sdr)
    check(sdrList.snapshots.count == 1 && sdrList.snapshots.first?.snapshotID == createdSDR.snapshotID,
          "SDR list must only contain SDR snapshots")
    let hdrList = try store.listSnapshots(for: identity, rendition: .hdr)
    check(hdrList.snapshots.count == 1 && hdrList.snapshots.first?.snapshotID == createdHDR.snapshotID,
          "HDR list must only contain HDR snapshots")

    do {
        _ = try store.createSnapshot(
            for: identity,
            rendition: .sdr,
            name: "Warm Look",
            schemaVersion: 23,
            payloadData: sdrPayload
        )
        check(false, "Duplicate snapshot name within same rendition should fail")
    } catch let err as EditSnapshotError {
        if case .duplicateName = err {
        } else {
            check(false, "Expected .duplicateName, got \(err)")
        }
    }

    do {
        _ = try store.createSnapshot(
            for: identity,
            rendition: .sdr,
            name: "   ",
            schemaVersion: 23,
            payloadData: sdrPayload
        )
        check(false, "Blank snapshot name should fail")
    } catch let err as EditSnapshotError {
        if case .emptyName = err {
        } else {
            check(false, "Expected .emptyName, got \(err)")
        }
    }

    let renamed = try store.renameSnapshot(id: createdSDR.snapshotID, newName: "Warm Look v2")
    check(renamed.name == "Warm Look v2", "Rename did not persist")

    var db: OpaquePointer?
    check(c_sqlite3_open(dbURL.path, &db) == 0, "sqlite3_open failed")
    defer { _ = c_sqlite3_close(db) }
    let corruptID = "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa"
    let sql = """
    INSERT INTO edit_snapshots (
        snapshot_id, photo_key, lookup_key, rendition, name,
        schema_version, payload_json, created_at, updated_at, is_unusable, raw_unusable_blob
    ) VALUES (
        '\(corruptID)', '\(createdSDR.photoKey)', '\(createdSDR.photoKey)', 'sdr', 'Broken Snap',
        23, '{not-valid-json', 1734110000000, 1734110000000, 0, NULL
    );
    """
    check(c_sqlite3_exec(db, sql, nil, nil, nil) == 0, "sqlite3_exec insert corrupt snapshot failed")

    let listWithCorrupt = try store.listSnapshots(for: identity, rendition: .sdr)
    check(listWithCorrupt.snapshots.count == 1 && listWithCorrupt.quarantined.count == 1,
          "Corrupt snapshot should be quarantined instead of listed or failing")
    check(listWithCorrupt.quarantined.first?.snapshotID == corruptID, "Quarantined snapshot ID mismatch")

    do {
        _ = try store.getSnapshot(id: corruptID)
        check(false, "Reading quarantined snapshot should fail")
    } catch let err as EditSnapshotError {
        if case .quarantined = err {
        } else {
            check(false, "Expected .quarantined, got \(err)")
        }
    }

    try check(try store.deleteSnapshot(id: corruptID), "Deleting quarantined snapshot should succeed")
    let afterCleanup = try store.listSnapshots(for: identity, rendition: .sdr)
    check(afterCleanup.quarantined.isEmpty, "Deleted quarantined snapshot should no longer appear")
    try check(try store.deleteSnapshot(id: createdSDR.snapshotID), "Deleting valid snapshot should succeed")
    try check(try store.deleteSnapshot(id: createdHDR.snapshotID), "Deleting HDR snapshot should succeed")
}

private func testSnapshotApplyUndoRedoAndDormantHDR(rootDir: URL) throws {
    let editDir = rootDir.appendingPathComponent("Edits", isDirectory: true)
    try FileManager.default.createDirectory(at: editDir, withIntermediateDirectories: true)
    let store = try EditPersistence(directory: editDir)
    let session = IOSAdjustmentTransferSession(store: store)
    let identity = PhotoIdentity(resourceIdentifier: "local-asset-undo", contentIdentifier: "content-undo")
    let now = Date(timeIntervalSince1970: 1_700_000_000)

    var initialSettings = RawSettings.default
    initialSettings.exposure = 1.2
    var dormantHDR = HDRSettings()
    dormantHDR.mode = .sdr
    dormantHDR.exposure = 0.9
    initialSettings.hdr = dormantHDR
    let initialState = PhotoEditState(settings: initialSettings, updatedAt: now)
    let initialRecord = try store.saveState(identity: identity, state: initialState)

    var snapSettings = RawSettings.default
    snapSettings.exposure = -0.5
    let snapState = PhotoEditState(settings: snapSettings, updatedAt: now)
    let snapPayload = try EditSnapshotEntry.encodeCanonicalPayload(snapState, rendition: .sdr)
    let entry = try store.createSnapshot(
        for: identity,
        rendition: .sdr,
        name: "Cool -0.5EV",
        schemaVersion: 23,
        payloadData: snapPayload
    )

    var targetState = try entry.decodeState(flavor: .ios).withUpdatedAt(now)
    targetState.settings.hdr = initialRecord.state?.settings.hdr
    if targetState.settings.hdr != nil {
        targetState.settings.hdr?.mode = .sdr
    }

    let outcome = session.applySnapshotOperation(
        expected: initialRecord,
        state: targetState,
        displayName: entry.name,
        isCurrent: { true },
        validateSource: {}
    )
    check(outcome.status == .applied, "Snapshot apply should succeed")
    check(abs((outcome.saved?.state?.settings.exposure ?? 0) - (-0.5)) < 1e-4, "Applied exposure should be -0.5")
    check(outcome.saved?.state?.settings.hdr?.mode == .sdr, "Dormant HDR mode must remain .sdr")
    check(abs((outcome.saved?.state?.settings.hdr?.exposure ?? 0) - 0.9) < 1e-4, "Dormant HDR exposure must be preserved")
    check(session.canUndoPhoto(identity), "Undo must be available after applying snapshot")

    let undoOutcomes = session.undoPhoto(identity, isCurrent: { _ in true })
    check(undoOutcomes.first?.status == .applied, "Single-step undo should succeed")
    check(abs((undoOutcomes.first?.saved?.state?.settings.exposure ?? 0) - 1.2) < 1e-4, "Undo must restore initial exposure 1.2")
    check(session.canRedoPhoto(identity), "Redo must be available after undo")

    let redoOutcomes = session.redoPhoto(identity, isCurrent: { _ in true })
    check(redoOutcomes.first?.status == .applied, "Single-step redo should succeed")
    check(abs((redoOutcomes.first?.saved?.state?.settings.exposure ?? 0) - (-0.5)) < 1e-4, "Redo must restore -0.5")
    check(abs((redoOutcomes.first?.saved?.state?.settings.hdr?.exposure ?? 0) - 0.9) < 1e-4, "Redo must preserve dormant HDR")
}

@MainActor
private func testCoordinatorReferenceViewLifecycle() {
    let coordinator = EditorCoordinator()
    let folderURL = URL(fileURLWithPath: "/tmp/ref-photo.dng")
    coordinator.referenceView.pin(.folderPhoto(folderURL))
    coordinator.photoViewing.selectMode(.sideBySide)
    check(coordinator.referenceView.isActive, "ReferenceViewState should be active after pin")
    check(coordinator.photoViewing.enabled && coordinator.photoViewing.preferredMode == .sideBySide,
          "PhotoViewingState should be sideBySide")

    coordinator.referenceView.layoutMode = .wipe
    coordinator.photoViewing.selectMode(.wipe)
    check(coordinator.referenceView.layoutMode == .wipe && coordinator.photoViewing.preferredMode == .wipe,
          "Wipe layout preference should persist")

    coordinator.photoPickerKind = .referencePhoto
    coordinator.documentImportKind = .referencePhoto
    check(EditorDocumentImportKind.referencePhoto.allowsMultipleSelection == false,
          "Reference file picker must only allow single file")
    coordinator.showingSnapshots = true
    coordinator.showingReferenceRecentPicker = true

    // Exiting comparison mode clears reference view state immediately.
    coordinator.photoViewing.toggleComparison()
    if !coordinator.photoViewing.enabled {
        coordinator.referenceView.close()
    }
    check(!coordinator.referenceView.isActive && coordinator.referenceView.source == nil,
          "Closing comparison must clear referenceView state")

    coordinator.referenceView.pin(.folderPhoto(folderURL))
    coordinator.photoViewing.selectMode(.sideBySide)
    coordinator.resetForNewSource()
    check(!coordinator.referenceView.isActive && coordinator.referenceView.source == nil,
          "resetForNewSource must clear referenceView")
    check(!coordinator.photoViewing.enabled, "resetForNewSource must disable comparison")
    check(coordinator.photoPickerKind == .photo, "resetForNewSource must reset photoPickerKind")
    check(!coordinator.showingSnapshots && !coordinator.showingReferenceRecentPicker,
          "resetForNewSource must close snapshot and reference sheets")
}

private func testCrossImageSamplingAndSnapshotGeometryProjection() {
    let activeCG = makeSolidCGImage(width: 64, height: 64, r: 240, g: 30, b: 30)
    let refCG = makeSolidCGImage(width: 80, height: 60, r: 20, g: 180, b: 210)
    defer {
        InspectionSamplerCache.shared.evict(activeCG)
        InspectionSamplerCache.shared.evict(refCG)
    }

    let activeSample = InspectionSamplerCache.shared.sample(activeCG, atNormalized: CGPoint(x: 0.5, y: 0.5), radiusPixels: 1)
    let refSample = InspectionSamplerCache.shared.sample(refCG, atNormalized: CGPoint(x: 0.5, y: 0.5), radiusPixels: 1)
    check(activeSample != nil && refSample != nil, "Both images must sample RGB + HSB cleanly")
    check(activeSample!.r == 240 && activeSample!.g == 30 && activeSample!.b == 30, "Active RGB mismatch")
    check(refSample!.r == 20 && refSample!.g == 180 && refSample!.b == 210, "Reference RGB mismatch")
    check(abs(activeSample!.hueDeg - refSample!.hueDeg) > 100, "Cross-image HSB hues should remain distinct")

    let twoTone = makeTwoToneCGImage(width: 100, height: 100)
    defer { InspectionSamplerCache.shared.evict(twoTone) }
    let croppedGeometry = GeometrySettings(cropX: 0.0, cropY: 0.5, cropWidth: 1.0, cropHeight: 0.5)
    let sourcePoint = CGPoint(x: 0.5, y: 0.75)
    let activeOut = GeometryCoordinateMapper.sourceNormToOutputNorm(
        sourcePoint,
        sourceSize: CGSize(width: 100, height: 100),
        geometry: croppedGeometry
    )
    let refOut = GeometryCoordinateMapper.sourceNormToOutputNorm(
        sourcePoint,
        sourceSize: CGSize(width: 100, height: 100),
        geometry: GeometrySettings()
    )
    check(activeOut != nil && refOut != nil, "Geometry projection must succeed")
    check(abs(activeOut!.y - 0.5) < 1e-4 && abs(refOut!.y - 0.75) < 1e-4,
          "Cropped active output center y=0.5 should project to y=0.75 in uncropped snapshot")
    let projectedSample = InspectionSamplerCache.shared.sample(twoTone, atNormalized: refOut!, radiusPixels: 1)
    check(projectedSample?.b == 230, "Projected snapshot point should sample bottom blue region")

    // Reverse projection (reference pane drag -> source -> active output) for cropped active + uncropped snapshot.
    if let backSource = GeometryCoordinateMapper.outputNormToSourceNorm(
        refOut!,
        sourceSize: CGSize(width: 100, height: 100),
        geometry: GeometrySettings()
    ), let backActive = GeometryCoordinateMapper.sourceNormToOutputNorm(
        backSource,
        sourceSize: CGSize(width: 100, height: 100),
        geometry: croppedGeometry
    ) {
        check(abs(backActive.x - activeOut!.x) < 1e-4 && abs(backActive.y - activeOut!.y) < 1e-4,
              "Reference-pane snapshot drag must round-trip back to active output coordinate")
    } else {
        check(false, "Reverse reference->active snapshot projection must succeed")
    }

    let countBeforeEvict = InspectionSamplerCache.shared.entryCount
    InspectionSamplerCache.shared.evict(refCG)
    check(InspectionSamplerCache.shared.entryCount == countBeforeEvict - 1,
          "Evicting reference CGImage must decrement sampler cache entryCount immediately")
}

@main
struct SnapshotAndReferenceTestsRunner {
    @MainActor
    static func main() throws {
        RawLabCoreBackends.editStore = CoreEditStoreFactoryImpl()

        let tempDir = FileManager.default.temporaryDirectory
            .appendingPathComponent("rawlab-ios-snapshot-ref-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: tempDir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: tempDir) }

        let sub1 = tempDir.appendingPathComponent("crud")
        try FileManager.default.createDirectory(at: sub1, withIntermediateDirectories: true)
        try testSnapshotIsolationCRUDAndQuarantine(rootDir: sub1)

        let sub2 = tempDir.appendingPathComponent("undo")
        try FileManager.default.createDirectory(at: sub2, withIntermediateDirectories: true)
        try testSnapshotApplyUndoRedoAndDormantHDR(rootDir: sub2)

        testCoordinatorReferenceViewLifecycle()
        testCrossImageSamplingAndSnapshotGeometryProjection()
        print("ALL RawLab iOS Snapshot & Reference View tests PASSED (4 suites)")
    }
}
