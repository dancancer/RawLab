import RawLabKit
import RawLabNative
import AppKit
import CoreGraphics
import Foundation
import ImageIO
import UniformTypeIdentifiers

private func check(_ condition: @autoclosure () throws -> Bool, _ label: String) throws {
    guard try condition() else {
        throw NSError(domain: "SnapshotAndReferenceTests", code: 1, userInfo: [NSLocalizedDescriptionKey: label])
    }
    print("PASS: \(label)")
}

private func waitUntil(_ label: String, timeout: TimeInterval = 30, until condition: () -> Bool) throws {
    let deadline = Date().addingTimeInterval(timeout)
    while Date() < deadline {
        if condition() {
            print("PASS: \(label)")
            return
        }
        RunLoop.main.run(until: Date().addingTimeInterval(0.02))
    }
    throw NSError(domain: "SnapshotAndReferenceTests", code: 2, userInfo: [NSLocalizedDescriptionKey: "timeout: \(label)"])
}

private func makeSolidPNG(url: URL, width: Int, height: Int, rgb: (UInt8, UInt8, UInt8)) throws {
    var data = Data(count: width * height * 4)
    data.withUnsafeMutableBytes { raw in
        let ptr = raw.baseAddress!.assumingMemoryBound(to: UInt8.self)
        for idx in 0..<(width * height) {
            let off = idx * 4
            ptr[off] = rgb.0
            ptr[off + 1] = rgb.1
            ptr[off + 2] = rgb.2
            ptr[off + 3] = 255
        }
    }
    let space = CGColorSpace(name: CGColorSpace.sRGB)!
    let info = CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue)
    let img = CGImage(
        width: width,
        height: height,
        bitsPerComponent: 8,
        bitsPerPixel: 32,
        bytesPerRow: width * 4,
        space: space,
        bitmapInfo: info,
        provider: CGDataProvider(data: data as CFData)!,
        decode: nil,
        shouldInterpolate: false,
        intent: .defaultIntent
    )!
    guard let dest = CGImageDestinationCreateWithURL(url as CFURL, UTType.png.identifier as CFString, 1, nil) else {
        throw NSError(domain: "SnapshotAndReferenceTests", code: 3, userInfo: [NSLocalizedDescriptionKey: "CGImageDestinationCreateWithURL failed"])
    }
    CGImageDestinationAddImage(dest, img, nil)
    guard CGImageDestinationFinalize(dest) else {
        throw NSError(domain: "SnapshotAndReferenceTests", code: 4, userInfo: [NSLocalizedDescriptionKey: "CGImageDestinationFinalize failed"])
    }
}

