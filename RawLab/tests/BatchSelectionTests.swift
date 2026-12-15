import CryptoKit
import RawLabKit
import Foundation

func checkBatchSelection(_ root: URL) throws {
    try checkUnconfirmedAssetEdits(root)
    try checkCollectionHDRJPEG(root)
    try checkCollectionLookDedupe(root)
    try checkLegacyNormalX3fCollectionRepair(root)
    try checkCameraInputProfileBatchValidation(root)
    try checkCollectionTiffAndWideGamut(root)
    func check(_ value: Bool, _ message: String) throws { try BatchExportTests.require(value, message) }
    func rejected(_ body: () throws -> Void) -> Bool { do { try body(); return false } catch { return true } }
    let store = try EditPersistence(directory: root.appendingPathComponent("collection-edits"))
    let collection = IOSBatchSelection()
    let journal = try BatchJournalStore(directory: root.appendingPathComponent("collection-jobs"))
    let defaultsCollection = IOSBatchSelection()
    for (name, raw) in [("default.X3F", true), ("default.png", false)] {
        let url = root.appendingPathComponent(name)
        try Data([1,2,3]).write(to: url)
        defaultsCollection.append(IOSAdjustmentPhoto(identity: PhotoIdentity(resourceIdentifier: name),
            displayName: name, file: .externallyManaged(url), isRaw: raw))
    }
    let defaultsReview = defaultsCollection.prepareExport(store: store, skipping: [], format: .jpeg, longEdge: nil,
        x3fDefaultMode: { _ in .legacy }, probeHDR: { _ in false }, validateActive: { _ in }, resolveLook: { _ in (nil,nil) })
    try check(defaultsReview.ready && defaultsReview.rows[0].settings?.x3fMode == .legacy &&
        defaultsReview.rows[1].settings?.exposureMode == .sensor && defaultsReview.rows.allSatisfy { $0.record?.state == nil },
        "unedited collection snapshots use per-source X3F and raster defaults without saving records")
    var identities: [PhotoIdentity] = []
    for index in 0..<3 {
        let file = root.appendingPathComponent("collection-\(index).png")
        try Data([UInt8(index), 2, 3]).write(to: file)
        let identity = PhotoIdentity(resourceIdentifier: "collection-\(index)")
        identities.append(identity)
        let photo = IOSAdjustmentPhoto(identity: identity, displayName: "same.png", file: .externallyManaged(file), isRaw: false)
        collection.append(photo)
        collection.append(photo)
        var settings = RawSettings.default
        settings.exposure = Double(index + 1) / 2
        settings.contrast = Double(index) * 0.1
        try store.save(identity, state: PhotoEditState(settings: settings))
    }
    try check(collection.selection.ordered == identities.map(\.key), "collection deduplicates stable identities while keeping same-named photos in order")
    try check(collection.selection.targets(excluding: identities[0].key) == identities.dropFirst().map(\.key), "synchronization excludes the selected source identity")
    collection.selection.select(identities[2].key, false)
    _ = collection.selection.beginEditing(identities[1].key)
    collection.selection.returnToCollection()
    try check(collection.selection.returnPosition == identities[1].key && collection.selection.selected.count == 2,
              "micro-edit return preserves position and selection")
    collection.selection.selectAll(true)
    var drafts: Set<String> = [identities[1].key]
    let active: (String) throws -> Void = { key in if drafts.contains(key) { throw CocoaError(.userCancelled) } }
    let look: (RawSettings) throws -> (URL?, String?) = { _ in (nil, nil) }
    let blocked = collection.prepareExport(store: store, skipping: [], format: .jpeg, longEdge: 2048, x3fDefaultMode: { _ in .legacy }, probeHDR: { _ in false }, validateActive: active, resolveLook: look)
    try check(!blocked.ready && blocked.rows[1].error != nil, "export preflight includes the active dirty target")
    let skipped = collection.prepareExport(store: store, skipping: drafts, format: .jpeg, longEdge: 2048, x3fDefaultMode: { _ in .legacy }, probeHDR: { _ in false }, validateActive: active, resolveLook: look)
    try check(skipped.ready && skipped.rows.map(\.id) == [identities[0].key, identities[2].key] && collection.selection.selected.count == 3,
              "operation skips leave collection selection and the draft untouched")
    let allSkipped = collection.prepareExport(store: store, skipping: Set(identities.map(\.key)), format: .jpeg, longEdge: nil, x3fDefaultMode: { _ in .legacy }, probeHDR: { _ in false }, validateActive: active, resolveLook: look)
    try check(!allSkipped.ready && rejected { _ = try collection.freeze(allSkipped, store: store, journal: journal, validateActive: active) }, "all skipped cannot create an empty task")
    drafts = []
    let review = collection.prepareExport(store: store, skipping: [], format: .jpeg, longEdge: 2048, x3fDefaultMode: { _ in .legacy }, probeHDR: { _ in false }, validateActive: active, resolveLook: look)
    try check(review.ready && review.rows.map { $0.settings?.exposure } == [0.5, 1, 1.5], "confirmation displays each photo's final committed settings")
    var changed = try store.state(for: identities[1])!.settings
    changed.exposure = 1.2
    try store.save(identities[1], state: PhotoEditState(settings: changed))
    let confirmed = try collection.freeze(review, store: store, journal: journal, validateActive: active)
    try check(confirmed.targets[1].frozen?.settings.exposure == 1,
              "late disk edits do not mutate the confirmed export snapshot")
    try journal.discard(id: confirmed.id)
    let fresh = collection.prepareExport(store: store, skipping: [], format: .jpeg, longEdge: 2048, x3fDefaultMode: { _ in .legacy }, probeHDR: { _ in false }, validateActive: active, resolveLook: look)
    drafts.insert(identities[2].key)
    try check(rejected { _ = try collection.freeze(fresh, store: store, journal: journal, validateActive: active) }, "late unsaved drafts block freezing")
    drafts = []
    collection.selection.select(identities[2].key, false)
    try check(rejected { _ = try collection.freeze(fresh, store: store, journal: journal, validateActive: active) }, "selection changes invalidate the confirmed count")
    collection.selection.selectAll(true)
    let job = try collection.freeze(fresh, store: store, journal: journal, validateActive: active)
    try check(job.settingsMode == .perTargetFrozen && job.targets.map { $0.frozen?.settings.exposure } == [0.5, 1.2, 1.5], "confirmed export freezes each target's own snapshot")
    try check(job.targets.allSatisfy { $0.sourceURL.path.hasPrefix(journal.directory.path) } && job.targets.map { $0.frozen?.ordinal } == [0, 1, 2], "task owns input copies and freezes order")
    changed.exposure = -0.3
    try store.save(identities[1], state: PhotoEditState(settings: changed))
    let loaded = try journal.load(id: job.id)!
    try check(loaded.targets[1].frozen?.settings.exposure == 1.2, "later micro-edit cannot mutate a persisted task")
    let syncID = UUID()
    collection.selection.recordSynchronization(syncID, changed: true)
    collection.selection.recordSynchronization(UUID(), changed: false)
    try check(collection.selection.lastSynchronization == syncID, "no-change synchronization preserves the prior successful history entry")
    let lookFile = root.appendingPathComponent("collection-look.cube")
    try Data("look-one".utf8).write(to: lookFile)
    changed.lutID = "custom-look"
    try store.save(identities[1], state: PhotoEditState(settings: changed))
    let withLook: (RawSettings) throws -> (URL?, String?) = { ($0.hasLook ? lookFile : nil, "Own look") }
    let lookReview = collection.prepareExport(store: store, skipping: [], format: .renderedDNG, longEdge: nil, x3fDefaultMode: { _ in .legacy }, probeHDR: { _ in false }, validateActive: active, resolveLook: withLook)
    try Data("look-two".utf8).write(to: lookFile)
    try check(rejected { _ = try collection.freeze(lookReview, store: store, journal: journal, validateActive: active) }, "changed look invalidates export confirmation")
    let stableLook = collection.prepareExport(store: store, skipping: [], format: .renderedDNG, longEdge: nil, x3fDefaultMode: { _ in .legacy }, probeHDR: { _ in false }, validateActive: active, resolveLook: withLook)
    let looked = try collection.freeze(stableLook, store: store, journal: journal, validateActive: active)
    try FileManager.default.removeItem(at: lookFile)
    try looked.targets[1].frozen!.verifyFiles(input: looked.targets[1].sourceURL)
    try check(looked.targets[1].frozen?.lookURL != lookFile && looked.outputFormat == .renderedDNG, "task-owned look survives library deletion and retains output settings")
    let lost = collection.photos[identities[0].key]!.photo.file!
    try lost.withReadAccess { try FileManager.default.removeItem(at: $0) }
    let missing = collection.prepareExport(store: store, skipping: [], format: .jpeg, longEdge: nil, x3fDefaultMode: { _ in .legacy }, probeHDR: { _ in false }, validateActive: active, resolveLook: withLook)
    try check(missing.rows[0].error != nil && collection.selection.ordered.count == 3, "missing source is marked per photo without substitution or collection loss")
    collection.refreshValidation()
    let deadline = Date().addingTimeInterval(5)
    while collection.failures[identities[0].key] == nil && Date() < deadline {
        RunLoop.current.run(until: Date().addingTimeInterval(0.02))
    }
    try check(collection.failures[identities[0].key] != nil, "collection publishes a per-photo missing-file marker after returning")

    for target in job.targets { try target.frozen!.verifyFiles(input: target.sourceURL) }
    try check(true, "original file deletion does not invalidate task-owned frozen inputs")
}