private func runSQLite(_ dbPath: String, sql: String) throws -> String {
    let proc = Process()
    proc.executableURL = URL(fileURLWithPath: "/usr/bin/sqlite3")
    proc.arguments = [dbPath, sql]
    let outPipe = Pipe()
    let errPipe = Pipe()
    proc.standardOutput = outPipe
    proc.standardError = errPipe
    try proc.run()
    proc.waitUntilExit()
    let stdout = String(decoding: outPipe.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
    let stderr = String(decoding: errPipe.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
    if proc.terminationStatus != 0 {
        throw NSError(
            domain: "SnapshotAndReferenceTests.sqlite3",
            code: Int(proc.terminationStatus),
            userInfo: [NSLocalizedDescriptionKey: "sqlite3 failed: \(stderr)"]
        )
    }
    return stdout.trimmingCharacters(in: .whitespacesAndNewlines)
}

@main
struct SnapshotAndReferenceTests {
    static func testNativeSQLiteSnapshotRoundTripAndQuarantine(root: URL) throws {
        RawLabNativeBootstrap.registerAll()
        let editDir = root.appendingPathComponent("native-sqlite/Edits", isDirectory: true)
        try FileManager.default.createDirectory(at: editDir, withIntermediateDirectories: true)

        let persistence = try MacEditPersistence(directory: editDir)
        let dbPath = editDir.appendingPathComponent("edits.db").path
        try check(FileManager.default.fileExists(atPath: dbPath), "NativeEditStoreInstance opens edits.db")

        let photoKey = root.appendingPathComponent("native-photo.dng").path
        var sdrSettings = Adjustments()
        sdrSettings.exposure = 0.85
        sdrSettings.contrast = 1.15
        let sdrState = MacPhotoEditState(settings: sdrSettings, filmID: "CLASSIC_CHROME")
        let sdrPayload = try EditSnapshotEntry.encodeCanonicalPayload(sdrState, rendition: .sdr)

        var hdrSettings = Adjustments()
        hdrSettings.exposure = 0.1
        var hdr = HDRSettings()
        hdr.mode = .hdr
        hdr.exposure = 1.25
        hdrSettings.hdr = hdr
        let hdrState = MacPhotoEditState(settings: hdrSettings, filmID: "")
        let hdrPayload = try EditSnapshotEntry.encodeCanonicalPayload(hdrState, rendition: .hdr)

        // Create SDR and HDR snapshots with same name
        let createdSDR = try persistence.createSnapshot(for: photoKey, rendition: .sdr, name: "Warm Look", payloadData: sdrPayload)
        let createdHDR = try persistence.createSnapshot(for: photoKey, rendition: .hdr, name: "Warm Look", payloadData: hdrPayload)
        try check(createdSDR.snapshotID != createdHDR.snapshotID, "Native SQLite allows same snapshot name across SDR and HDR")

        // List & Get
        let listedSDR = try persistence.listSnapshots(for: photoKey, rendition: .sdr)
        let listedHDR = try persistence.listSnapshots(for: photoKey, rendition: .hdr)
        try check(listedSDR.snapshots.map(\.snapshotID) == [createdSDR.snapshotID], "listSnapshots(sdr) returns SDR only")
        try check(listedHDR.snapshots.map(\.snapshotID) == [createdHDR.snapshotID], "listSnapshots(hdr) returns HDR only")

        let fetched = try persistence.getSnapshot(id: createdSDR.snapshotID)
        try check(fetched?.name == "Warm Look" && fetched?.decodeState(flavor: .mac).settings.exposure == 0.85,
                  "getSnapshot returns exact canonical payload")

        // Rename
        let renamed = try persistence.renameSnapshot(id: createdSDR.snapshotID, newName: "Warm Look v2")
        try check(renamed.name == "Warm Look v2", "renameSnapshot updates name")

        // Inject corrupt row directly into edit_snapshots to test lazy quarantine isolation
        let corruptID = "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa"
        let lookupKey = photoKey
        _ = try runSQLite(
            dbPath,
            sql: """
            INSERT INTO edit_snapshots (
                snapshot_id, photo_key, lookup_key, rendition, name,
                schema_version, payload_json, created_at, updated_at, is_unusable, raw_unusable_blob
            ) VALUES (
                '\(corruptID)', '\(photoKey)', '\(lookupKey)', 'sdr', 'Corrupt Snapshot',
                23, '{not-valid-json', 1734110000000, 1734110000000, 0, NULL
            );
            """
        )

        let notifyPath = ExternalStoreFileWatcher.canonicalTargetPath(for: editDir.appendingPathComponent(".edits.notify"))
        let listWithQuarantine = try persistence.listSnapshots(for: photoKey, rendition: .sdr)
        try check(listWithQuarantine.snapshots.map(\.snapshotID) == [createdSDR.snapshotID],
                  "Quarantined row does not drop healthy snapshots")
        try check(listWithQuarantine.quarantined.map(\.snapshotID) == [corruptID],
                  "Corrupt snapshot row is isolated into quarantined[]")
        try check(persistence.isSelfWrite(changedPath: notifyPath),
                  "Lazy quarantine during native listSnapshots records self-write fingerprint")
        let isUnusableFlag = try runSQLite(dbPath, sql: "SELECT is_unusable FROM edit_snapshots WHERE snapshot_id='\(corruptID)';")
        try check(isUnusableFlag == "1", "Lazy quarantine persists is_unusable=1 in edits.db")

        do {
            _ = try persistence.getSnapshot(id: corruptID)
            try check(false, "getSnapshot on quarantined row must throw")
        } catch let error as EditSnapshotError {
            if case .quarantined = error {
                print("PASS: getSnapshot on quarantined row throws EditSnapshotError.quarantined")
            } else {
                try check(false, "Unexpected EditSnapshotError on quarantined getSnapshot: \(error)")
            }
        }

        // Delete quarantined & healthy snapshots
        try check(try persistence.deleteSnapshot(id: corruptID), "deleteSnapshot cleans up quarantined row")
        try check(try persistence.deleteSnapshot(id: createdSDR.snapshotID), "deleteSnapshot removes healthy SDR row")
        try check(try persistence.deleteSnapshot(id: createdHDR.snapshotID), "deleteSnapshot removes healthy HDR row")
        let afterDelete = try persistence.listSnapshots(for: photoKey, rendition: .sdr)
        try check(afterDelete.snapshots.isEmpty && afterDelete.quarantined.isEmpty, "All snapshots cleaned up")
    }

    static func testEditorModelSnapshotsSDRHDRAndTwentyCycles(root: URL, dngFixture: URL) throws {
        let dir = root.appendingPathComponent("editor-snapshots", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let photoURL = dir.appendingPathComponent("bayer.dng")
        try FileManager.default.copyItem(at: dngFixture, to: photoURL)

        let model = EditorModel(
            lookDirectory: dir.appendingPathComponent("looks"),
            editDirectory: dir.appendingPathComponent("Edits"),
            batchDirectory: dir.appendingPathComponent("batch")
        )
        model.films = []
        model.updatePreviewLongEdge(512)
        model.open(photoURL)
        try waitUntil("EditorModel opens Bayer DNG") { !model.busy && model.result != nil && model.error == nil }

        // 1. Seed dormant HDR settings, switch back to SDR, and verify SDR snapshot apply preserves dormant HDR!
        model.setHDREditing(true)
        try waitUntil("Enter HDR mode") { !model.importing && !model.busy && model.canExport && model.settings.isHDREditing && model.result != nil }
        model.settings.set(.exposure, to: 1.375)
        try waitUntil("HDR exposure edit settles") { !model.busy && model.canExport && abs((model.settings.hdr?.exposure ?? 0) - 1.375) < 1e-6 }
        try check(model.saveEdits(), "Save HDR exposure before creating HDR snapshot")
        let hdrSnap = model.createEditSnapshot(name: "HDR Bright")
        try check(hdrSnap != nil && hdrSnap?.rendition == .hdr, "Created HDR snapshot")

        model.setHDREditing(false)
        try waitUntil("Return to SDR mode") { !model.importing && !model.busy && model.canExport && !model.settings.isHDREditing && model.result != nil }
        try check(model.editSnapshots.isEmpty, "SDR snapshot list excludes HDR snapshot 'HDR Bright'")

        // Create baseline SDR snapshot, mutate SDR exposure, create second SDR snapshot, then apply first SDR snapshot
        model.settings.exposure = 0.25
        try waitUntil("SDR baseline exposure settles") { !model.busy && model.canExport }
        try check(model.saveEdits(), "Save SDR baseline")
        let sdrSnapA = try XCTUnwrapLocal(model.createEditSnapshot(name: "SDR Cool"), "Create SDR snapshot A")
        model.settings.exposure = 1.15
        try waitUntil("SDR warm exposure settles") { !model.busy && model.canExport }
        try check(model.saveEdits(), "Save SDR edited state")
        let sdrSnapB = try XCTUnwrapLocal(model.createEditSnapshot(name: "SDR Warm"), "Create SDR snapshot B")

        try check(model.applyEditSnapshot(sdrSnapA), "Apply SDR snapshot A")
        try waitUntil("SDR snapshot A render settles") { !model.busy && model.canExport && abs(model.settings.exposure - 0.25) < 1e-6 }
        let savedRecordAfterSDRApply = try model.editStore?.readState(for: photoURL)
        try check(
            abs((savedRecordAfterSDRApply?.state?.settings.hdr?.exposure ?? -99) - 1.375) < 1e-6,
            "Applying SDR snapshot preserves dormant HDR exposure (1.375)"
        )
        try check(savedRecordAfterSDRApply?.state?.settings.hdr?.mode == .sdr, "Dormant HDR stays in .sdr mode while editing SDR")

        // Rename & delete in SDR does not touch HDR snapshot
        let renamedB = model.renameEditSnapshot(sdrSnapB, to: "SDR Warm Renamed")
        try check(renamedB?.name == "SDR Warm Renamed", "Rename SDR snapshot succeeds")
        try check(model.deleteEditSnapshot(sdrSnapB), "Delete SDR snapshot succeeds")

        model.setHDREditing(true)
        try waitUntil("Re-enter HDR mode") { !model.importing && !model.busy && model.canExport && model.settings.isHDREditing && model.result != nil }
        try check(model.editSnapshots.map(\.name) == ["HDR Bright"], "HDR snapshot list remained untouched across SDR CRUD/apply")
        try check(abs((model.settings.hdr?.exposure ?? -99) - 1.375) < 1e-6, "Dormant HDR exposure survived SDR snapshot apply intact")

        // Return to SDR for 20 consecutive create/apply/undo/redo cycles
        model.setHDREditing(false)
        try waitUntil("Back to SDR for 20 cycles") { !model.importing && !model.busy && model.canExport && !model.settings.isHDREditing && model.result != nil }

        var expectedSnapshots: [EditSnapshotEntry] = []
        for idx in 1...20 {
            let exp = Double(idx) * 0.05
            model.settings.exposure = exp
            model.settings.contrast = 1.0 + Double(idx) * 0.01
            try waitUntil("Settle Cycle-\(idx) before create") { !model.busy && model.canExport }
            let snap = try XCTUnwrapLocal(model.createEditSnapshot(name: "Cycle-\(idx)"), "Create snapshot Cycle-\(idx)")
            expectedSnapshots.append(snap)
        }
        try check(model.editSnapshots.count >= 20, "All 20 snapshots persisted")

        for idx in 1...20 {
            let previousExposure = model.settings.exposure
            let previousContrast = model.settings.contrast
            let target = expectedSnapshots[idx - 1] // Cycle-1..20, starting from Cycle-20 so every apply mutates state
            let targetExposure = Double(idx) * 0.05
            let priorHistoryCount = model.adjustmentSession?.transactions.count ?? 0

            try check(model.applyEditSnapshot(target), "Cycle \(idx): applyEditSnapshot succeeds")
            try waitUntil("Cycle \(idx): snapshot apply settles") {
                !model.busy && abs(model.settings.exposure - targetExposure) < 1e-6
            }
            try check(
                (model.adjustmentSession?.transactions.count ?? -1) == priorHistoryCount + 1,
                "Cycle \(idx): applyEditSnapshot adds exactly 1 undo transaction"
            )
            try check(model.canUndoAdjustment, "Cycle \(idx): canUndoAdjustment is true")

            model.undoAdjustment()
            try waitUntil("Cycle \(idx): single-step undo settles") {
                !model.busy && abs(model.settings.exposure - previousExposure) < 1e-6 &&
                abs(model.settings.contrast - previousContrast) < 1e-6
            }
            try check(model.canRedoAdjustment, "Cycle \(idx): canRedoAdjustment is true")

            model.redoAdjustment()
            try waitUntil("Cycle \(idx): single-step redo settles") {
                !model.busy && abs(model.settings.exposure - targetExposure) < 1e-6
            }
        }
    }

    static func testReferenceViewReadOnlyProbesDualHistogramsAndCacheLifecycle(root: URL, dngFixture: URL) throws {
        let dir = root.appendingPathComponent("reference-view", isDirectory: true)
        let folder = dir.appendingPathComponent("folder", isDirectory: true)
        let externalDir = dir.appendingPathComponent("external", isDirectory: true)
        let editDir = dir.appendingPathComponent("Edits", isDirectory: true)
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: externalDir, withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: editDir, withIntermediateDirectories: true)

        let activePhoto = folder.appendingPathComponent("active.dng")
        try FileManager.default.copyItem(at: dngFixture, to: activePhoto)

        let folderPeerPhoto = folder.appendingPathComponent("peer_green.png")
        try makeSolidPNG(url: folderPeerPhoto, width: 32, height: 24, rgb: (40, 210, 80))

        // Seed a v2 (c5) edit record for folderPeerPhoto to prove Reference View reads it read-only
        // without triggering commitProcessingMigration or mutating edit_records.
        RawLabNativeBootstrap.registerAll()
        let seedStore = try MacEditPersistence(directory: editDir)
        var peerV2Settings = Adjustments()
        peerV2Settings.processing = .c5
        peerV2Settings.exposure = 0.35
        let peerIdentity = try OriginalFileIdentity(folderPeerPhoto)
        _ = try seedStore.saveState(identity: peerIdentity, state: MacPhotoEditState(settings: peerV2Settings, filmID: ""))

        let externalPhoto = externalDir.appendingPathComponent("external_blue.png")
        try makeSolidPNG(url: externalPhoto, width: 40, height: 20, rgb: (35, 115, 235))

        let secondFolderPhoto = folder.appendingPathComponent("second_red.png")
        try makeSolidPNG(url: secondFolderPhoto, width: 24, height: 24, rgb: (225, 60, 45))

        let model = EditorModel(
            lookDirectory: dir.appendingPathComponent("looks"),
            editDirectory: editDir,
            batchDirectory: dir.appendingPathComponent("batch")
        )
        model.films = []
        model.updatePreviewLongEdge(512)
        model.open(activePhoto)
        try waitUntil("Open active DNG for Reference View") { !model.busy && model.result != nil && model.error == nil }

        let dbPath = editDir.appendingPathComponent("edits.db").path
        let peerPathKey = folderPeerPhoto.resolvingSymlinksInPath().standardizedFileURL.path
        let peerRowBefore = try runSQLite(
            dbPath,
            sql: "SELECT updated_at_ms || '|' || canonical_state_json FROM edit_records WHERE photo_key = '\(peerPathKey)';"
        )
        func dbCounts() throws -> (edits: String, migrations: String, snapshots: String) {
            let edits = try runSQLite(dbPath, sql: "SELECT count(*) FROM edit_records WHERE photo_key != '\(activePhoto.resolvingSymlinksInPath().standardizedFileURL.path)';")
            let migs = try runSQLite(dbPath, sql: "SELECT count(*) FROM processing_migrations WHERE photo_key != '\(activePhoto.resolvingSymlinksInPath().standardizedFileURL.path)';")
            let snaps = try runSQLite(dbPath, sql: "SELECT count(*) FROM edit_snapshots;")
            return (edits, migs, snaps)
        }

        // 1. Pin folder peer photo -> renders referenceFrame, dual histograms, zero DB writes
        var viewing = MacViewingState()
        let beforePinCounts = try dbCounts()
        model.pinFolderReferencePhoto(folderPeerPhoto, edge: 256)
        viewing.selectReference(.folderPhoto(folderPeerPhoto), mode: .sideBySide)
        try waitUntil("Folder peer reference renders") { !model.referenceLoading && model.referenceFrame != nil && model.referenceError == nil }
        let afterFolderPinCounts = try dbCounts()
        let peerRowAfter = try runSQLite(
            dbPath,
            sql: "SELECT updated_at_ms || '|' || canonical_state_json FROM edit_records WHERE photo_key = '\(peerPathKey)';"
        )
        try check(
            afterFolderPinCounts == beforePinCounts && peerRowAfter == peerRowBefore,
            "Pinning folder reference photo writes zero rows to edit_records/processing_migrations/edit_snapshots and leaves v2 record untouched"
        )
        try check(
            !(model.referenceFrame?.histogram.isEmpty ?? true) && !(model.result?.histogram.isEmpty ?? true),
            "Dual histograms populated for referenceFrame and active result"
        )

        // 2. Pin external read-only image -> renders referenceFrame, zero DB writes, cross-image RGB+HSB probes
        model.pinExternalReferenceImage(externalPhoto, edge: 256)
        viewing.selectReference(.externalImage(externalPhoto), mode: .wipe)
        try waitUntil("External reference image renders") { !model.referenceLoading && model.referenceFrame != nil && model.referenceError == nil }
        let afterExternalPinCounts = try dbCounts()
        try check(
            afterExternalPinCounts == beforePinCounts,
            "Opening external read-only reference image writes zero rows to edit_records/processing_migrations/edit_snapshots"
        )

        // Cross-photo RGB + HSB probe readouts via InspectionSamplerCache / lutools
        model.inspection.monitorEnabled = true
        model.updateInspectionHover(CGPoint(x: 0.5, y: 0.5))
        let refLive = try XCTUnwrapLocal(model.inspectionReferenceLiveSample(), "Cross-photo live reference sample available")
        let actLive = try XCTUnwrapLocal(model.inspectionLiveSample(showingBefore: false), "Active live sample available")
        try check(refLive.b > refLive.r && refLive.hueDeg > 190 && refLive.hueDeg < 240,
                  "External blue reference probe reports blue RGB + HSB via lutools (R=\(refLive.r) G=\(refLive.g) B=\(refLive.b) H=\(refLive.hueDeg))")
        try check(model.inspectionReferenceLuminanceCursor() != nil && model.inspectionLuminanceCursor(showingBefore: false) != nil,
                  "Dual histogram luminance cursors active in Reference View")
        _ = actLive

        // Cross-photo anchor mapping uses output-normalized [0, 1]^2 (and returns nil when active anchor is cropped out)
        model.inspection.clearAnchors()
        var cropSettings = model.settings
        cropSettings.setGeometrySettings(GeometrySettings(cropX: 0.5, cropY: 0.5, cropWidth: 0.5, cropHeight: 0.5))
        model.settings = cropSettings
        try waitUntil("Cropped active render settles") { !model.busy && model.result != nil }
        let insideAnchor = try XCTUnwrapLocal(model.pinInspectionAnchor(atOutputPoint: CGPoint(x: 0.4, y: 0.6)), "Pin anchor inside crop")
        let crossPhotoRefPt = model.inspectionReferenceDisplayPoint(for: insideAnchor)
        try check(
            crossPhotoRefPt != nil && abs((crossPhotoRefPt?.x ?? 0) - 0.4) < 1e-4 && abs((crossPhotoRefPt?.y ?? 0) - 0.6) < 1e-4,
            "Cross-photo reference anchor maps directly in output [0, 1]^2"
        )

        // Reset geometry & pin a second anchor near corner, then crop it out -> cross-photo ref point becomes nil
        var uncropped = model.settings
        uncropped.setGeometrySettings(GeometrySettings())
        model.settings = uncropped
        try waitUntil("Uncropped active render settles") { !model.busy && model.result != nil }
        let cornerAnchor = try XCTUnwrapLocal(model.pinInspectionAnchor(atOutputPoint: CGPoint(x: 0.05, y: 0.05)), "Pin corner anchor")
        var tightCrop = model.settings
        tightCrop.setGeometrySettings(GeometrySettings(cropX: 0.4, cropY: 0.4, cropWidth: 0.2, cropHeight: 0.2))
        model.settings = tightCrop
        try waitUntil("Tight crop settles") { !model.busy && model.result != nil }
        try check(model.inspectionDisplayPoint(for: cornerAnchor) == nil, "Active cropped-out anchor returns nil")
        try check(model.inspectionReferenceDisplayPoint(for: cornerAnchor) == nil,
                  "Cross-photo reference returns nil when active anchor is outside [0, 1]^2")

        // 3. Saved snapshot reference uses snapshot's own geometrySettings for anchor projection!
        uncropped = model.settings
        uncropped.setGeometrySettings(GeometrySettings())
        uncropped.exposure = -0.5
        model.settings = uncropped
        try waitUntil("Reset to uncropped for snapshot reference") { !model.busy && model.result != nil }
        let snapRef = try XCTUnwrapLocal(model.createEditSnapshot(name: "Uncropped Reference"), "Create uncropped snapshot")

        // Now crop active photo tightly, pin the uncropped snapshot as reference -> cornerAnchor IS visible on snapshot reference!
        model.settings = tightCrop
        try waitUntil("Tight crop active settles") { !model.busy && model.result != nil }
        model.pinSnapshotReference(snapRef, edge: 256)
        viewing.selectReference(.snapshot(id: snapRef.snapshotID, name: snapRef.name))
        try waitUntil("Saved snapshot reference renders") { !model.referenceLoading && model.referenceFrame != nil && model.referenceError == nil }
        let snapRefCornerPt = model.inspectionReferenceDisplayPoint(for: cornerAnchor)
        try check(
            snapRefCornerPt != nil && abs((snapRefCornerPt?.x ?? 0) - 0.05) < 1e-3 && abs((snapRefCornerPt?.y ?? 0) - 0.05) < 1e-3,
            "Same-photo snapshot reference projects anchor through snapshot's own geometrySettings even when cropped out of active photo"
        )

        // 4. Cache release invariants:
        // (a) reclaimPreviewCaches() immediately releases referenceFrame & referenceSource
        model.reclaimPreviewCaches()
        try check(model.referenceFrame == nil && model.referenceSource == nil && !model.referenceLoading,
                  "reclaimPreviewCaches() immediately releases referenceFrame and referenceSource")

        // (b) SDR->HDR and HDR->SDR mode toggles release referenceFrame & referenceSource
        model.pinExternalReferenceImage(externalPhoto, edge: 256)
        try waitUntil("Re-pin external reference before SDR->HDR toggle") { !model.referenceLoading && model.referenceFrame != nil && !model.busy && model.canExport }
        model.setHDREditing(true)
        try waitUntil("HDR toggle settles") { !model.importing && !model.busy && model.canExport && model.settings.isHDREditing }
        try check(model.referenceFrame == nil && model.referenceSource == nil,
                  "SDR->HDR mode toggle releases referenceFrame and referenceSource")

        model.pinExternalReferenceImage(externalPhoto, edge: 256)
        try waitUntil("Re-pin external reference before HDR->SDR toggle") { !model.referenceLoading && model.referenceFrame != nil && !model.busy && model.canExport }
        model.setHDREditing(false)
        try check(model.referenceFrame == nil && model.referenceSource == nil,
                  "HDR->SDR mode toggle immediately releases referenceFrame and referenceSource")
        try waitUntil("Return to SDR before photo switch test") { !model.importing && !model.busy && model.canExport && !model.settings.isHDREditing }
        model.pinExternalReferenceImage(externalPhoto, edge: 256)
        viewing.selectReference(.externalImage(externalPhoto))
        try waitUntil("Re-pin external reference before photo switch") { !model.referenceLoading && model.referenceFrame != nil }
        model.open(secondFolderPhoto)
        viewing.sourceChanged()
        try check(model.referenceFrame == nil && model.referenceSource == nil && !viewing.enabled && !viewing.compareSource.isReference,
                  "EditorModel.open (photo switch) immediately releases referenceFrame, referenceSource, and resets viewing state")
        try waitUntil("Second folder photo settles") { !model.busy && model.file == secondFolderPhoto && model.result != nil }
    }

    static func XCTUnwrapLocal<T>(_ value: T?, _ message: String) throws -> T {
        guard let value else {
            throw NSError(domain: "SnapshotAndReferenceTests", code: 5, userInfo: [NSLocalizedDescriptionKey: "Nil value: \(message)"])
        }
        return value
    }

    static func main() throws {
        setbuf(stdout, nil)
        guard CommandLine.arguments.count >= 2 else {
            throw NSError(domain: "SnapshotAndReferenceTests", code: 6, userInfo: [NSLocalizedDescriptionKey: "Pass DNG fixture path"])
        }
        let dngFixture = URL(fileURLWithPath: CommandLine.arguments[1]).resolvingSymlinksInPath()
        let root = FileManager.default.temporaryDirectory.appendingPathComponent("RawLabMacSnapshotRef-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }

        try testNativeSQLiteSnapshotRoundTripAndQuarantine(root: root)
        try testEditorModelSnapshotsSDRHDRAndTwentyCycles(root: root, dngFixture: dngFixture)
        try testReferenceViewReadOnlyProbesDualHistogramsAndCacheLifecycle(root: root, dngFixture: dngFixture)
        print("ALL SnapshotAndReferenceTests PASSED")
    }
}