private func checkUnconfirmedAssetEdits(_ root: URL) throws {
    let store = try EditPersistence(directory: root.appendingPathComponent("collection-legacy-edits"))
    let journal = try BatchJournalStore(directory: root.appendingPathComponent("collection-legacy-jobs"))
    let legacyIdentity = PhotoIdentity(resourceIdentifier: "legacy-asset")
    var oldSettings = RawSettings.default
    oldSettings.exposure = 2
    let oldEdit = PhotoEditState(settings: oldSettings)

    func source(_ bytes: Data, name: String) throws -> (IOSBatchSelection, PhotoIdentity) {
        let file = root.appendingPathComponent(name)
        try bytes.write(to: file)
        let identity = try PhotoIdentity.fallback(for: file, resourceIdentifier: legacyIdentity.resourceIdentifier)
        let collection = IOSBatchSelection()
        collection.append(.init(identity: identity, displayName: name, file: .externallyManaged(file), isRaw: false))
        return (collection, identity)
    }
    func prepare(_ collection: IOSBatchSelection) -> IOSCollectionExportReview {
        collection.prepareExport(store: store, skipping: [], format: .jpeg, longEdge: nil, x3fDefaultMode: { _ in .legacy },
            probeHDR: { _ in false }, validateActive: { _ in }, resolveLook: { _ in (nil, nil) })
    }
    let (collection, identity) = try source(Data("original".utf8), name: "legacy-original.jpg")
    let reviewedBeforeLegacyEdit = prepare(collection)
    try store.save(legacyIdentity, state: oldEdit)
    let blocked = prepare(collection)
    try BatchExportTests.require(!blocked.ready && blocked.rows.first?.settings == nil && blocked.rows.first?.error != nil,
        "A pending legacy asset edit blocks batch export before default exposure is used")
    let late = try? collection.freeze(reviewedBeforeLegacyEdit, store: store, journal: journal, validateActive: { _ in })
    try BatchExportTests.require(late == nil, "A new pending legacy edit invalidates a previously reviewed default")
    let pending = try journal.pendingJobs()
    try BatchExportTests.require(pending.isEmpty, "No task is saved before the legacy decision")

    try store.resolveUnverifiedAssetEdit(for: identity, expected: oldEdit, restore: true)
    let restored = try collection.freeze(prepare(collection), store: store, journal: journal, validateActive: { _ in })
    try BatchExportTests.require(restored.targets.first?.frozen?.settings.exposure == 2, "Restoring the old edit freezes the original +2 EV")
    let (replacement, replacementIdentity) = try source(Data("replacement".utf8), name: "legacy-replacement.jpg")
    try BatchExportTests.require(!prepare(replacement).ready, "A different source with the same asset ID needs its own decision")
    try store.resolveUnverifiedAssetEdit(for: replacementIdentity, expected: oldEdit, restore: false)
    let original = try replacement.freeze(prepare(replacement), store: store, journal: journal, validateActive: { _ in })
    let preservedState = try store.state(for: identity)
    try BatchExportTests.require(original.targets.first?.frozen?.settings.exposure == 0 && preservedState == oldEdit,
        "Starting from the replacement original freezes defaults and preserves the first original's edit")
}

private func checkCollectionHDRJPEG(_ root: URL) throws {
    let store = try EditPersistence(directory: root.appendingPathComponent("collection-hdr-edits"))
    let journal = try BatchJournalStore(directory: root.appendingPathComponent("collection-hdr-jobs"))
    let collection = IOSBatchSelection()
    for (id, isHDR) in [("hdr", true), ("sdr", false)] {
        let source = root.appendingPathComponent("collection-\(id).jpg")
        try Data(id.utf8).write(to: source)
        let identity = PhotoIdentity(resourceIdentifier: id)
        collection.append(.init(identity: identity, displayName: source.lastPathComponent,
                                file: .externallyManaged(source), isRaw: false))
        var settings = RawSettings.default
        if isHDR { settings.hdr = HDRSettings() }
        try store.save(identity, state: .init(settings: settings))
    }
    let review = collection.exportInput.prepareExport(store: store, skipping: [], format: .hdrJPEG, longEdge: nil,
        x3fDefaultMode: { _ in .legacy }, probeHDR: { _ in false }, validateActive: { _ in },
        resolveLook: { _ in (nil, nil) }, validateHDRSource: { _, _ in })
    try BatchExportTests.require(!review.ready && review.rows[0].settings?.isHDREditing == true &&
                                review.rows[0].error == nil && review.rows[1].error != nil,
                                "HDR JPEG collection preflight rejects only photos without HDR editing")
    let skipped = collection.exportInput.prepareExport(store: store, skipping: ["photo:sdr"], format: .hdrJPEG, longEdge: nil,
        x3fDefaultMode: { _ in .legacy }, probeHDR: { _ in false }, validateActive: { _ in },
        resolveLook: { _ in (nil, nil) }, validateHDRSource: { _, _ in })
    let job = try collection.freeze(skipped, store: store, journal: journal, validateActive: { _ in })
    try BatchExportTests.require(skipped.ready && job.outputFormat == .hdrJPEG && job.targets.count == 1 &&
                                job.targets[0].frozen?.outputFormat == .hdrJPEG &&
                                job.targets[0].frozen?.settings.isHDREditing == true,
                                "Skipping SDR photos freezes HDR JPEG without downgrading the saved HDR mode")

    // Verify batch digest cache reuse across shared look + repeated validation, and invalidation on replacement.
    let cacheRoot = root.appendingPathComponent("digest-cache-batch")
    try FileManager.default.createDirectory(at: cacheRoot, withIntermediateDirectories: true)
    let sharedCube = cacheRoot.appendingPathComponent("shared.cube")
    let cubeData = Data("LUT_3D_SIZE 2\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n".utf8)
    try cubeData.write(to: sharedCube)
    FileDigestCache.shared.invalidateAll()
    let cachedStore = try EditPersistence(directory: cacheRoot.appendingPathComponent("edits"))
    let cachedJournal = try BatchJournalStore(directory: cacheRoot.appendingPathComponent("jobs"))
    let cachedCollection = IOSBatchSelection()
    for idx in 0..<3 {
        let img = cacheRoot.appendingPathComponent("p-\(idx).png")
        try Data([UInt8(idx + 10), 20, 30]).write(to: img)
        let id = PhotoIdentity(resourceIdentifier: "cache-p-\(idx)")
        var settings = RawSettings.default
        settings.lutID = "shared-cube"
        try cachedStore.save(id, state: PhotoEditState(settings: settings))
        cachedCollection.append(IOSAdjustmentPhoto(identity: id, displayName: "p-\(idx).png",
            file: .externallyManaged(img), isRaw: false))
    }
    let lookBefore = FileDigestCache.shared.digestComputeCount(for: sharedCube)
    let cachedReview = cachedCollection.prepareExport(store: cachedStore, skipping: [], format: .jpeg, longEdge: nil,
        x3fDefaultMode: { _ in .legacy }, probeHDR: { _ in false }, validateActive: { _ in },
        resolveLook: { _ in (sharedCube, "shared") })
    try BatchExportTests.require(cachedReview.ready &&
        FileDigestCache.shared.digestComputeCount(for: sharedCube) == lookBefore + 1,
        "prepareExport hashes shared look once across 3 targets via FileDigestCache")
    let cachedJob = try cachedCollection.freeze(cachedReview, store: cachedStore, journal: cachedJournal, validateActive: { _ in })
    try BatchExportTests.require(FileDigestCache.shared.digestComputeCount(for: sharedCube) == lookBefore + 1,
        "freeze reuses FileDigestCache for unchanged shared look across pre/post validation")
    try cachedJob.targets[0].frozen!.verifyFiles(input: cachedJob.targets[0].sourceURL)
    let inputCountBefore = FileDigestCache.shared.digestComputeCount(for: cachedJob.targets[0].sourceURL)
    try cachedJob.targets[0].frozen!.verifyFiles(input: cachedJob.targets[0].sourceURL)
    try BatchExportTests.require(FileDigestCache.shared.digestComputeCount(for: cachedJob.targets[0].sourceURL) == inputCountBefore,
        "verifyFiles reuses FileDigestCache for unchanged input")
    try (cubeData + Data("# tampered\n".utf8)).write(to: sharedCube)
    var rejectedTampered = false
    do { _ = try cachedCollection.freeze(cachedReview, store: cachedStore, journal: cachedJournal, validateActive: { _ in }) }
    catch { rejectedTampered = true }
    try BatchExportTests.require(rejectedTampered, "freeze detects replaced look even when FileDigestCache is warm")
}

private func checkCollectionLookDedupe(_ root: URL) throws {
    // C-03/B2：同一 look 的两个目标在任务目录里只存一份内容寻址副本（撤去复用/命名本用例必红）。
    let store = try EditPersistence(directory: root.appendingPathComponent("look-dedupe-edits"))
    let journal = try BatchJournalStore(directory: root.appendingPathComponent("look-dedupe-jobs"))
    let collection = IOSBatchSelection()
    let sharedLook = root.appendingPathComponent("look-dedupe-shared.cube")
    try Data("shared-look".utf8).write(to: sharedLook)
    for index in 0..<3 {
        let file = root.appendingPathComponent("look-dedupe-\(index).png")
        try Data([UInt8(index), 2, 3]).write(to: file)
        let identity = PhotoIdentity(resourceIdentifier: "look-dedupe-\(index)")
        var settings = RawSettings.default
        if index < 2 { settings.lutID = "custom-look" }
        try store.save(identity, state: PhotoEditState(settings: settings))
        collection.append(IOSAdjustmentPhoto(identity: identity, displayName: file.lastPathComponent,
            file: .externallyManaged(file), isRaw: false))
    }
    let resolveLook: (RawSettings) throws -> (URL?, String?) = { $0.hasLook ? (sharedLook, "Own look") : (nil, nil) }
    let review = collection.prepareExport(store: store, skipping: [], format: .jpeg, longEdge: 1024,
        x3fDefaultMode: { _ in .legacy }, probeHDR: { _ in false }, validateActive: { _ in }, resolveLook: resolveLook)
    try BatchExportTests.require(review.ready, "look dedupe review should be ready")
    let job = try collection.freeze(review, store: store, journal: journal, validateActive: { _ in })
    let folder = try BatchInputStore.directory(for: job.id, root: journal.directory).deletingLastPathComponent()
    let copies = try FileManager.default.contentsOfDirectory(at: folder, includingPropertiesForKeys: nil)
        .filter { $0.lastPathComponent.hasPrefix("look-") && $0.pathExtension == "cube" }
    try BatchExportTests.require(copies.count == 1, "collection targets sharing one look must store exactly one copy per task")
    try BatchExportTests.require(job.targets[0].frozen?.lookURL == job.targets[1].frozen?.lookURL
        && job.targets[0].frozen?.lookURL?.deletingPathExtension().lastPathComponent == "look-\(job.targets[0].frozen!.lookSHA256!)"
        && job.targets[2].frozen?.lookURL == nil, "the shared copy must be content addressed and only the look rows reference it")
    try job.targets.forEach { try $0.frozen!.verifyFiles(input: $0.sourceURL) }
}

private func checkLegacyNormalX3fCollectionRepair(_ root: URL) throws {
    let editDir = root.appendingPathComponent("x3f-collection-edits")
    let seedStore = try EditPersistence(directory: editDir)
    let journal = try BatchJournalStore(directory: root.appendingPathComponent("x3f-collection-jobs"))
    let collection = IOSBatchSelection()

    let x3fURL = root.appendingPathComponent("sigma.X3F")
    try Data("x3f-ios".utf8).write(to: x3fURL)
    let legacyURL = root.appendingPathComponent("legacy.X3F")
    try Data("x3f-ios-legacy".utf8).write(to: legacyURL)
    let arwURL = root.appendingPathComponent("sony.ARW")
    try Data("II*\0ios-arw".utf8).write(to: arwURL)

    var broken = RawSettings.default
    broken.x3fMode = .normal
    broken.exposure = 0.5
    broken.aiDenoiseEnabled = true
    broken.lensCorrection = LensCorrectionSettings(
        distortion: true, tca: true, autoCrop: false, mode: .manual,
        profileID: "sigma-35", focalLength: 35, cropFactor: 1.5, vignetting: true
    )
    var legacy = broken
    legacy.x3fMode = .legacy

    let x3fID = PhotoIdentity(resourceIdentifier: "ios-x3f")
    let legacyID = PhotoIdentity(resourceIdentifier: "ios-legacy")
    let arwID = PhotoIdentity(resourceIdentifier: "ios-arw")

    try seedStore.save(x3fID, state: PhotoEditState(settings: broken))
    try seedStore.save(legacyID, state: PhotoEditState(settings: legacy))
    try seedStore.save(arwID, state: PhotoEditState(settings: broken))

    let editsJSON = editDir.appendingPathComponent("edits.json")
    let rawBefore = try Data(contentsOf: editsJSON)
    var writes = 0
    let store = try EditPersistence(directory: editDir, writeData: { data, destination in
        writes += 1
        try data.write(to: destination, options: .atomic)
    })

    collection.append(IOSAdjustmentPhoto(identity: x3fID, displayName: "sigma.X3F", file: .externallyManaged(x3fURL), isRaw: true))
    collection.append(IOSAdjustmentPhoto(identity: legacyID, displayName: "legacy.X3F", file: .externallyManaged(legacyURL), isRaw: true))
    collection.append(IOSAdjustmentPhoto(identity: arwID, displayName: "sony.ARW", file: .externallyManaged(arwURL), isRaw: true))

    let review = collection.prepareExport(store: store, skipping: [], format: .jpeg, longEdge: 1024,
        x3fDefaultMode: { _ in .normal }, probeHDR: { _ in false }, validateActive: { _ in }, resolveLook: { _ in (nil, nil) })
    try BatchExportTests.require(review.ready && review.rows.count == 3, "iOS collection export review must be ready")
    let x3fRow = review.rows[0]
    try BatchExportTests.require(
        x3fRow.settings?.x3fMode == .normal &&
        x3fRow.settings?.aiDenoiseEnabled == false &&
        x3fRow.settings?.lensSettings.isEnabled == false &&
        x3fRow.settings?.lensCorrection?.profileID == "sigma-35" &&
        x3fRow.settings?.lensCorrection?.autoCrop == false &&
        x3fRow.settings?.exposure == 0.5 &&
        x3fRow.record?.state?.settings == x3fRow.settings,
        "iOS collection export must repair legacy normal X3F in memory"
    )
    try BatchExportTests.require(
        review.rows[1].settings == legacy,
        "iOS collection export must leave legacy-mode X3F untouched"
    )
    try BatchExportTests.require(
        review.rows[2].settings == broken,
        "iOS collection export must leave non-X3F normal record untouched"
    )
    let job = try collection.freeze(review, store: store, journal: journal, validateActive: { _ in })
    try BatchExportTests.require(job.targets[0].frozen?.settings.lensSettings.isEnabled == false,
        "iOS collection freeze must freeze repaired settings")
    let rawAfter = try Data(contentsOf: editsJSON)
    try BatchExportTests.require(writes == 0 && rawAfter == rawBefore,
        "iOS read-only collection export must leave edits.json untouched on disk")
}

private func checkCameraInputProfileBatchValidation(_ root: URL) throws {
    let editDir = root.appendingPathComponent("dcp-batch-edits")
    let store = try EditPersistence(directory: editDir)
    let journal = try BatchJournalStore(directory: root.appendingPathComponent("dcp-batch-jobs"))
    let profileDir = root.appendingPathComponent("dcp-batch-profiles", isDirectory: true)
    try FileManager.default.createDirectory(at: profileDir, withIntermediateDirectories: true)

    let rawValid = root.appendingPathComponent("valid-dcp.ARW")
    let rawEmbedded = root.appendingPathComponent("embedded-dng.DNG")
    let rawMissing = root.appendingPathComponent("missing-dcp.ARW")
    let rawTampered = root.appendingPathComponent("tampered-dcp.ARW")
    try Data("II*\0valid".utf8).write(to: rawValid)
    try Data("II*\0embedded".utf8).write(to: rawEmbedded)
    try Data("II*\0missing".utf8).write(to: rawMissing)
    try Data("II*\0tampered".utf8).write(to: rawTampered)

    let validPayload = Data("valid-dcp-payload-bytes".utf8)
    let validSHA = SHA256.hash(data: validPayload).map { String(format: "%02x", $0) }.joined()
    let validURL = CameraInputProfileLibrary.assetURL(forSHA256: validSHA, in: profileDir)
    try validPayload.write(to: validURL)

    let tamperedSHA = String(repeating: "d", count: 64)
    let tamperedURL = CameraInputProfileLibrary.assetURL(forSHA256: tamperedSHA, in: profileDir)
    try Data("corrupted-bytes".utf8).write(to: tamperedURL)

    let validProfile = CameraInputProfileSettings(source: .dcpFile, sha256: validSHA, profileName: "Valid")
    let embeddedProfile = CameraInputProfileSettings(source: .dngEmbedded, dngProfileIndex: 0, profileName: "Embedded")
    let missingProfile = CameraInputProfileSettings(source: .dcpFile, sha256: String(repeating: "e", count: 64), profileName: "Missing")
    let tamperedProfile = CameraInputProfileSettings(source: .dcpFile, sha256: tamperedSHA, profileName: "Tampered")

    var sValid = RawSettings.default; sValid.processing = .v4; sValid.inputProfile = validProfile
    var sEmbedded = RawSettings.default; sEmbedded.processing = .v4; sEmbedded.inputProfile = embeddedProfile
    var sMissing = RawSettings.default; sMissing.processing = .v4; sMissing.inputProfile = missingProfile
    var sTampered = RawSettings.default; sTampered.processing = .v4; sTampered.inputProfile = tamperedProfile

    let idValid = PhotoIdentity(resourceIdentifier: "dcp-valid")
    let idEmbedded = PhotoIdentity(resourceIdentifier: "dcp-embedded")
    let idMissing = PhotoIdentity(resourceIdentifier: "dcp-missing")
    let idTampered = PhotoIdentity(resourceIdentifier: "dcp-tampered")
    try store.save(idValid, state: PhotoEditState(settings: sValid))
    try store.save(idEmbedded, state: PhotoEditState(settings: sEmbedded))
    try store.save(idMissing, state: PhotoEditState(settings: sMissing))
    try store.save(idTampered, state: PhotoEditState(settings: sTampered))

    let validator: (CameraInputProfileSettings) throws -> Void = { profile in
        do {
            _ = try CameraInputProfileLibrary.verifiedURL(for: profile, in: profileDir)
        } catch CameraInputProfileLibrary.LookupError.hashMismatch {
            throw BatchExportError.target(L10n.text("相机输入配置文件内容已变更或校验失败，请重新导入。"))
        } catch {
            throw BatchExportError.target(L10n.text("找不到已导入的相机输入配置文件，请重新导入。"))
        }
    }

    let collection = IOSBatchSelection()
    collection.append(IOSAdjustmentPhoto(identity: idValid, displayName: "valid-dcp.ARW", file: .externallyManaged(rawValid), isRaw: true))
    collection.append(IOSAdjustmentPhoto(identity: idEmbedded, displayName: "embedded-dng.DNG", file: .externallyManaged(rawEmbedded), isRaw: true))
    collection.append(IOSAdjustmentPhoto(identity: idMissing, displayName: "missing-dcp.ARW", file: .externallyManaged(rawMissing), isRaw: true))
    collection.append(IOSAdjustmentPhoto(identity: idTampered, displayName: "tampered-dcp.ARW", file: .externallyManaged(rawTampered), isRaw: true))

    let review = collection.prepareExport(
        store: store, skipping: [], format: .jpeg, longEdge: 1024,
        x3fDefaultMode: { _ in .normal }, probeHDR: { _ in false },
        validateActive: { _ in }, resolveLook: { _ in (nil, nil) },
        validateInputProfile: validator
    )
    try BatchExportTests.require(!review.ready && review.rows.count == 4,
        "Batch review with missing/tampered DCP must not be ready")
    try BatchExportTests.require(review.rows[0].error == nil, "Valid DCP row passes review")
    try BatchExportTests.require(review.rows[1].error == nil, "DNG embedded profile row passes review")
    try BatchExportTests.require(
        review.rows[2].error?.localizedDescription == L10n.text("找不到已导入的相机输入配置文件，请重新导入。"),
        "Missing DCP row reports exact missing-profile error"
    )
    try BatchExportTests.require(
        review.rows[3].error?.localizedDescription == L10n.text("相机输入配置文件内容已变更或校验失败，请重新导入。"),
        "Tampered DCP row reports exact hash-mismatch error"
    )

    // TOCTOU: review passes with valid DCP, then file is tampered before freeze() -> AdjustmentCommitError.expired
    let readyCollection = IOSBatchSelection()
    readyCollection.append(IOSAdjustmentPhoto(identity: idValid, displayName: "valid-dcp.ARW", file: .externallyManaged(rawValid), isRaw: true))
    let readyReview = readyCollection.prepareExport(
        store: store, skipping: [], format: .jpeg, longEdge: 1024,
        x3fDefaultMode: { _ in .normal }, probeHDR: { _ in false },
        validateActive: { _ in }, resolveLook: { _ in (nil, nil) },
        validateInputProfile: validator
    )
    try BatchExportTests.require(readyReview.ready, "Valid DCP single-row review is ready")
    try Data("tampered-after-review".utf8).write(to: validURL)
    var freezeRejected = false
    do {
        _ = try readyCollection.freeze(readyReview, store: store, journal: journal,
                                       validateActive: { _ in }, validateInputProfile: validator)
    } catch AdjustmentCommitError.expired {
        freezeRejected = true
    }
    try BatchExportTests.require(freezeRejected, "TOCTOU tampered DCP between review and freeze throws expired")
    print("PASS: iOS batch selection validates camera input profiles and rejects missing/tampered DCPs")
}

private func checkCollectionTiffAndWideGamut(_ root: URL) throws {
    let store = try EditPersistence(directory: root.appendingPathComponent("collection-tiff-edits"))
    let journal = try BatchJournalStore(directory: root.appendingPathComponent("collection-tiff-jobs"))
    let collection = IOSBatchSelection()
    for (id, isHDR) in [("hdr", true), ("sdr", false)] {
        let source = root.appendingPathComponent("collection-tiff-\(id).jpg")
        try Data(id.utf8).write(to: source)
        let identity = PhotoIdentity(resourceIdentifier: "tiff-\(id)")
        collection.append(.init(identity: identity, displayName: source.lastPathComponent,
                                file: .externallyManaged(source), isRaw: false))
        var settings = RawSettings.default
        if isHDR { settings.hdr = HDRSettings() }
        try store.save(identity, state: .init(settings: settings))
    }

    // Collection preflight must reject HDR + 16-bit TIFF explicitly with the dedicated message.
    let mixedTiffReview = collection.prepareExport(
        store: store, skipping: [], format: .tiff, longEdge: 1024,
        outputSharpening: .low, tiffCompression: .lzw, exportColorSpace: .displayP3,
        x3fDefaultMode: { _ in .legacy }, probeHDR: { _ in false },
        validateActive: { _ in }, resolveLook: { _ in (nil, nil) }
    )
    try BatchExportTests.require(
        !mixedTiffReview.ready &&
        mixedTiffReview.rows.count == 2 &&
        mixedTiffReview.rows[0].error?.localizedDescription == L10n.text("HDR 模式暂不支持 16-bit TIFF 导出。") &&
        mixedTiffReview.rows[1].error == nil,
        "Collection preflight rejects HDR + 16-bit TIFF with explicit error while passing SDR photo"
    )

    // Skipping the HDR row freezes 16-bit TIFF + LZW + Display P3 cleanly.
    let sdrOnlyReview = collection.exportInput.prepareExport(
        store: store, skipping: ["photo:tiff-hdr"], format: .tiff, longEdge: 1024,
        outputSharpening: .low, tiffCompression: .lzw, exportColorSpace: .displayP3,
        x3fDefaultMode: { _ in .legacy }, probeHDR: { _ in false },
        validateActive: { _ in }, resolveLook: { _ in (nil, nil) }
    )
    try BatchExportTests.require(
        sdrOnlyReview.ready &&
        sdrOnlyReview.tiffCompression == .lzw &&
        sdrOnlyReview.exportColorSpace == .displayP3,
        "Skipping HDR photo prepares ready 16-bit TIFF LZW + Display P3 collection review"
    )
    let tiffJob = try collection.freeze(sdrOnlyReview, store: store, journal: journal, validateActive: { _ in })
    try BatchExportTests.require(
        tiffJob.outputFormat == .tiff &&
        tiffJob.effectiveTiffCompression == .lzw &&
        tiffJob.effectiveExportColorSpace == .displayP3 &&
        tiffJob.targets.count == 1 &&
        tiffJob.targets[0].outputName.hasSuffix(".tif") &&
        tiffJob.targets[0].frozen?.effectiveTiffCompression == .lzw &&
        tiffJob.targets[0].frozen?.effectiveExportColorSpace == .displayP3,
        "Collection freeze persists 16-bit TIFF (.tif) + LZW + Display P3 into BatchExportJob and target snapshot"
    )

    // Rendered DNG clears wide-gamut color space and TIFF compression on freeze.
    let dngReview = collection.exportInput.prepareExport(
        store: store, skipping: ["photo:tiff-hdr"], format: .renderedDNG, longEdge: nil,
        outputSharpening: .high, tiffCompression: .lzw, exportColorSpace: .proPhotoRGB,
        x3fDefaultMode: { _ in .legacy }, probeHDR: { _ in false },
        validateActive: { _ in }, resolveLook: { _ in (nil, nil) }
    )
    let dngJob = try collection.freeze(dngReview, store: store, journal: journal, validateActive: { _ in })
    try BatchExportTests.require(
        dngJob.effectiveTiffCompression == .deflate &&
        dngJob.effectiveExportColorSpace == .sRGB &&
        dngJob.effectiveOutputSharpening == .off &&
        dngJob.targets[0].frozen?.effectiveExportColorSpace == .sRGB,
        "Collection freeze resets tiffCompression, exportColorSpace, and outputSharpening for rendered DNG"
    )
}
