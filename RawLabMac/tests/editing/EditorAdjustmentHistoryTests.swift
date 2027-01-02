import RawLabKit
import AppKit
import Observation

private func check(_ value: @autoclosure () throws -> Bool, _ label: String) throws {
    guard try value() else { throw NSError(domain: label, code: 1) }
    print("PASS: \(label)")
}

@main struct EditorAdjustmentHistoryTests {
    static func main() throws {
        let root = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }
        let first = root.appendingPathComponent("first.png"), second = root.appendingPathComponent("second.png")
        let pixels = [UInt8](repeating: 128, count: 8 * 6 * 3)
        let image = CGImage(width: 8, height: 6, bitsPerComponent: 8, bitsPerPixel: 24, bytesPerRow: 24,
            space: CGColorSpace(name: CGColorSpace.sRGB)!, bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.none.rawValue),
            provider: CGDataProvider(data: Data(pixels) as CFData)!, decode: nil, shouldInterpolate: false, intent: .defaultIntent)!
        for url in [first, second] {
            let destination = CGImageDestinationCreateWithURL(url as CFURL, "public.png" as CFString, 1, nil)!
            CGImageDestinationAddImage(destination, image, nil)
            guard CGImageDestinationFinalize(destination) else { fatalError("fixture") }
        }
        let model = EditorModel(lookDirectory: root.appendingPathComponent("looks"),
            editDirectory: root.appendingPathComponent("edits"), batchDirectory: root.appendingPathComponent("batch"))
        let originalFilms = model.films
        let summaryLook = root.appendingPathComponent("summary.cube")
        try Data("fixture".utf8).write(to: summaryLook)
        model.films = [Film(name: "Summary look", url: summaryLook, managedID: "summary-look")]
        try check(model.adjustmentSummaryLookName(kind: "managed", id: "summary-look") == "Summary look",
                  "Summary resolves a readable managed look")
        try FileManager.default.removeItem(at: summaryLook)
        try check(model.adjustmentSummaryLookName(kind: "managed", id: "summary-look") == nil,
                  "Summary marks a deleted look unavailable even while metadata is cached")
        model.films = originalFilms
        model.open(first); try rendered(model)
        try check(model.adjustmentSession!.transactions.isEmpty, "opening and resolving metadata create no history")
        model.setInteracting(true)
        model.settings.exposure = 0.2
        model.settings.gradingSettings[.shadows] = ColorGradingWheel(hue: 231.25, saturation: 0)
        RunLoop.main.run(until: Date().addingTimeInterval(0.55))
        model.settings.exposure = 0.6
        model.settings.gradingSettings[.midtones] = ColorGradingWheel(hue: 110.125, saturation: 32.375)
        try check(model.adjustmentSession!.transactions.isEmpty, "a long slider gesture does not save intermediate history")
        model.undoAdjustment(); model.redoAdjustment()
        try check(model.scheduler.interacting && model.settings.exposure == 0.6 && model.adjustmentSession!.transactions.isEmpty,
            "Undo and Redo do not split an active adjustment gesture")
        model.setInteracting(false)
        try check(model.adjustmentSession!.transactions.count == 1 && !model.dirty, "gesture end saves exactly one history item")
        try rendered(model)
        model.undoAdjustment(); try rendered(model)
        try check(model.settings.exposure == 0 && model.settings.gradingSettings.isDefault && model.canRedoAdjustment, "undo restores the pre-gesture state")
        model.redoAdjustment(); try rendered(model)
        try check(model.settings.exposure == 0.6 && model.settings.gradingSettings.shadows.hue == 231.25
            && model.settings.gradingSettings.midtones.saturation == 32.375, "redo restores the saved gesture including pending hue")
        model.setInteracting(true); model.settings.exposure = 1.2
        model.settings.gradingSettings[.shadows] = ColorGradingWheel(hue: 80, saturation: 75)
        model.cancelAdjustmentInteraction(); try rendered(model)
        try check(model.settings.exposure == 0.6 && model.settings.gradingSettings.shadows == ColorGradingWheel(hue: 231.25, saturation: 0)
            && model.adjustmentSession!.transactions.count == 1,
            "cancelled gesture restores its entry snapshot without history")
        model.settings.contrast = 1.15; try check(model.saveEdits(), "ordinary change saves")
        try check(model.applyCurrentSettings(to: [first, first]) == 0,
            "sync excludes its source and does not report an empty target set as success")
        let clipboard = try model.copyAdjustments(scope: .custom([.exposure]))
        model.settings.exposure = 1.1; try check(model.saveEdits(), "source can change after copying")
        try check(clipboard[.exposure]?.number == 0.6 && model.adjustmentSession!.clipboard == clipboard,
            "copy freezes the saved selection")
        model.open(second); try rendered(model)
        let operation = try model.prepareAdjustmentPaste(payload: clipboard, targets: [second])
        model.applyAdjustmentPaste(operation)
        try rendered(model)
        try check(model.settings.exposure == 0.6 && !model.dirty, "pasting the active photo updates the committed model")
        model.setInteracting(true); model.settings.saturation = 1.17
        model.applyAdjustmentPaste(operation)
        try check(model.settings.saturation == 1.17 && model.dirty,
            "retry receipts never replace later unsaved edits on an already successful photo")
        model.cancelAdjustmentInteraction(); try rendered(model)
        model.settings.saturation = 1.20; try check(model.saveEdits(), "editing after paste saves the new photo state")
        model.undoAdjustment(); try rendered(model)
        try check(model.settings.saturation == 1 && model.settings.exposure == 0.6, "ordinary undo leaves earlier paste intact")
        model.undoAdjustment(); try rendered(model)
        try check(model.settings.exposure == 0, "next undo reaches paste history")
        model.open(first); try rendered(model)
        try check(model.settings.exposure == 1.1 && model.settings.contrast == 1.15, "photo histories do not cross identities")
        let geometryCount = model.adjustmentSession!.transactions.count
        try check(model.beginGeometryDraft(), "geometry draft opens after committed edits")
        try rendered(model)
        model.updateGeometryDraft { $0.cropWidth = 0.75 }
        try check(model.applyGeometryDraft(), "geometry draft saves through the common transaction entry")
        try rendered(model)
        try check(model.adjustmentSession!.transactions.count == geometryCount + 1, "geometry Apply creates one ordinary history item")
        model.undoAdjustment(); try rendered(model)
        try check(model.settings.geometrySettings.isIdentity && model.settings.exposure == 1.1,
            "geometry undo preserves earlier color edits")
        let count = model.adjustmentSession!.transactions.count
        _ = try model.copyAdjustments(scope: .all)
        try check(model.adjustmentSession!.transactions.count == count, "copy is not a photo edit")
        model.settings.exposure = 3
        try check(model.saveEdits() && !model.dirty && model.saveError == nil,
            "a later ordinary edit remains saveable in the single editor session")
        try check(model.editStore!.state(for: first)?.settings.exposure == 3,
            "the later ordinary edit becomes the current saved state")
        try recipeLUTChecks(root: root, first: first, second: second)
        try historyErrorChecks(root: root, first: first)
        try presetChecks(root: root, first: first, second: second)
        try QuickPresetModelChecks.run(root: root, first: first, second: second)
        try hslTargetChecks(root: root, second: second)
        try curveNavigationChecks(root: root, photo: first)
        var aiSettings = Adjustments(); aiSettings.aiDenoiseEnabled = true
        let aiBatch = BatchExportModel(job: MacBatchExportJob(source: first, settings: aiSettings, look: nil, lookName: "Neutral"),
            journal: MacBatchJournal(directory: root.appendingPathComponent("ai-batch")))
        aiBatch.add([second])
        let deadline = Date().addingTimeInterval(30)
        while aiBatch.validating && Date() < deadline { RunLoop.main.run(until: Date().addingTimeInterval(0.02)) }
        try check(!aiBatch.validating && aiBatch.job.items.first?.selected == true && aiBatch.job.items.first?.validationError == nil,
            "AI batch preflight keeps raster targets selected without validation errors")
        let rasterItem = aiBatch.job.items[0]
        try check(aiBatch.job.settings.aiDenoiseEnabled && !aiBatch.job.snapshot(for: rasterItem).settings.aiDenoiseEnabled,
            "AI batch export disables AI for raster targets while retaining the source settings")
        try check(aiBatch.notice(for: rasterItem) == L10n.text("普通图片未使用 AI 降噪"),
            "AI batch raster targets explain that AI denoise was not used")
        try asyncCommitAndTerminationFlushChecks(root: root, photo: first)
        try localMaskAndSpotHealChecks(root: root, first: first, second: second)
        try SubjectMaskChecks.run(root: root)
        try waveAP0Checks(root: root, first: first)
        try waveBChecks(root: root, first: first)
        try waveCChecks(root: root, first: first)
        try postLaunchRefinementChecks(root: root, first: first)
    }

    static func asyncCommitAndTerminationFlushChecks(root: URL, photo: URL) throws {
        let dir = root.appendingPathComponent("async-editor-model")
        let editsDir = dir.appendingPathComponent("edits")
        let looksDir = dir.appendingPathComponent("looks")
        let batchDir = dir.appendingPathComponent("batch")
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)

        let target = dir.appendingPathComponent("target.png")
        try FileManager.default.copyItem(at: photo, to: target)

        let model = EditorModel(lookDirectory: looksDir, editDirectory: editsDir, batchDirectory: batchDir)
        model.open(target); try rendered(model)

        model.setInteracting(true)
        model.settings.exposure = 1.75
        model.setInteracting(false)
        try check(model.adjustmentSession!.transactions.count == 1 && !model.dirty,
                  "Async gesture commit records optimistic transaction and clears dirty immediately")
        try check(model.saveEdits(), "saveEdits() flushes pending async commit cleanly")
        try check(!model.hasPendingEditCommits &&
                  (try MacEditPersistence(directory: editsDir).state(for: target)?.settings.exposure == 1.75),
                  "saveEdits() flush barrier durably persists async edit to disk")

        let lock = NSLock()
        var shouldFail = false
        let failStore = try MacEditPersistence(directory: editsDir, writeData: { data, url in
            lock.lock()
            let fail = shouldFail
            lock.unlock()
            if fail { throw CocoaError(.fileWriteOutOfSpace) }
            try data.write(to: url, options: .atomic)
        })
        let priorCommitted = model.committedEdit
        model.editStore = failStore
        model.committedEdit = priorCommitted
        let baseTransactions = model.adjustmentSession!.transactions.count
        lock.lock(); shouldFail = true; lock.unlock()
        model.setInteracting(true)
        model.settings.exposure = 2.5
        model.setInteracting(false)
        try check(!model.saveEdits() && model.dirty && model.saveError != nil &&
                  model.adjustmentSession!.transactions.count == baseTransactions &&
                  model.committedEdit?.state?.settings.exposure == 1.75,
                  "Failed async edit commit rolls back history transaction, preserves committedEdit, restores dirty=true, and surfaces saveError on flush")

        let reopenPhoto = dir.appendingPathComponent("reopen-preexisting.png")
        try FileManager.default.copyItem(at: photo, to: reopenPhoto)
        let reopenEditsDir = dir.appendingPathComponent("reopen-edits")
        let reopenLooksDir = dir.appendingPathComponent("reopen-looks")
        let reopenBatchDir = dir.appendingPathComponent("reopen-batch")
        let preStore = try MacEditPersistence(directory: reopenEditsDir)
        var preSettings = Adjustments(); preSettings.exposure = 1.25
        try preStore.save(reopenPhoto, state: MacPhotoEditState(settings: preSettings, filmID: ""))

        let reopenModel = EditorModel(lookDirectory: reopenLooksDir, editDirectory: reopenEditsDir, batchDirectory: reopenBatchDir)
        let failLock = NSLock()
        var reopenShouldFail = true
        reopenModel.editStore = try MacEditPersistence(directory: reopenEditsDir, writeData: { data, url in
            failLock.lock()
            let fail = reopenShouldFail
            failLock.unlock()
            if fail { throw CocoaError(.fileWriteOutOfSpace) }
            try data.write(to: url, options: .atomic)
        })
        reopenModel.open(reopenPhoto); try rendered(reopenModel)
        try check(reopenModel.committedEdit?.state?.settings.exposure == 1.25 &&
                  reopenModel.settings.exposure == 1.25,
                  "Reopened EditorModel loads pre-existing exposure=1.25")
        reopenModel.setInteracting(true)
        reopenModel.settings.exposure = 2.5
        reopenModel.setInteracting(false)
        try check(!reopenModel.saveEdits() && reopenModel.dirty && reopenModel.saveError != nil,
                  "First async commit failure on reopened photo reports error and marks dirty")
        try check(reopenModel.committedEdit?.state?.settings.exposure == 1.25,
                  "First async commit failure preserves pre-existing committedEdit exposure == 1.25 (not nil)")

        failLock.lock(); reopenShouldFail = false; failLock.unlock()
        reopenModel.setInteracting(true)
        reopenModel.settings.exposure = 3.0
        reopenModel.setInteracting(false)
        try check(reopenModel.saveEdits(), "Subsequent edit after recovery flushes cleanly")
        reopenModel.undoAdjustment(); try rendered(reopenModel)
        try check(reopenModel.settings.exposure == 2.5,
                  "First undo restores the prior recovered 2.5 edit")
        reopenModel.undoAdjustment(); try rendered(reopenModel)
        try check(reopenModel.settings.exposure == 1.25 && reopenModel.committedEdit?.state?.settings.exposure == 1.25,
                  "Second undo after post-failure edit restores pre-existing 1.25, not nil")

        let migPhoto = dir.appendingPathComponent("migration-reset-fail.png")
        try FileManager.default.copyItem(at: photo, to: migPhoto)
        let migEditsDir = dir.appendingPathComponent("mig-edits")
        let migStore = try MacEditPersistence(directory: migEditsDir)
        var oldSettings = Adjustments(); oldSettings.processing = .c5; oldSettings.exposure = 0.8
        let oldState = MacPhotoEditState(settings: oldSettings, filmID: "")
        try migStore.save(migPhoto, state: oldState)
        var migratedSettings = oldSettings; migratedSettings.processing = .v3; migratedSettings.exposure = 0.9
        let quality = ProcessingMigrationQuality(rgbRMSE: 0.001, p99Error: 0.002, worstTileRMSE: 0.002, detailRMSE: 0.001, evaluations: 24)
        _ = try migStore.commitProcessingMigration(
            expected: try migStore.readState(for: migPhoto),
            candidate: MacPhotoEditState(settings: migratedSettings, filmID: ""),
            quality: quality
        )
        let migModel = EditorModel(lookDirectory: reopenLooksDir, editDirectory: migEditsDir, batchDirectory: reopenBatchDir)
        migModel.editStore = try MacEditPersistence(directory: migEditsDir, writeData: { _, _ in
            throw CocoaError(.fileWriteOutOfSpace)
        })
        migModel.open(migPhoto); try rendered(migModel)
        try check(migModel.processingMigrationReceipt?.status == .migrated,
                  "Migration receipt loaded on reopen")
        guard case .prepared(let preparedReset) = migModel.prepareReset(scope: .all) else {
            throw NSError(domain: "Expected .prepared reset", code: 1)
        }
        try check(migModel.commitReset(preparedReset), "All reset commits to model")
        try check(migModel.saveEditsAsync(), "All reset enqueues async commit optimistically")
        try check(!migModel.saveEdits(), "Flush reports failure for async reset-all")
        try check(migModel.processingMigrationReceipt?.status == .migrated &&
                  migModel.pendingAllResetRevision == migModel.editRevision &&
                  migModel.committedEdit?.state?.settings.exposure == 0.9,
                  "Failed async reset-all restores processingMigrationReceipt, pendingAllResetRevision, and committedEdit")

        let runloopDir = dir.appendingPathComponent("runloop-split-brain")
        let runloopEditsDir = runloopDir.appendingPathComponent("edits")
        try FileManager.default.createDirectory(at: runloopDir, withIntermediateDirectories: true)
        let runloopPhoto = runloopDir.appendingPathComponent("runloop.png")
        try FileManager.default.copyItem(at: photo, to: runloopPhoto)
        let runloopModel = EditorModel(lookDirectory: looksDir, editDirectory: runloopEditsDir, batchDirectory: batchDir)
        let rlLock = NSLock()
        var rlWriteAttempts = 0
        runloopModel.editStore = try MacEditPersistence(directory: runloopEditsDir, writeData: { data, url in
            rlLock.lock(); rlWriteAttempts += 1; let idx = rlWriteAttempts; rlLock.unlock()
            if idx == 1 { throw CocoaError(.fileWriteOutOfSpace) }
            try data.write(to: url, options: .atomic)
        })
        runloopModel.open(runloopPhoto); try rendered(runloopModel)
        runloopModel.settings.exposure = 1.0
        runloopModel.edited()
        try check(runloopModel.saveEditsAsync(), "First async edit enqueues optimistically")
        runloopModel.editStore?.waitForPendingIO()
        runloopModel.settings.exposure = 2.0
        runloopModel.edited()
        try check(runloopModel.saveEditsAsync(), "Second async edit enqueues before RunLoop.main drains A1")
        let rlDeadline = Date().addingTimeInterval(5)
        while runloopModel.hasPendingEditCommits && Date() < rlDeadline {
            RunLoop.main.run(mode: .default, before: Date().addingTimeInterval(0.005))
        }
        let diskAfterRunLoop = try MacEditPersistence(directory: runloopEditsDir).state(for: runloopPhoto)?.settings.exposure
        try check(!runloopModel.hasPendingEditCommits &&
                  runloopModel.committedEdit?.state?.settings.exposure == diskAfterRunLoop &&
                  runloopModel.adjustmentSession?.knownRecord(forPath: runloopPhoto.resolvingSymlinksInPath().standardizedFileURL.path)?.state?.settings.exposure == diskAfterRunLoop &&
                  diskAfterRunLoop == 2.0 &&
                  runloopModel.adjustmentSession?.transactions.count == 1,
                  "EditorModel RunLoop pre-drain async failure never split-brains committedEdit vs disk")

        let maskDir = dir.appendingPathComponent("save-edits-mask")
        let maskEditsDir = maskDir.appendingPathComponent("edits")
        try FileManager.default.createDirectory(at: maskDir, withIntermediateDirectories: true)
        let maskPhoto = maskDir.appendingPathComponent("mask.png")
        try FileManager.default.copyItem(at: photo, to: maskPhoto)
        let maskModel = EditorModel(lookDirectory: looksDir, editDirectory: maskEditsDir, batchDirectory: batchDir)
        let maskLock = NSLock()
        var maskWriteAttempts = 0
        maskModel.editStore = try MacEditPersistence(directory: maskEditsDir, writeData: { data, url in
            maskLock.lock(); maskWriteAttempts += 1; let idx = maskWriteAttempts; maskLock.unlock()
            if idx == 1 { throw CocoaError(.fileWriteOutOfSpace) }
            try data.write(to: url, options: .atomic)
        })
        maskModel.open(maskPhoto); try rendered(maskModel)
        maskModel.settings.exposure = 1.2
        maskModel.edited()
        try check(maskModel.saveEditsAsync(), "Transient failing async edit enqueues")
        maskModel.editStore?.waitForPendingIO()
        try check(!maskModel.saveEdits() && maskModel.dirty && maskModel.saveError != nil,
                  "saveEdits() preserves flushedOK == false and saveError instead of masking via synchronous retry")
        try check((try MacEditPersistence(directory: maskEditsDir).state(for: maskPhoto)) == nil,
                  "Disk stays unmodified when saveEdits() surfaces undrained async flush failure")
        try check(maskModel.saveEdits() && !maskModel.dirty && maskModel.saveError == nil &&
                  (try MacEditPersistence(directory: maskEditsDir).state(for: maskPhoto)?.settings.exposure == 1.2),
                  "Subsequent explicit saveEdits() retry after flush failure succeeds cleanly")

        let staleDir = dir.appendingPathComponent("stale-a2-clobber")
        let staleEditsDir = staleDir.appendingPathComponent("edits")
        try FileManager.default.createDirectory(at: staleDir, withIntermediateDirectories: true)
        let stalePhoto = staleDir.appendingPathComponent("stale.png")
        let stalePhotoB = staleDir.appendingPathComponent("stale-b.png")
        try FileManager.default.copyItem(at: photo, to: stalePhoto)
        try FileManager.default.copyItem(at: photo, to: stalePhotoB)
        let staleModel = EditorModel(lookDirectory: looksDir, editDirectory: staleEditsDir, batchDirectory: batchDir)
        let staleLock = NSLock()
        var staleAttempts = 0
        let a1Entered = DispatchSemaphore(value: 0)
        let a1Release = DispatchSemaphore(value: 0)
        let b1Entered = DispatchSemaphore(value: 0)
        let b1Release = DispatchSemaphore(value: 0)
        staleModel.editStore = try MacEditPersistence(directory: staleEditsDir, writeData: { data, url in
            staleLock.lock(); staleAttempts += 1; let idx = staleAttempts; staleLock.unlock()
            if idx == 1 {
                a1Entered.signal()
                a1Release.wait()
                throw CocoaError(.fileWriteOutOfSpace)
            }
            if idx == 2 {
                b1Entered.signal()
                b1Release.wait()
            }
            try data.write(to: url, options: .atomic)
        })
        staleModel.open(stalePhoto); try rendered(staleModel)
        staleModel.settings.exposure = 1.0; staleModel.edited()
        try check(staleModel.saveEditsAsync(), "Stale-clobber A1 enqueues")
        try check(a1Entered.wait(timeout: .now() + 5) == .success, "Stale-clobber A1 entered ioQueue")

        var bSettings = Adjustments(); bSettings.exposure = 0.5
        try staleModel.editStore!.enqueueSaveState(identity: try OriginalFileIdentity(stalePhotoB),
                                                   state: MacPhotoEditState(settings: bSettings, filmID: ""))
        staleModel.settings.exposure = 2.0; staleModel.edited()
        try check(staleModel.saveEditsAsync(), "Stale-clobber A2 enqueues behind B1")
        a1Release.signal()
        try check(b1Entered.wait(timeout: .now() + 5) == .success, "Stale-clobber B1 pauses ioQueue")

        let staleDeadline = Date().addingTimeInterval(5)
        while staleModel.saveError == nil && Date() < staleDeadline {
            RunLoop.main.run(mode: .default, before: Date().addingTimeInterval(0.005))
        }
        try check(staleModel.saveError != nil && staleModel.committedEdit?.state == nil, "A1 failure drains cleanly")

        staleModel.settings.exposure = 3.0; staleModel.edited()
        try check(staleModel.saveEditsAsync(), "Stale-clobber A3 enqueues after A1 rollback")
        b1Release.signal()
        let postA3Deadline = Date().addingTimeInterval(5)
        while staleModel.hasPendingEditCommits && Date() < postA3Deadline {
            RunLoop.main.run(mode: .default, before: Date().addingTimeInterval(0.005))
        }
        try check(!staleModel.hasPendingEditCommits && staleModel.saveEdits() &&
                  staleModel.saveError == nil && !staleModel.dirty &&
                  staleModel.committedEdit?.state?.settings.exposure == 3.0 &&
                  (try MacEditPersistence(directory: staleEditsDir).state(for: stalePhoto)?.settings.exposure == 3.0),
                  "Stale rolled-back A2 completion does not clobber newer A3 saveError or committedEdit")

        let inv5Dir = dir.appendingPathComponent("inv5-predrain-double-fail")
        let inv5EditsDir = inv5Dir.appendingPathComponent("edits")
        try FileManager.default.createDirectory(at: inv5Dir, withIntermediateDirectories: true)
        let inv5Photo = inv5Dir.appendingPathComponent("inv5.png")
        try FileManager.default.copyItem(at: photo, to: inv5Photo)
        let inv5Model = EditorModel(lookDirectory: looksDir, editDirectory: inv5EditsDir, batchDirectory: batchDir)
        let inv5Lock = NSLock()
        var inv5FailWrites = false
        inv5Model.editStore = try MacEditPersistence(directory: inv5EditsDir, writeData: { data, url in
            inv5Lock.lock(); let fail = inv5FailWrites; inv5Lock.unlock()
            if fail { throw CocoaError(.fileWriteOutOfSpace) }
            try data.write(to: url, options: .atomic)
        })
        inv5Model.open(inv5Photo); try rendered(inv5Model)
        inv5Model.settings.exposure = 0.5; inv5Model.edited()
        try check(inv5Model.saveEdits(), "INV-5 baseline exposure 0.5 saved")

        inv5Lock.lock(); inv5FailWrites = true; inv5Lock.unlock()
        inv5Model.settings.exposure = 1.0; inv5Model.edited()
        try check(inv5Model.saveEditsAsync(), "INV-5 C1 enqueues optimistically")
        inv5Model.editStore?.waitForPendingIO()

        inv5Model.settings.exposure = 2.0; inv5Model.edited()
        try check(inv5Model.saveEditsAsync(), "INV-5 C2 enqueues while C1 failure awaits delivery")
        try check(!inv5Model.saveEdits(), "INV-5 flush reports failure across C1 and C2")
        try check(inv5Model.committedEdit?.state?.settings.exposure == 0.5 &&
                  inv5Model.dirty &&
                  inv5Model.saveError != nil &&
                  !inv5Model.hasPendingEditCommits &&
                  (try MacEditPersistence(directory: inv5EditsDir).state(for: inv5Photo)?.settings.exposure == 0.5),
                  "INV-5 C2 rolls back committedEdit to 0.5, marks dirty, surfaces saveError, and drains tokens after C1 pre-delivery failure")
    }

    static func curveNavigationChecks(root: URL, photo: URL) throws {
        let model = EditorModel(lookDirectory: root.appendingPathComponent("curve-looks"),
            editDirectory: root.appendingPathComponent("curve-edits"), batchDirectory: root.appendingPathComponent("curve-batch"))
        model.open(photo); try rendered(model)
        model.settings.curveSettings = .identity; try check(model.saveEdits(), "curve mode saves")
        let before = model.settings, count = model.adjustmentSession!.transactions.count
        for collapse in [false, true] {
            model.selectAdjustmentTool(.toneCurve)
            model.setInteracting(true); model.settings.curveSettings = .identity.inserting(x: 0.5, y: 0.7)
            if collapse { model.selectAdjustmentGroup(.light) } else { model.selectAdjustmentTool(.exposure) }
            try check(model.settings == before && !model.scheduler.interacting && model.interactionEntry == nil &&
                model.adjustmentSession!.transactions.count == count,
                "curve navigation cancels before changing the tool or collapsing its group")
        }
        model.selectAdjustmentTool(.exposure)
        model.setInteracting(true); model.settings.exposure = 0.4; model.setInteracting(false)
        try check(model.adjustmentSession!.transactions.count == count + 1 && model.settings.curveSettings == .identity,
            "the next tool creates its own history entry after curve cancellation")
        model.undoAdjustment(); try rendered(model)
        try check(model.settings == before, "undo of the next tool retains the saved curve")

        // 旧 S 曲线照片：未动前像素与存档不变；点 5 节点不移动不换算不记撤销；拖动或点空白加点与换算合成一步撤销，撤销后数值与像素均回原样
        let legacyPhoto = root.appendingPathComponent("legacy-scurve.png")
        var gradPixels = [UInt8]()
        for y in 0..<8 {
            for x in 0..<16 {
                if (7...9).contains(x) && (3...5).contains(y) {
                    gradPixels.append(contentsOf: [128, 128, 128])
                } else {
                    let v = UInt8(min(255, x * 16 + y))
                    gradPixels.append(contentsOf: [v, UInt8(max(0, Int(v) - 10)), UInt8(min(255, Int(v) + 12))])
                }
            }
        }
        let gradImage = CGImage(
            width: 16, height: 8, bitsPerComponent: 8, bitsPerPixel: 24, bytesPerRow: 48,
            space: CGColorSpace(name: CGColorSpace.sRGB)!,
            bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.none.rawValue),
            provider: CGDataProvider(data: Data(gradPixels) as CFData)!,
            decode: nil, shouldInterpolate: false, intent: .defaultIntent
        )!
        let gradDest = CGImageDestinationCreateWithURL(legacyPhoto as CFURL, "public.png" as CFString, 1, nil)!
        CGImageDestinationAddImage(gradDest, gradImage, nil)
        guard CGImageDestinationFinalize(gradDest) else { fatalError("legacy gradient fixture") }

        let legacyEditsDir = root.appendingPathComponent("legacy-curve-edits")
        let preLegacyStore = try MacEditPersistence(directory: legacyEditsDir)
        var legacyInit = Adjustments()
        legacyInit.toneCurve = 0.45
        try preLegacyStore.save(legacyPhoto, state: MacPhotoEditState(settings: legacyInit, filmID: ""))

        let legacyModel = EditorModel(
            lookDirectory: root.appendingPathComponent("legacy-curve-looks"),
            editDirectory: legacyEditsDir,
            batchDirectory: root.appendingPathComponent("legacy-curve-batch")
        )
        legacyModel.open(legacyPhoto)
        try rendered(legacyModel)
        let origLegacyPixels = legacyModel.result!.image.dataProvider!.data! as Data
        let origSavedSettings = try MacEditPersistence(directory: legacyEditsDir).state(for: legacyPhoto)?.settings
        try check(abs(legacyModel.settings.toneCurve - 0.45) < 1e-12 &&
                  legacyModel.settings.curveSettings.mode == .legacy &&
                  origSavedSettings == legacyInit &&
                  legacyModel.adjustmentSession!.transactions.isEmpty,
                  "Opening legacy S-curve photo preserves exact legacy state and zero history")

        let session = ToneCurveInputSession()
        var selectedIdx: Int? = nil
        func syncLegacySession() {
            let spec = AdjustmentParameter.toneCurve.spec(for: legacyModel.settings, isRaw: false)
            let pct = spec.displayValue(AdjustmentParameter.toneCurve.value(from: legacyModel.settings))
            session.configure(ToneCurveInputConfiguration(
                read: { legacyModel.settings.editingCurveSettings },
                selected: selectedIdx,
                scope: "legacy.rgb",
                fine: false,
                enabled: true,
                isHDR: false,
                readLegacyPercent: { pct },
                clearLegacy: { legacyModel.settings.set(.toneCurve, to: 0) },
                evaluateY: { curve, x in
                    curve.sampledPointCurveValue(at: x, channel: .rgb, legacyPercent: pct, isHDR: false)
                },
                isCurrent: { true },
                prepare: { true },
                begin: { legacyModel.setInteracting(true); return true },
                select: { selectedIdx = $0 },
                change: { legacyModel.settings.editingCurveSettings = $0 },
                end: { legacyModel.setInteracting(false) },
                cancel: { legacyModel.cancelAdjustmentInteraction() }
            ))
        }

        let convertedNodes = ToneCurveShape.fromLegacySCurve(percent: 45, isHDR: false).points
        let node1 = convertedNodes[1] // (0.25, p1)

        // 1) 点在 5 个节点之一但不移动就松开：不换算、不记撤销、像素不变
        syncLegacySession()
        try check(session.begin(x: node1.x, y: node1.y, toleranceX: 0.04, toleranceY: 0.04),
                  "Stationary click on legacy 5-node begins armed session")
        session.move(x: node1.x, y: node1.y)
        session.end()
        try check(abs(legacyModel.settings.toneCurve - 0.45) < 1e-12 &&
                  legacyModel.settings.curveSettings.mode == .legacy &&
                  legacyModel.adjustmentSession!.transactions.isEmpty &&
                  (legacyModel.result!.image.dataProvider!.data! as Data) == origLegacyPixels,
                  "Clicking legacy S-curve node without moving neither converts nor records Undo")

        // 2) 点在节点上并拖动：换算成 5 点并应用拖动，只占 1 步撤销；撤销 1 步后 S 曲线数值与渲染像素完全回到原样
        syncLegacySession()
        _ = session.begin(x: node1.x, y: node1.y, toleranceX: 0.04, toleranceY: 0.04)
        session.move(x: node1.x, y: max(0.02, node1.y - 0.08))
        session.end()
        try check(legacyModel.saveEdits(), "Converted 5-point edit saves cleanly")
        try rendered(legacyModel)
        let editedPixels = legacyModel.result!.image.dataProvider!.data! as Data
        try check(abs(legacyModel.settings.toneCurve) < 1e-12 &&
                  legacyModel.settings.curveSettings.mode == .custom &&
                  legacyModel.settings.curveSettings.points.count == 5 &&
                  legacyModel.adjustmentSession!.transactions.count == 1 &&
                  editedPixels != origLegacyPixels,
                  "First drag on legacy S-curve merges 5-point conversion and user edit into 1 Undo transaction")

        legacyModel.undoAdjustment()
        try rendered(legacyModel)
        try check(abs(legacyModel.settings.toneCurve - 0.45) < 1e-12 &&
                  legacyModel.settings.curveSettings.mode == .legacy &&
                  !legacyModel.canUndoAdjustment &&
                  (legacyModel.result!.image.dataProvider!.data! as Data) == origLegacyPixels,
                  "Single Undo restores legacy S-curve scalar and exact rendered pixels")

        // 3) 点在空白处加点（即使未拖动）：算改动，换算为 5+1=6 点并记 1 步撤销；单步撤销同样恢复原样
        syncLegacySession()
        try check(session.begin(x: 0.38, y: 0.35, toleranceX: 0.04, toleranceY: 0.04),
                  "Clicking empty space on legacy S-curve inserts point and converts")
        session.end()
        try check(legacyModel.saveEdits(), "Empty-space insert on legacy S-curve saves")
        try rendered(legacyModel)
        try check(abs(legacyModel.settings.toneCurve) < 1e-12 &&
                  legacyModel.settings.curveSettings.mode == .custom &&
                  legacyModel.settings.curveSettings.points.count == 6 &&
                  legacyModel.canUndoAdjustment,
                  "Clicking empty space on legacy S-curve converts and adds point as 1 edit")
        legacyModel.undoAdjustment()
        try rendered(legacyModel)
        try check(abs(legacyModel.settings.toneCurve - 0.45) < 1e-12 &&
                  legacyModel.settings.curveSettings.mode == .legacy &&
                  (legacyModel.result!.image.dataProvider!.data! as Data) == origLegacyPixels,
                  "Single Undo after empty-space add on legacy S-curve restores scalar and pixels")

        // 4) 照片上的目标调整：命中旧 S 曲线 5 节点之一后拖开再拖回起点松手，画面与“只做了 5 点换算”完全一致，一步撤销回原样；换照片保持目标工具开启
        let refPhoto = root.appendingPathComponent("legacy-scurve-5pt-ref.png")
        try FileManager.default.copyItem(at: legacyPhoto, to: refPhoto)
        let refEditsDir = root.appendingPathComponent("legacy-curve-5pt-ref-edits")
        let refStore = try MacEditPersistence(directory: refEditsDir)
        var fivePointOnlySettings = legacyInit
        fivePointOnlySettings.toneCurve = 0
        fivePointOnlySettings.curveSettings = ToneCurveSettings(
            mode: .custom,
            points: ToneCurveShape.fromLegacySCurve(percent: 45, isHDR: false).points
        )
        try refStore.save(refPhoto, state: MacPhotoEditState(settings: fivePointOnlySettings, filmID: ""))
        let refModel = EditorModel(
            lookDirectory: root.appendingPathComponent("legacy-curve-5pt-ref-looks"),
            editDirectory: refEditsDir,
            batchDirectory: root.appendingPathComponent("legacy-curve-5pt-ref-batch")
        )
        refModel.open(refPhoto)
        try rendered(refModel)
        let pureFivePointPixels = refModel.result!.image.dataProvider!.data! as Data
        try check(pureFivePointPixels != origLegacyPixels,
                  "5-point cubic spline conversion produces distinct inter-node pixels from 4-segment legacy polyline")

        legacyModel.selectAdjustmentTool(.toneCurve)
        if !legacyModel.isAdjustmentToolExpanded(.toneCurve) {
            legacyModel.toggleAdjustmentTool(.toneCurve)
        }
        legacyModel.curveTargetEnabled = true
        legacyModel.curveTargetChannel = .rgb
        legacyModel.curveTargetParametric = false
        try check(legacyModel.curveTargetActive, "curveTargetActive is armed on toneCurve panel")

        func waitCurveTargetSample() throws {
            let deadline = Date().addingTimeInterval(30)
            while legacyModel.curveTargetInteraction.isWaiting && Date() < deadline {
                RunLoop.main.run(until: Date().addingTimeInterval(0.02))
            }
            try check(!legacyModel.curveTargetInteraction.isWaiting &&
                      legacyModel.curveTargetNotice == nil &&
                      legacyModel.curveTargetInteraction.selection != nil,
                      "curve target sampling completes with usable selection")
        }

        let txBeforeTarget = legacyModel.adjustmentSession!.transactions.count
        legacyModel.beginCurveTarget(CGPoint(x: 0.5, y: 0.5))
        try waitCurveTargetSample()
        legacyModel.endCurveTarget()
        try rendered(legacyModel)
        try check(abs(legacyModel.settings.toneCurve - 0.45) < 1e-12 &&
                  legacyModel.settings.curveSettings.mode == .legacy &&
                  legacyModel.adjustmentSession!.transactions.count == txBeforeTarget &&
                  (legacyModel.result!.image.dataProvider!.data! as Data) == origLegacyPixels,
                  "Stationary curve target click on legacy 5-node does not convert or record history")

        legacyModel.beginCurveTarget(CGPoint(x: 0.5, y: 0.5))
        try waitCurveTargetSample()
        legacyModel.moveCurveTarget(12)
        legacyModel.moveCurveTarget(0)
        legacyModel.endCurveTarget()
        try check(legacyModel.saveEdits(), "Curve target drag-and-return-to-zero saves converted 5-point curve")
        try rendered(legacyModel)
        try check(abs(legacyModel.settings.toneCurve) < 1e-12 &&
                  legacyModel.settings.curveSettings.mode == .custom &&
                  legacyModel.settings.curveSettings.points == fivePointOnlySettings.curveSettings.points &&
                  legacyModel.adjustmentSession!.transactions.count == txBeforeTarget + 1 &&
                  (legacyModel.result!.image.dataProvider!.data! as Data) == pureFivePointPixels,
                  "Curve target drag away and back to zero preserves converted 5-point curve and matches pure 5-point render")

        legacyModel.undoAdjustment()
        try rendered(legacyModel)
        try check(abs(legacyModel.settings.toneCurve - 0.45) < 1e-12 &&
                  legacyModel.settings.curveSettings.mode == .legacy &&
                  !legacyModel.canUndoAdjustment && legacyModel.canRedoAdjustment &&
                  (legacyModel.result!.image.dataProvider!.data! as Data) == origLegacyPixels,
                  "Single Undo after curve target drag-and-return-to-zero restores legacy S-curve scalar and pixels")

        legacyModel.open(photo)
        try rendered(legacyModel)
        try check(legacyModel.curveTargetEnabled,
                  "Switching photos leaves curveTargetEnabled active just like hslTargetEnabled")
    }

    static func hslTargetChecks(root: URL, second: URL) throws {
        let photo = root.appendingPathComponent("hsl-target.png")
        let pixels: [UInt8] = Array(repeating: [204, 102, 51], count: 8 * 6).flatMap { $0 }
        let image = CGImage(width: 8, height: 6, bitsPerComponent: 8, bitsPerPixel: 24, bytesPerRow: 24,
            space: CGColorSpace(name: CGColorSpace.sRGB)!, bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.none.rawValue),
            provider: CGDataProvider(data: Data(pixels) as CFData)!, decode: nil, shouldInterpolate: false, intent: .defaultIntent)!
        let destination = CGImageDestinationCreateWithURL(photo as CFURL, "public.png" as CFString, 1, nil)!
        CGImageDestinationAddImage(destination, image, nil)
        guard CGImageDestinationFinalize(destination) else { fatalError("fixture") }
        let model = EditorModel(lookDirectory: root.appendingPathComponent("hsl-looks"),
            editDirectory: root.appendingPathComponent("hsl-edits"), batchDirectory: root.appendingPathComponent("hsl-batch"))
        model.open(photo); try rendered(model); model.selectAdjustmentTool(.hsl); model.hslTargetEnabled = true
        func sampled() throws {
            let deadline = Date().addingTimeInterval(30)
            while model.hslTargetInteraction.isWaiting && Date() < deadline { RunLoop.main.run(until: Date().addingTimeInterval(0.02)) }
            try check(!model.hslTargetInteraction.isWaiting, "target sampling completes")
        }
        model.beginHSLTarget(CGPoint(x: 0.5, y: 0.5)); model.moveHSLTarget(20); model.endHSLTarget()
        try sampled(); try rendered(model)
        try check(model.adjustmentSession!.transactions.count == 1 && !model.settings.hslSettings.isIdentity,
            "release before native sample creates exactly one durable HSL edit")
        let point = model.hslTargetPoint
        let beforeKeys = model.settings.hslSettings
        model.busy = true
        model.keyHSLTarget(1); model.keyHSLTarget(1); model.keyHSLTarget(1)
        try check(model.hslTargetPoint == point, "Keyboard repeats preserve the sample point while preview is busy")
        model.refreshBusy(); try sampled(); try rendered(model)
        try check(model.adjustmentSession!.transactions.count == 2, "Buffered keyboard repeats form one HSL history transaction")
        let keySample = model.hslTargetInteraction.selection!
        for channel in 0..<8 {
            let expected = min(100, max(-100, beforeKeys.value(model.hslTargetAxis, channel: channel) + 3 * keySample.weights[channel]))
            try check(abs(model.settings.hslSettings.value(model.hslTargetAxis, channel: channel) - expected) < 0.000001,
                "Keyboard repeats apply every weighted step to channel \(channel)")
        }
        model.undoAdjustment(); try rendered(model)
        let targetHistoryCount = model.adjustmentSession!.transactions.count
        let saved = model.settings
        model.beginHSLTarget(CGPoint(x: 0.5, y: 0.5)); try sampled()
        model.moveHSLTarget(50); model.cancelHSLTarget(); model.endHSLTarget(); try rendered(model)
        try check(model.settings == saved && model.adjustmentSession!.transactions.count == targetHistoryCount,
            "native target cancellation restores before without a second history item")
        model.undoAdjustment(); try rendered(model)
        try check(model.settings.hslSettings.isIdentity, "target undo restores all HSL channels")
        model.redoAdjustment(); try rendered(model)
        try check(model.settings == saved, "target redo restores frozen weighted values")
        model.beginHSLTarget(CGPoint(x: 0.5, y: 0.5)); model.moveHSLTarget(10); model.open(second); try rendered(model)
        try check(model.settings.hslSettings.isIdentity && !model.hslTargetInteraction.isWaiting,
            "source switch discards a pending native target sample")
        model.selectAdjustmentTool(.hsl); model.hslTargetEnabled = true
        model.beginHSLTarget(CGPoint(x: 0.5, y: 0.5))
        try check(model.referenceSource(second).hdrFingerprint == nil && model.hslTargetNotice != .stale &&
            model.hslTargetInteraction.isWaiting, "an accepted preview without a gain map stays current for target sampling")
        try sampled(); model.endHSLTarget(); try rendered(model)
        try FileManager.default.setAttributes([.modificationDate: Date().addingTimeInterval(60)], ofItemAtPath: second.path)
        model.beginHSLTarget(CGPoint(x: 0.5, y: 0.5))
        try check(model.hslTargetNotice == .stale && !model.hslTargetInteraction.isWaiting,
            "a rewritten source without a gain map still reports a changed preview")
    }

    static func presetChecks(root: URL, first: URL, second: URL) throws {
        let directory = root.appendingPathComponent("preset-edits")
        let model = EditorModel(lookDirectory: root.appendingPathComponent("preset-looks"), editDirectory: directory,
            batchDirectory: root.appendingPathComponent("preset-batch"), presetDirectory: root.appendingPathComponent("preset-library"))
        model.open(first); try rendered(model)
        model.settings.exposure = 0.7; try check(model.saveEdits(), "preset source is committed")
        let clipboard = try model.copyAdjustments(scope: .custom([.contrast]))
        let count = model.adjustmentSession!.transactions.count
        let payload = try model.capturePresetAdjustments(scope: .custom([.exposure]))
        let preset = try model.presetStore.create(name: "Native preset", payload: payload)
        try check(model.adjustmentClipboard == clipboard && model.adjustmentSession!.clipboard == clipboard &&
            model.adjustmentSession!.transactions.count == count, "native preset save preserves both clipboard and photo history")
        try check(model.beginGeometryDraft(), "preset fixture enters a geometry draft")
        try rendered(model); model.updateGeometryDraft { $0.cropWidth = 0.8 }
        model.requestAdjustmentSheet(.presets)
        try check(model.adjustmentSheet == .presets && model.geometryDraft != nil && !model.geometryDraftDeparturePending,
            "opening preset management does not apply or discard a photo draft")
        var continued = false
        model.preparePresetAction { continued = true }
        try check(model.geometryDraftDeparturePending && !continued, "preset save waits for the shared geometry decision")
        model.resolveGeometryDraftDeparture(.stay)
        try check(!continued && model.geometryDraft != nil, "Continue Editing cancels the preset action and preserves its draft")
        model.preparePresetAction { continued = true }
        model.resolveGeometryDraftDeparture(.discard)
        try check(continued && model.geometryDraft == nil && model.adjustmentSession!.transactions.count == count,
            "Discard then preset capture uses committed values without adding a geometry history item")
        model.adjustmentSheet = nil
        model.open(second); try rendered(model)
        model.settings.exposure = -0.2; model.settings.saturation = 1.14
        try check(model.saveEdits(), "preset target has independent committed adjustments")
        let operation = try model.prepareAdjustmentPaste(payload: preset.payload, targets: [second], action: .preset)
        model.applyAdjustmentPaste(operation); try rendered(model)
        try check(model.settings.exposure == 0.7 && model.settings.saturation == 1.14 && !model.dirty,
            "native preset apply adopts its conditional receipt and preserves unselected settings")
        try check(model.adjustmentSession!.transactions.last?.action == .preset, "native preset history records its actual action")
        model.undoAdjustment(); try rendered(model)
        try check(model.settings.exposure == -0.2 && model.canRedoAdjustment, "native Undo restores the pre-preset photo")
        model.redoAdjustment(); try rendered(model)
        try check(model.settings.exposure == 0.7, "native Redo restores the same preset component")
        model.settings.exposure = 1.8
        try check(model.saveEdits(), "a later local edit remains saveable before preset capture")
        let beforePresetCaptureHistory = model.adjustmentSession!.transactions.count
        let recaptured = try model.capturePresetAdjustments(scope: .custom([.exposure]))
        try check(recaptured.fields == [.exposure] && model.presetStore.list() == [preset] &&
            model.adjustmentSession!.transactions.count == beforePresetCaptureHistory && model.adjustmentClipboard == clipboard && model.saveError == nil,
            "preset capture uses the current in-memory saved state without a disk revision gate")
        model.editStore = try MacEditPersistence(directory: directory, writeData: { _, _ in throw CocoaError(.fileWriteUnknown) })
        model.settings.exposure = 1.3
        do { _ = try model.capturePresetAdjustments(scope: .custom([.exposure])); throw NSError(domain: "Expected preset source save failure", code: 1) }
        catch AdjustmentTransferError.draftRequiresPreflight {}
        try check(model.dirty && model.saveError != nil && model.adjustmentClipboard == clipboard,
            "failed source persistence blocks preset capture without changing clipboard")
        try check(model.presetStore.list() == [preset], "source save failure does not alter the preset library")
    }

    static func recipeLUTChecks(root: URL, first: URL, second: URL) throws {
        let model = EditorModel(lookDirectory: root.appendingPathComponent("recipe-looks"),
            editDirectory: root.appendingPathComponent("recipe-edits"), batchDirectory: root.appendingPathComponent("recipe-batch"))
        model.open(first); try rendered(model)
        model.selectMasterRecipe(.hamadaDaylightV2); try rendered(model)
        let v5Payload = try model.copyAdjustments(scope: .custom([.look]))
        model.open(second); try rendered(model)
        let beforeV5 = model.settings
        let v5Op = try model.prepareAdjustmentPaste(payload: v5Payload, targets: [second])
        model.applyAdjustmentPaste(v5Op); try rendered(model)
        try check(model.settings.masterRecipeID == nil && model.selectedFilmID.isEmpty,
            "partial v5 white-box recipe look downgrades to neutral")
        try check(model.settings.exposure == beforeV5.exposure && model.settings.hsl == beforeV5.hsl,
            "partial v5 look downgrade does not reapply recipe parameter deltas")

        model.open(first); try rendered(model)
        model.settings.setTransferRecipe("hamada_daylight_v2", settingsVersion: 4)
        try check(model.saveEdits(), "legacy v4 recipe fixture saves")
        let payload = try model.copyAdjustments(scope: .custom([.look]))
        model.open(second); try rendered(model)
        let before = model.settings
        let operation = try model.prepareAdjustmentPaste(payload: payload, targets: [second])
        model.applyAdjustmentPaste(operation); try rendered(model)
        try check(model.settings.masterRecipeID == nil && model.selectedFilmID == "recipe-lut:hamada_daylight_v2",
            "partial legacy v4 recipe look remains an independent LUT")
        try check(model.selectedFilm?.url == MasterRecipe.hamadaDaylightV2.legacyLutURL() && !model.missingFilm,
            "preview and export resolver finds a legacy recipe LUT reference")
        try check(model.settings.exposure == before.exposure && model.settings.hsl == before.hsl,
            "resolving the LUT does not reapply recipe parameter deltas")
        try check(model.prepareBatch() && model.batch?.job.look != nil, "batch export freezes the resolved recipe LUT")
        model.open(first); try rendered(model); model.open(second); try rendered(model)
        try check(model.selectedFilmID == "recipe-lut:hamada_daylight_v2" && model.selectedFilm != nil,
            "saved recipe LUT references restore without selecting a full recipe")
        try check(model.filmChoices.contains { $0.id == model.selectedFilmID }, "independent recipe look has a visible selected film choice")
        model.selectFilm(""); try rendered(model)
        model.selectFilm("recipe-lut:hamada_daylight_v2"); try rendered(model)
        try check(model.selectedFilmID == "recipe-lut:hamada_daylight_v2" && model.settings.masterRecipeID == nil,
            "an encountered independent recipe look can be selected again without recipe deltas")
    }

    static func historyErrorChecks(root: URL, first: URL) throws {
        let directory = root.appendingPathComponent("history-errors")
        let photo = root.appendingPathComponent("history-error-source").appendingPathExtension(first.pathExtension)
        try? FileManager.default.removeItem(at: photo)
        try FileManager.default.copyItem(at: first, to: photo)
        let model = EditorModel(lookDirectory: root.appendingPathComponent("error-looks"), editDirectory: directory,
            batchDirectory: root.appendingPathComponent("error-batch"))
        model.open(photo); try rendered(model)
        model.settings.exposure = 1; try check(model.saveEdits(), "history error fixture saves")
        let modified = try FileManager.default.attributesOfItem(atPath: photo.path)[.modificationDate] as! Date
        try FileManager.default.setAttributes([.modificationDate: modified.addingTimeInterval(60)], ofItemAtPath: photo.path)
        model.undoAdjustment()
        try check(model.saveError == nil && model.adjustmentSheet == .history,
            "keyboard history failure opens history recovery without pretending the photo is unsaved")
        try check(model.pendingAdjustmentHistory?.photo == photo && model.pendingAdjustmentHistory?.undo == true,
            "keyboard recovery retains the single-photo operation scope")
    }

    static func rendered(_ model: EditorModel) throws {
        let deadline = Date().addingTimeInterval(30)
        while model.busy && Date() < deadline { RunLoop.main.run(until: Date().addingTimeInterval(0.02)) }
        try check(!model.busy && model.result != nil && model.error == nil, "native preview completes")
    }

    static func localMaskAndSpotHealChecks(root: URL, first: URL, second: URL) throws {
        let dir = root.appendingPathComponent("local-edits")
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let photoA = dir.appendingPathComponent("photoA.png")
        let photoB = dir.appendingPathComponent("photoB.png")
        try FileManager.default.copyItem(at: first, to: photoA)
        try FileManager.default.copyItem(at: second, to: photoB)

        let model = EditorModel(
            lookDirectory: dir.appendingPathComponent("looks"),
            editDirectory: dir.appendingPathComponent("edits"),
            batchDirectory: dir.appendingPathComponent("batch")
        )
        model.open(photoA)
        try rendered(model)

        model.selectLocalEditMode(.localMasks)
        try check(model.localEditMode == .localMasks, "SDR photo enters localMasks mode")

        let l1 = model.createMaskLayer(kind: .linearGradient)
        let l2 = model.createMaskLayer(kind: .radialGradient)
        try check(l1 != nil && l2 != nil && model.settings.localMaskSettings.layers.count == 2,
                  "Create linear and radial mask layers")

        if let lid = l1?.id {
            let longName = String(repeating: "蒙", count: 60)
            model.renameMaskLayer(id: lid, name: longName)
            let renamed = model.settings.localMaskSettings.layers.first { $0.id == lid }?.name ?? ""
            try check(!renamed.isEmpty && renamed.utf8.count <= LocalMaskLimits.maxNameBytes,
                      "Mask layer inline rename clamps to <= 128 UTF-8 bytes")
            model.toggleMaskLayerEnabled(id: lid)
            try check(model.settings.localMaskSettings.layers.first { $0.id == lid }?.enabled == false,
                      "Eye toggle disables mask layer")
            model.toggleMaskLayerInverted(id: lid)
            try check(model.settings.localMaskSettings.layers.first { $0.id == lid }?.inverted == true,
                      "Invert toggle flips mask layer inverted flag")
            model.moveMaskLayer(id: lid, delta: 1)
            try check(model.settings.localMaskSettings.layers.last?.id == lid,
                      "Reorder moves layer down")
            model.moveMaskLayer(id: lid, delta: -1)
            try check(model.settings.localMaskSettings.layers.first?.id == lid,
                      "Reorder moves layer back up")
        }

        if let lid = l1?.id {
            _ = model.addMaskComponent(kind: .brush, op: .add, toLayerID: lid)
            _ = model.addMaskComponent(kind: .luminanceRange, op: .subtract, toLayerID: lid)
            _ = model.addMaskComponent(kind: .colorRange, op: .intersect, toLayerID: lid)
            _ = model.addMaskComponent(kind: .lowSatProtect, op: .subtract, toLayerID: lid)
            let comps = model.settings.localMaskSettings.layers.first { $0.id == lid }?.components ?? []
            try check(comps.count == 5 && comps[2].op == .subtract && comps[3].op == .intersect,
                      "Mask components support add/subtract/intersect boolean ops across all kinds")
        }
        try rendered(model)

        if let lid = l1?.id,
           let brushComp = model.settings.localMaskSettings.layers.first(where: { $0.id == lid })?.components.first(where: { $0.kind == .brush }) {
            model.selectedMaskLayerID = lid
            model.selectedMaskComponentID = brushComp.id
            try SubjectMaskChecks.wait("earlier edits save") { !model.dirty && !model.hasPendingEditCommits }
            let txBeforeStroke = model.adjustmentSession?.transactions.count ?? 0
            try check(model.beginMaskBrushStroke(at: LocalMaskPoint(x: 0.1, y: 0.1)),
                      "Begin brush stroke succeeds")
            for i in 1..<600 {
                let t = Double(i) / 600.0
                model.appendMaskBrushPoint(LocalMaskPoint(x: 0.1 + 0.8 * t, y: 0.1 + 0.6 * sin(t * 6.0) * 0.2))
            }
            model.endMaskBrushStroke()
            try rendered(model); try SubjectMaskChecks.wait("brush stroke save") { !model.dirty && !model.hasPendingEditCommits }
            let savedLayer = model.settings.localMaskSettings.layers.first { $0.id == lid }
            let savedComp = savedLayer?.components.first { $0.id == brushComp.id }
            let savedPoints = savedComp?.brush.strokes.last?.points.count ?? 0
            let txAfterStroke = model.adjustmentSession?.transactions.count ?? 0
            try check(savedPoints > 1 && savedPoints <= LocalMaskLimits.maxPointsPerStroke,
                      "Brush stroke decimates >512 points to <= \(LocalMaskLimits.maxPointsPerStroke) (got \(savedPoints))")
            try check(txAfterStroke == txBeforeStroke + 1,
                      "Completed brush stroke records a single Undo history transaction")

            model.undoAdjustment()
            try rendered(model)
            let undoLayer = model.settings.localMaskSettings.layers.first { $0.id == lid }
            let afterUndoStrokes = undoLayer?.components.first { $0.id == brushComp.id }?.brush.strokes.count ?? -1
            try check(afterUndoStrokes == 0, "Cmd+Z undo reverts the brush stroke")
            model.redoAdjustment()
            try rendered(model)
            let redoLayer = model.settings.localMaskSettings.layers.first { $0.id == lid }
            let afterRedoStrokes = redoLayer?.components.first { $0.id == brushComp.id }?.brush.strokes.count ?? -1
            try check(afterRedoStrokes == 1, "Cmd+Shift+Z redo restores the brush stroke")
        }

        if let lid = l1?.id,
           let lumComp = model.settings.localMaskSettings.layers.first(where: { $0.id == lid })?.components.first(where: { $0.kind == .luminanceRange }) {
            model.selectedMaskLayerID = lid
            model.selectedMaskComponentID = lumComp.id
            model.maskRangeEyedropperEnabled = true
            try check(model.maskRangeEyedropperActive, "Luminance range eyedropper activates")
            model.sampleLocalMaskRange(atOutputPoint: CGPoint(x: 0.5, y: 0.5))
            let deadline = Date().addingTimeInterval(15)
            while model.maskRangeEyedropperSampling && Date() < deadline {
                RunLoop.main.run(until: Date().addingTimeInterval(0.02))
            }
            try check(!model.maskRangeEyedropperSampling && !model.maskRangeEyedropperEnabled,
                      "Stage-4 luminance range eyedropper completes and disarms")
        }

        model.maskOverlayEnabled = true
        let overlayDeadline = Date().addingTimeInterval(15)
        while model.maskOverlayImage == nil && Date() < overlayDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.02))
        }
        try check(model.maskOverlayImage != nil, "Magenta mask overlay renders asynchronously")

        let radiusBefore = model.maskBrushRadius
        let featherBefore = model.maskBrushFeather
        try check(model.handleLocalEditKeyDown(charactersIgnoringModifiers: "]", modifiers: []),
                  "] key adjusts brush radius")
        try check(model.maskBrushRadius > radiusBefore, "Brush radius increased on ]")
        try check(model.handleLocalEditKeyDown(charactersIgnoringModifiers: "[", modifiers: []),
                  "[ key adjusts brush radius down")
        try check(model.handleLocalEditKeyDown(charactersIgnoringModifiers: "}", modifiers: [.shift]),
                  "Shift+] increases brush feather")
        try check(model.maskBrushFeather > featherBefore, "Brush feather increased on Shift+]")
        try check(!model.handleLocalEditKeyDown(charactersIgnoringModifiers: "o", modifiers: [.command]),
                  "Cmd+O is NOT consumed by overlay shortcut (reserved for Open Photo)")
        try check(model.handleLocalEditKeyDown(charactersIgnoringModifiers: "o", modifiers: []),
                  "Bare O toggles mask overlay")
        try check(!model.maskOverlayEnabled && model.maskOverlayImage == nil,
                  "Toggling overlay off clears cached maskOverlayImage")

        model.selectLocalEditMode(.spotHeal)
        model.spotHealToolMode = .clone
        model.spotHealToolSourceMode = .manual
        try check(model.beginSpotHealGesture(at: SpotHealPoint(x: 0.25, y: 0.25)),
                  "Spot Heal gesture begins")
        for i in 1..<300 {
            let t = Double(i) / 300.0
            model.appendSpotHealPoint(SpotHealPoint(x: 0.25 + 0.4 * t, y: 0.25 + 0.3 * t))
        }
        model.endSpotHealGesture()
        try rendered(model)
        let spotCount = model.settings.spotHealSettings.items.first?.points.count ?? 0
        try check(model.settings.spotHealSettings.items.count == 1 &&
                  model.settings.spotHealSettings.items[0].shape == .stroke &&
                  spotCount <= SpotHealLimits.maxPointsPerStroke,
                  "Spot Heal stroke decimates to <= \(SpotHealLimits.maxPointsPerStroke) points (got \(spotCount))")
        if let sid = model.settings.spotHealSettings.items.first?.id {
            model.updateSpotHealItem(id: sid) { item in
                item.sourceMode = .manual
                item.source = SpotHealPoint(x: 0.75, y: 0.75)
            }
            try check(model.settings.spotHealSettings.items.first?.sourceMode == .manual &&
                      model.settings.spotHealSettings.items.first?.source == SpotHealPoint(x: 0.75, y: 0.75),
                      "Manual source position updates spot heal item")
        }

        model.selectLocalEditMode(.localMasks)
        model.maskOverlayEnabled = true
        let overlayDeadline2 = Date().addingTimeInterval(15)
        while model.maskOverlayImage == nil && Date() < overlayDeadline2 {
            RunLoop.main.run(until: Date().addingTimeInterval(0.02))
        }
        model.reclaimPreviewCaches()
        try check(model.maskOverlayImage == nil, "reclaimPreviewCaches clears cached maskOverlayImage")
        model.maskOverlayEnabled = false
        model.open(photoB)
        try rendered(model)
        try check(model.maskOverlayEnabled, "Photo switch re-enables mask overlay display")
        try check(model.maskOverlayImage == nil && model.settings.localMaskSettings.isEmpty,
                  "Photo switch resets overlay cache and switches cleanly")
        model.settings.hdr = HDRSettings()
        try check(model.localEditMode == .none && model.createMaskLayer(kind: .brush) == nil,
                  "HDR mode rejects/disables local mask edits")

        model.open(photoA)
        try rendered(model)
        let savedPref = UserDefaults.standard.string(forKey: InspectorExpansionMode.preferenceKey)
        defer {
            if let savedPref {
                UserDefaults.standard.set(savedPref, forKey: InspectorExpansionMode.preferenceKey)
            } else {
                UserDefaults.standard.removeObject(forKey: InspectorExpansionMode.preferenceKey)
            }
        }
        model.setInspectorExpansionMode(.exclusive, persist: false)
        model.selectAdjustmentGroup(.light)
        model.selectAdjustmentGroup(.color)
        try check(model.isAdjustmentGroupExpanded(.color) && !model.isAdjustmentGroupExpanded(.light),
                  "Exclusive mode collapses prior group on switch")

        model.setInspectorExpansionMode(.multiByType, persist: false)
        model.selectAdjustmentGroup(.looks)
        model.selectAdjustmentGroup(.light)
        model.toggleAdjustmentTool(.toneCurve)
        model.toggleAdjustmentTool(.hsl)
        model.toggleAdjustmentTool(.pointColor)
        model.toggleAdjustmentTool(.halation)
        model.toggleAdjustmentTool(.bloom)
        try check(model.isAdjustmentGroupExpanded(.looks) &&
                  model.isAdjustmentGroupExpanded(.light) &&
                  model.isAdjustmentGroupExpanded(.color) &&
                  model.isAdjustmentGroupExpanded(.effects),
                  "Multi-expand keeps Looks, Light, Color, and Effects open together")
        try check(model.isAdjustmentToolExpanded(.whiteBalance) &&
                  model.isAdjustmentToolExpanded(.hsl) &&
                  model.isAdjustmentToolExpanded(.pointColor) &&
                  model.isAdjustmentToolExpanded(.toneCurve) &&
                  model.isAdjustmentToolExpanded(.halation) &&
                  model.isAdjustmentToolExpanded(.bloom),
                  "Multi-expand keeps nested tools and promoted halation/bloom tools open simultaneously")

        model.hslTargetEnabled = true
        try check(model.hslTargetEnabled && model.hslTargetActive, "HSL target probe activates while co-expanded")
        model.curveTargetEnabled = true
        try check(model.curveTargetEnabled && model.curveTargetActive && !model.hslTargetEnabled,
                  "Enabling curve target probe automatically disables HSL target probe")
        model.pointColorEyedropperEnabled = true
        try check(model.pointColorEyedropperEnabled && model.pointColorEyedropperActive && !model.curveTargetEnabled,
                  "Enabling point color eyedropper automatically disables curve target probe")
        model.toggleAdjustmentTool(.pointColor)
        try check(!model.isAdjustmentToolExpanded(.pointColor) && !model.pointColorEyedropperEnabled &&
                  model.isAdjustmentToolExpanded(.hsl) && model.isAdjustmentToolExpanded(.toneCurve),
                  "Collapsing owning panel disables its probe without collapsing sibling tools")

        model.selectLocalEditMode(.localMasks)
        try check(!model.isAdjustmentGroupExpanded(.color) && !model.isAdjustmentGroupExpanded(.light),
                  "Local Masks modal suspends global panels")
        model.selectLocalEditMode(.spotHeal)
        model.selectLocalEditMode(.none)
        try check(model.isAdjustmentGroupExpanded(.looks) &&
                  model.isAdjustmentGroupExpanded(.light) &&
                  model.isAdjustmentGroupExpanded(.color) &&
                  model.isAdjustmentToolExpanded(.hsl) &&
                  model.isAdjustmentToolExpanded(.toneCurve) &&
                  model.isAdjustmentToolExpanded(.halation) &&
                  model.isAdjustmentToolExpanded(.bloom),
                  "Exiting chained LocalMasks -> SpotHeal modal restores original co-expanded set")

        model.showQuickPresets()
        try check(model.quickPresetsVisible && !model.isAdjustmentGroupExpanded(.color),
                  "Quick Presets remains modal-exclusive")
        model.closeQuickPresets()
        try check(!model.quickPresetsVisible && model.isAdjustmentGroupExpanded(.color) && model.isAdjustmentGroupExpanded(.light),
                  "Closing Quick Presets restores co-expanded groups")

        try check(model.beginGeometryDraft(tab: .crop), "Geometry draft starts cleanly from multi-expand")
        try check(model.isAdjustmentGroupExpanded(.geometry) && !model.isAdjustmentGroupExpanded(.color),
                  "Geometry draft is modal-exclusive")
        model.cancelGeometryDraft()
        try check(model.geometryDraft == nil &&
                  model.isAdjustmentGroupExpanded(.looks) &&
                  model.isAdjustmentGroupExpanded(.light) &&
                  model.isAdjustmentGroupExpanded(.color) &&
                  model.isAdjustmentToolExpanded(.toneCurve),
                  "Cancelling geometry draft restores co-expanded groups and tools")

        model.showQuickPresets()
        model.selectAdjustmentGeometryTab(.crop)
        try check(!model.quickPresetsVisible && model.geometryDraft != nil &&
                  model.inspectorExpansion.suspendedSnapshot != nil,
                  "Geometry tab transition from Quick Presets dismisses Quick Presets and preserves snapshot")
        model.cancelGeometryDraft()
        try check(model.geometryDraft == nil && model.inspectorExpansion.suspendedSnapshot == nil &&
                  model.isAdjustmentGroupExpanded(.color) && model.isAdjustmentGroupExpanded(.light),
                  "Cancelling geometry draft entered from Quick Presets restores co-expanded snapshot")

        model.showQuickPresets()
        let savedResult = model.result
        model.result = nil
        model.selectAdjustmentGeometryTab(.crop)
        model.result = savedResult
        try check(!model.quickPresetsVisible && model.geometryDraft == nil &&
                  model.inspectorExpansion.suspendedSnapshot == nil &&
                  model.isAdjustmentGroupExpanded(.color) && model.isAdjustmentGroupExpanded(.light),
                  "Aborted geometry tab transition restores suspended snapshot instead of orphaning it")

        model.selectLocalEditMode(.localMasks)
        try check(model.inspectorExpansion.suspendedSnapshot != nil, "Local Masks suspends snapshot before HDR normalization")
        model.updatingMetadata = true
        model.settings.hdr = HDRSettings()
        model.updatingMetadata = false
        model.normalizeAdjustmentNavigation()
        try check(model.localEditMode == .none && model.inspectorExpansion.suspendedSnapshot == nil &&
                  model.isAdjustmentGroupExpanded(.color) && model.isAdjustmentGroupExpanded(.light),
                  "HDR normalization exits Local Masks and restores suspended snapshot")
        model.updatingMetadata = true
        model.settings.hdr = nil
        model.updatingMetadata = false
        model.normalizeAdjustmentNavigation()

        model.promoteActiveAdjustmentTool(.hsl)
        try check(model.adjustmentNavigation.expandedGroup == .color && model.adjustmentNavigation.tool == .hsl,
                  "promoteActiveAdjustmentTool updates active tool for reset menu without collapsing sibling groups")

        model.hslTargetEnabled = true
        model.toggleAdjustmentTool(.toneCurve)
        model.toggleAdjustmentTool(.toneCurve)
        model.setInspectorExpansionMode(.exclusive, persist: false)
        try check(model.inspectorExpansionMode == .exclusive &&
                  model.adjustmentNavigation.expandedGroup == .light &&
                  !model.hslTargetEnabled,
                  "Returning to exclusive mode collapses groups and cancels probes of closed tools")
    }

    static func waveAP0Checks(root: URL, first: URL) throws {
        let dir = root.appendingPathComponent("wave-a-p0")
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let model = EditorModel(
            lookDirectory: dir.appendingPathComponent("looks"),
            editDirectory: dir.appendingPathComponent("edits"),
            batchDirectory: dir.appendingPathComponent("batch"),
            presetDirectory: dir.appendingPathComponent("presets")
        )
        model.file = first

        let lookFile = dir.appendingPathComponent("film.cube")
        try Data("LUT_3D_SIZE 2\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n".utf8).write(to: lookFile)
        let customFilm = Film(name: "WaveA Film", url: lookFile, managedID: "wavea-film")
        model.films = [customFilm]
        model.updatingMetadata = true
        model.settings.strength = 0.6
        model.updatingMetadata = false
        try check(model.activeLookName == L10n.text("中性"),
                  "SDR neutral look ignores residual strength and displays Neutral")

        model.updatingMetadata = true
        model.settings.strength = 1.0
        model.selectedFilmID = customFilm.id
        model.updatingMetadata = false
        try check(model.activeLookName == "WaveA Film",
                  "SDR film at 100% displays film name without percentage suffix")

        model.updatingMetadata = true
        model.settings.strength = 0.8
        model.updatingMetadata = false
        try check(model.activeLookName == "WaveA Film · \(String(format: "%.0f%%", locale: L10n.locale, 80.0))",
                  "SDR film at non-100% appends localized percentage")

        model.updatingMetadata = true
        model.selectedFilmID = ""
        model.settings.applyMasterRecipe(.hamadaDaylightV2)
        model.settings.strength = 1.25
        model.updatingMetadata = false
        let expectedRecipeTitle = L10n.format("%@ · 大师配方", String(describing: MasterRecipe.hamadaDaylightV2.title))
        try check(model.activeLookName == "\(expectedRecipeTitle) · \(String(format: "%.0f%%", locale: L10n.locale, 125.0))",
                  "SDR master recipe at 125% displays recipe title and strength")

        model.updatingMetadata = true
        model.settings = Adjustments()
        model.selectedFilmID = customFilm.id
        model.settings.hdr = HDRSettings()
        model.updatingMetadata = false
        try check(model.settings.isHDREditing && model.activeLookName == L10n.text("中性"),
                  "HDR mode with default lookSettings displays Neutral even if SDR selectedFilmID was set")

        let hdrHash = String(repeating: "a", count: 64)
        model.updatingMetadata = true
        model.settings.hdr?.lookSettings = HDRLookSettings(sha256: hdrHash, name: "HDR Silver", strength: 1.0)
        model.updatingMetadata = false
        try check(model.activeLookName == "HDR Silver",
                  "HDR mode displays active HDR look name at 100% strength")

        model.updatingMetadata = true
        model.settings.hdr?.lookSettings = HDRLookSettings(sha256: hdrHash, name: "HDR Silver", strength: 0.65)
        model.updatingMetadata = false
        try check(model.activeLookName == "HDR Silver · \(String(format: "%.0f%%", locale: L10n.locale, 65.0))",
                  "HDR mode appends strength percentage when HDR look strength != 100%")

        model.updatingMetadata = true
        model.settings.hdr?.lookSettings = HDRLookSettings(sha256: hdrHash, name: nil, strength: 1.0)
        model.updatingMetadata = false
        try check(model.activeLookName == "HDR LUT",
                  "HDR mode falls back to HDR LUT when active look has no display name")

        model.updatingMetadata = true
        model.settings = Adjustments()
        model.selectedFilmID = ""
        model.updatingMetadata = false
        model.setInspectorExpansionMode(.exclusive, persist: false)
        model.selectAdjustmentTool(.exposure)
        try check(!model.isAdjustmentGroupExpanded(.looks), "Precondition: light group is active instead of looks")
        model.revealLooksGroup()
        try check(model.isAdjustmentGroupExpanded(.looks), "revealLooksGroup switches exclusive inspector to looks")
        model.revealLooksGroup()
        try check(model.isAdjustmentGroupExpanded(.looks), "revealLooksGroup is idempotent and does not collapse looks")

        model.selectLocalEditMode(.localMasks)
        try check(!model.isAdjustmentGroupExpanded(.looks), "Local Masks modal hides looks group")
        model.revealLooksGroup()
        try check(model.localEditMode == .none && model.isAdjustmentGroupExpanded(.looks),
                  "revealLooksGroup exits Local Masks modal without toggle-collapsing previously selected looks group")

        model.showQuickPresets()
        try check(model.quickPresetsVisible && !model.isAdjustmentGroupExpanded(.looks), "Quick Presets modal hides looks group")
        model.revealLooksGroup()
        try check(!model.quickPresetsVisible && model.isAdjustmentGroupExpanded(.looks),
                  "revealLooksGroup exits Quick Presets modal and reveals looks group")

        model.setInspectorExpansionMode(.multiByType, persist: false)
        model.selectAdjustmentGroup(.looks)
        model.selectAdjustmentGroup(.light)
        try check(!model.isAdjustmentGroupExpanded(.looks) && model.isAdjustmentGroupExpanded(.light),
                  "Precondition: multi-expand has light open and looks closed")
        model.selectLocalEditMode(.spotHeal)
        model.revealLooksGroup()
        try check(model.localEditMode == .none && model.isAdjustmentGroupExpanded(.looks) && model.isAdjustmentGroupExpanded(.light),
                  "revealLooksGroup in multi-expand restores modal snapshot and ensures looks is co-expanded")
        model.setInspectorExpansionMode(.exclusive, persist: false)
        model.file = nil

        func writeJPEG(_ url: URL, width: Int, height: Int, luma: UInt8) throws -> CGImage {
            let pixels = [UInt8](repeating: luma, count: width * height * 3)
            let cg = CGImage(
                width: width,
                height: height,
                bitsPerComponent: 8,
                bitsPerPixel: 24,
                bytesPerRow: width * 3,
                space: CGColorSpace(name: CGColorSpace.sRGB)!,
                bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.none.rawValue),
                provider: CGDataProvider(data: Data(pixels) as CFData)!,
                decode: nil,
                shouldInterpolate: false,
                intent: .defaultIntent
            )!
            let dest = CGImageDestinationCreateWithURL(url as CFURL, "public.jpeg" as CFString, 1, nil)!
            CGImageDestinationAddImage(dest, cg, nil)
            guard CGImageDestinationFinalize(dest) else { fatalError("jpeg fixture") }
            return cg
        }

        let switchA = dir.appendingPathComponent("switch-a.jpg")
        let switchB = dir.appendingPathComponent("switch-b.jpg")
        _ = try writeJPEG(switchA, width: 320, height: 240, luma: 110)
        _ = try writeJPEG(switchB, width: 320, height: 240, luma: 170)
        defer {
            PhotoThumbnails.shared.invalidate(for: switchA)
            PhotoThumbnails.shared.invalidate(for: switchB)
        }

        let smallPixels = [UInt8](repeating: 90, count: 120 * 90 * 3)
        let smallCG = CGImage(
            width: 120,
            height: 90,
            bitsPerComponent: 8,
            bitsPerPixel: 24,
            bytesPerRow: 120 * 3,
            space: CGColorSpace(name: CGColorSpace.sRGB)!,
            bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.none.rawValue),
            provider: CGDataProvider(data: Data(smallPixels) as CFData)!,
            decode: nil,
            shouldInterpolate: false,
            intent: .defaultIntent
        )!
        let thumbKeyA = PhotoThumbnailCacheKey(uneditedFileAt: switchA)!
        PhotoThumbnails.shared.store(NSImage(cgImage: smallCG, size: NSSize(width: 120, height: 90)), for: thumbKeyA)
        try check(PhotoThumbnails.shared.cachedCGImage(for: switchA)?.width == 120,
                  "PhotoThumbnails.cachedCGImage resolves cached sidebar thumbnail synchronously")

        let holdRender = DispatchSemaphore(value: 0)
        let renderQueueEntered = DispatchSemaphore(value: 0)
        model.queue.async {
            renderQueueEntered.signal()
            _ = holdRender.wait(timeout: .now() + 10)
        }
        _ = renderQueueEntered.wait(timeout: .now() + 5)

        model.open(switchA)
        try check(model.openingPreview?.width == 120,
                  "open() synchronously seeds openingPreview in 0ms from PhotoThumbnails.shared")
        try check(model.result == nil && model.neutral == nil && !model.canExport,
                  "openingPreview never masquerades as result/neutral or enables export prematurely")
        RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        try check(model.workerActive && model.scheduler.inFlight != nil,
                  "open() bypasses 150ms debounce and launches render worker on next main turn (<10ms)")

        let upgradeDeadline = Date().addingTimeInterval(5)
        while model.openingPreview?.width != 320 && Date() < upgradeDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        try check(model.openingPreview?.width == 320 && model.result == nil,
                  "Async ImageIO thumbnail task upgrades openingPreview before full render completes")

        holdRender.signal()
        try rendered(model)
        try check(model.result != nil && model.openingPreview == nil,
                  "Finishing exact render clears openingPreview")

        var rotated = Adjustments()
        var rotatedGeometry = GeometrySettings()
        rotatedGeometry.straightenDegrees = 5
        rotated.setGeometrySettings(rotatedGeometry)
        try model.editStore?.save(switchB, state: MacPhotoEditState(settings: rotated, filmID: ""))
        let thumbKeyB = PhotoThumbnailCacheKey(uneditedFileAt: switchB)!
        PhotoThumbnails.shared.store(NSImage(cgImage: smallCG, size: NSSize(width: 120, height: 90)), for: thumbKeyB)

        let holdRotated = DispatchSemaphore(value: 0)
        let rotatedEntered = DispatchSemaphore(value: 0)
        model.queue.async {
            rotatedEntered.signal()
            _ = holdRotated.wait(timeout: .now() + 10)
        }
        _ = rotatedEntered.wait(timeout: .now() + 5)
        model.open(switchB)
        try check(model.openingPreview == nil,
                  "Non-identity geometry skips uncropped openingPreview seed")
        RunLoop.main.run(until: Date().addingTimeInterval(0.08))
        try check(model.openingPreview == nil,
                  "Non-identity geometry does not publish async uncropped openingPreview")
        holdRotated.signal()
        try rendered(model)
        try check(model.result != nil && model.openingPreview == nil,
                  "Non-identity geometry completes full render cleanly")

        let switchEdited = dir.appendingPathComponent("switch-edited.jpg")
        _ = try writeJPEG(switchEdited, width: 320, height: 240, luma: 150)
        defer { PhotoThumbnails.shared.invalidate(for: switchEdited) }
        var bwEdited = Adjustments()
        bwEdited.exposure = 1.2
        bwEdited.bwMixerSettings.enabled = true
        try model.editStore?.save(switchEdited, state: MacPhotoEditState(settings: bwEdited, filmID: ""))

        let uneditedThumbKey = PhotoThumbnailCacheKey(uneditedFileAt: switchEdited)!
        PhotoThumbnails.shared.store(NSImage(cgImage: smallCG, size: NSSize(width: 120, height: 90)), for: uneditedThumbKey)
        let holdEditedUnseeded = DispatchSemaphore(value: 0)
        let editedUnseededEntered = DispatchSemaphore(value: 0)
        model.queue.async {
            editedUnseededEntered.signal()
            _ = holdEditedUnseeded.wait(timeout: .now() + 10)
        }
        _ = editedUnseededEntered.wait(timeout: .now() + 5)
        model.open(switchEdited)
        try check(model.openingPreview == nil && model.openingPreviewTask == nil,
                  "Visually edited photo without an edited thumbnail never flashes unedited cached thumbnail")
        RunLoop.main.run(until: Date().addingTimeInterval(0.08))
        try check(model.openingPreview == nil,
                  "Visually edited photo does not launch async unedited 1600px JPEG openingPreviewTask")
        holdEditedUnseeded.signal()
        try rendered(model)

        model.open(switchA)
        try rendered(model)
        let editedThumbKey = PhotoThumbnailCacheKey(
            path: uneditedThumbKey.path,
            fileSize: uneditedThumbKey.fileSize,
            modified: uneditedThumbKey.modified,
            fileNumber: uneditedThumbKey.fileNumber,
            maxPixelSize: 256,
            appliesAdjustments: true,
            adjustmentRevision: "edited-bw-rev"
        )
        PhotoThumbnails.shared.store(NSImage(cgImage: smallCG, size: NSSize(width: 120, height: 90)), for: editedThumbKey)
        let holdEditedSeeded = DispatchSemaphore(value: 0)
        let editedSeededEntered = DispatchSemaphore(value: 0)
        model.queue.async {
            editedSeededEntered.signal()
            _ = holdEditedSeeded.wait(timeout: .now() + 10)
        }
        _ = editedSeededEntered.wait(timeout: .now() + 5)
        model.open(switchEdited)
        try check(model.openingPreview?.width == 120 && model.openingPreviewTask == nil,
                  "Visually edited photo seeds cached edited thumbnail in 0ms without launching unedited JPEG extractor")
        RunLoop.main.run(until: Date().addingTimeInterval(0.08))
        try check(model.openingPreview?.width == 120 && model.result == nil,
                  "Seeded edited thumbnail is never overwritten by larger unedited embedded JPEG preview")
        holdEditedSeeded.signal()
        try rendered(model)
        try check(model.result != nil && model.openingPreview == nil,
                  "Finishing edited full render clears seeded edited openingPreview")
    }

    static func waveBChecks(root: URL, first: URL) throws {
        let dir = root.appendingPathComponent("wave-b-checks")
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let model = EditorModel(
            lookDirectory: dir.appendingPathComponent("looks"),
            editDirectory: dir.appendingPathComponent("edits"),
            batchDirectory: dir.appendingPathComponent("batch"),
            presetDirectory: dir.appendingPathComponent("presets")
        )
        let photo = dir.appendingPathComponent("wave-b.png")
        try FileManager.default.copyItem(at: first, to: photo)
        model.open(photo)
        try rendered(model)

        try check(model.collapsedToolSummary(.exposure) == nil &&
                  model.collapsedToolSummary(.halation) == nil &&
                  model.collapsedToolSummary(.bloom) == nil,
                  "Unmodified tools report nil collapsedToolSummary")

        model.settings.exposure = 0.75
        model.settings.setFilmOptics(.halationAmount, to: 35)
        model.settings.setFilmOptics(.bloomAmount, to: 20)
        model.settings.pointColorSettings = PointColorSettings(swatches: [
            PointColorSwatch(srcHue: 30, srcSaturation: 0.5, srcLuminance: 0.5, hueShift: 12),
            PointColorSwatch(srcHue: 180, srcSaturation: 0.5, srcLuminance: 0.5, saturationShift: -15),
        ])
        model.settings.hslSettings.set(.saturation, channel: 0, value: 25)
        model.settings.hslSettings.set(.hue, channel: 4, value: -10)
        try check(model.isAdjustmentModified(.tool(.halation)) &&
                  model.isAdjustmentModified(.tool(.bloom)) &&
                  !model.isAdjustmentModified(.tool(.grain)),
                  "Halation and Bloom track dirty state independently from Grain")
        try check(model.collapsedToolSummary(.halation) == "+35" &&
                  model.collapsedToolSummary(.bloom) == "+20" &&
                  model.collapsedToolSummary(.pointColor) == L10n.format("%d 色板", 2) &&
                  model.collapsedToolSummary(.hsl) == L10n.format("%d 通道", 2) &&
                  model.collapsedToolSummary(.exposure) != nil,
                  "collapsedToolSummary formats promoted optics, pointColor, HSL, and exposure summaries")

        guard case .prepared(let resetHalation) = model.prepareReset(scope: .tool(.halation)) else {
            throw NSError(domain: "Expected .prepared reset for .halation", code: 1)
        }
        try check(model.commitReset(resetHalation), "commitReset(.tool(.halation)) succeeds")
        try check(!model.isAdjustmentModified(.tool(.halation)) &&
                  model.isAdjustmentModified(.tool(.bloom)) &&
                  model.settings.filmOpticsSettings.bloomAmount == 20,
                  "Resetting .halation leaves .bloom intact")

        guard case .prepared(let resetAll) = model.prepareReset(scope: .all), model.commitReset(resetAll) else {
            throw NSError(domain: "Expected .prepared resetAll", code: 1)
        }
        _ = model.saveEdits()
        try rendered(model)
        let neutralBaselinePixels = model.result!.image.dataProvider!.data! as Data

        model.settings.exposure = 1.1
        _ = model.saveEdits()
        try rendered(model)
        let neutralWithExposurePixels = model.result!.image.dataProvider!.data! as Data
        try check(neutralWithExposurePixels != neutralBaselinePixels,
                  "Exposure +1.1 produces visibly distinct pixels from unmodified neutral")

        let lutSource = dir.appendingPathComponent("WarmTest.cube")
        let lutText = "#Gamma:F-Log2 to Model Test\n#Gamut:F-Gamut to ITU-R BT.709\nLUT_3D_SIZE 2\n" +
            Array(repeating: "0.95 0.15 0.05\n", count: 8).joined()
        try lutText.write(to: lutSource, atomically: true, encoding: .utf8)
        model.importLook(lutSource)
        let importDeadline = Date().addingTimeInterval(10)
        while model.lookLibraryBusy && Date() < importDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        guard let importedFilm = model.selectedFilm, let lookID = importedFilm.managedID else {
            throw NSError(domain: "Expected imported managed look", code: 1)
        }
        try check(model.collapsedToolSummary(.film) == "WarmTest",
                  "collapsedToolSummary(.film) reports active selected film name")
        _ = model.saveEdits()
        try rendered(model)
        let withLookPixels = model.result!.image.dataProvider!.data! as Data
        try check(withLookPixels != neutralWithExposurePixels && model.canExport && model.lookDegradationNotice == nil,
                  "Active custom look renders distinct LUT pixels and allows export")
        let savedCompletedIDBeforeRemove = model.completedEditPreview.map { ObjectIdentifier($0.image) }

        model.removeLook(id: lookID)
        let removeDeadline = Date().addingTimeInterval(10)
        while (model.lookLibraryBusy || model.busy) && Date() < removeDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        try check(model.selectedFilmID == lookID && model.missingFilm,
                  "Removing active look preserves selectedFilmID and marks missingFilm")
        try check(model.previewOutdated && !model.canExport &&
                  !model.canExportAdjustmentTransfer && !model.canCapturePresetPhoto,
                  "Degraded missing-look state keeps previewOutdated == true and locks export, transfer JSON export, and preset capture")
        model.requestAdjustmentSheet(.copy)
        try check(model.adjustmentSheet == nil,
                  "Degraded missing-look state blocks opening the Copy Adjustments sheet")
        model.requestAdjustmentSheet(.presets, savingPreset: true)
        try check(model.adjustmentSheet == nil,
                  "Degraded missing-look state blocks opening the Save Preset sheet")
        var copyBlockedByMissingLook = false
        do { _ = try model.copyAdjustments(scope: .custom([.exposure])) }
        catch AdjustmentTransferError.missingLook { copyBlockedByMissingLook = true }
        try check(copyBlockedByMissingLook,
                  "copyAdjustments throws AdjustmentTransferError.missingLook while missingFilm is active")
        var exportTransferBlockedByMissingLook = false
        do { _ = try model.exportAdjustmentTransferData() }
        catch AdjustmentTransferError.missingLook { exportTransferBlockedByMissingLook = true }
        try check(exportTransferBlockedByMissingLook,
                  "exportAdjustmentTransferData throws AdjustmentTransferError.missingLook while missingFilm is active")
        var presetCaptureBlockedByMissingLook = false
        do { _ = try model.capturePresetAdjustments(scope: .custom([.exposure])) }
        catch AdjustmentTransferError.missingLook { presetCaptureBlockedByMissingLook = true }
        try check(presetCaptureBlockedByMissingLook,
                  "capturePresetAdjustments throws AdjustmentTransferError.missingLook while missingFilm is active")
        var presetPreviewBlockedByMissingLook = false
        do { _ = try model.previewAdjustmentPayload(scope: .custom([.exposure])) }
        catch AdjustmentTransferError.missingLook { presetPreviewBlockedByMissingLook = true }
        try check(presetPreviewBlockedByMissingLook,
                  "previewAdjustmentPayload throws AdjustmentTransferError.missingLook while missingFilm is active")
        try check(model.lookDegradationNotice == L10n.text("外观不可用，当前以中性外观预览其余调整（导出已锁定）。"),
                  "lookDegradationNotice surfaces localized graceful degradation notice")
        try check(model.activeLookName == L10n.text("外观不可用"),
                  "Degraded missingFilm activeLookName reports localized unavailable look instead of Neutral")
        try check(model.exactPreviewCache.totalBytes == 0,
                  "Degraded neutral fallback frame is never stored in exactPreviewCache")
        let completedIDAfterRemove = model.completedEditPreview.map { ObjectIdentifier($0.image) }
        try check(completedIDAfterRemove == savedCompletedIDBeforeRemove &&
                  model.result.map({ ObjectIdentifier($0.image) }) != completedIDAfterRemove,
                  "Degraded neutral fallback frame never repopulates completedEditPreview")
        let degradedFallbackPixels = model.result!.image.dataProvider!.data! as Data
        try check(degradedFallbackPixels == neutralWithExposurePixels && degradedFallbackPixels != withLookPixels,
                  "Degraded canvas renders live Neutral-look preview preserving Exposure +1.1")

        model.settings.exposure = 1.8
        _ = model.saveEdits()
        let editDegradedDeadline = Date().addingTimeInterval(10)
        while model.busy && Date() < editDegradedDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        let updatedDegradedPixels = model.result!.image.dataProvider!.data! as Data
        try check(updatedDegradedPixels != degradedFallbackPixels && model.previewOutdated && !model.canExport,
                  "Adjusting sliders during missing-look degradation live-updates Neutral preview while keeping export locked")

        model.switchToNeutralLook()
        _ = model.saveEdits()
        try rendered(model)
        let switchedPixels = model.result!.image.dataProvider!.data! as Data
        try check(model.selectedFilmID.isEmpty && !model.missingFilm && model.lookDegradationNotice == nil &&
                  model.activeLookName == L10n.text("中性"),
                  "switchToNeutralLook clears missing look to Neutral")
        try check(!model.previewOutdated && model.canExport &&
                  model.canExportAdjustmentTransfer && model.canCapturePresetPhoto &&
                  model.settings.exposure == 1.8 &&
                  switchedPixels == updatedDegradedPixels,
                  "switchToNeutralLook unlocks export, transfer, and preset capture while preserving all other adjustments seamlessly")
        let recoveredCopy = try model.copyAdjustments(scope: .custom([.exposure]))
        try check(recoveredCopy[.exposure]?.number == 1.8,
                  "switchToNeutralLook restores programmatic copyAdjustments")
        model.undoAdjustment()
        let undoDeadline = Date().addingTimeInterval(10)
        while model.busy && Date() < undoDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        try check(model.selectedFilmID == lookID && model.missingFilm,
                  "switchToNeutralLook is undoable through adjustment history")
    }

    static func waveCChecks(root: URL, first: URL) throws {
        let dir = root.appendingPathComponent("wave-c-checks")
        let cacheDir = dir.appendingPathComponent("edited-preview-cache", isDirectory: true)
        try FileManager.default.createDirectory(at: cacheDir, withIntermediateDirectories: true)

        try check(MacGPUModePreference.parse(nil) == .auto &&
                  MacGPUModePreference.parse("") == .auto &&
                  MacGPUModePreference.parse("unknown") == .auto &&
                  MacGPUModePreference.parse("auto") == .auto &&
                  MacGPUModePreference.parse("cpuOnly") == .cpuOnly &&
                  MacGPUModePreference.parse("forceGPU") == .forceGPU,
                  "MacGPUModePreference parses raw values and defaults unknown/empty to .auto")
        try check(MacGPUModePreference.auto.coreMode == SONY2FUJI_GPU_AUTO &&
                  MacGPUModePreference.cpuOnly.coreMode == SONY2FUJI_GPU_OFF &&
                  MacGPUModePreference.forceGPU.coreMode == SONY2FUJI_GPU_FORCE,
                  "MacGPUModePreference maps each option to its exact core sony2fuji_gpu_mode")

        let suiteName = "rawlab-wave-c-gpu-\(UUID().uuidString)"
        let suiteDefaults = UserDefaults(suiteName: suiteName)!
        defer { suiteDefaults.removePersistentDomain(forName: suiteName) }
        try check(MacGPUModePreference.current(defaults: suiteDefaults) == .auto,
                  "MacGPUModePreference.current defaults to .auto when unset")

        let model = EditorModel(
            lookDirectory: dir.appendingPathComponent("looks"),
            editDirectory: dir.appendingPathComponent("edits"),
            batchDirectory: dir.appendingPathComponent("batch"),
            presetDirectory: dir.appendingPathComponent("presets"),
            editedThumbnailCacheDirectory: cacheDir
        )
        let photo = dir.appendingPathComponent("wave-c.png")
        try FileManager.default.copyItem(at: first, to: photo)
        model.open(photo)
        try rendered(model)
        let initialEngineMode: sony2fuji_gpu_mode? = model.queue.sync { model.engine?.currentGPUMode }
        try check(model.gpuModePreference == .auto && initialEngineMode == SONY2FUJI_GPU_AUTO,
                  "EditorModel starts with .auto GPU mode preference and SONY2FUJI_GPU_AUTO engine")

        model.setGPUModePreference(.cpuOnly, persist: true, defaults: suiteDefaults)
        try rendered(model)
        let (cpuEngineMode, cpuBackend): (sony2fuji_gpu_mode?, sony2fuji_render_backend?) = model.queue.sync {
            (model.engine?.currentGPUMode, model.engine?.lastBackend)
        }
        try check(MacGPUModePreference.current(defaults: suiteDefaults) == .cpuOnly &&
                  model.gpuModePreference == .cpuOnly &&
                  cpuEngineMode == SONY2FUJI_GPU_OFF &&
                  cpuBackend == SONY2FUJI_BACKEND_CPU,
                  "Switching GPU mode to .cpuOnly persists to UserDefaults, recreates RenderEngine with SONY2FUJI_GPU_OFF, and renders on CPU")
        try check(model.prepareBatch() && model.batch?.currentGPUMode == SONY2FUJI_GPU_OFF,
                  "BatchExportModel inherits EditorModel's SONY2FUJI_GPU_OFF GPU mode")

        model.setGPUModePreference(.forceGPU, persist: true, defaults: suiteDefaults)
        let forceSDRDeadline = Date().addingTimeInterval(15)
        while model.busy && Date() < forceSDRDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.02))
        }
        let (forcedEngineMode, forcedBackend): (sony2fuji_gpu_mode?, sony2fuji_render_backend?) = model.queue.sync {
            (model.engine?.currentGPUMode, model.engine?.lastBackend)
        }
        try check(MacGPUModePreference.current(defaults: suiteDefaults) == .forceGPU &&
                  forcedEngineMode == SONY2FUJI_GPU_FORCE &&
                  model.batch?.currentGPUMode == SONY2FUJI_GPU_FORCE &&
                  ((model.error == nil && forcedBackend == SONY2FUJI_BACKEND_METAL) || (model.previewOutdated && model.error != nil)),
                  "Force GPU recreates RenderEngine and updates attached BatchExportModel with SONY2FUJI_GPU_FORCE without silent CPU fallback")

        model.settings.hdr = HDRSettings()
        let forceHDRDeadline = Date().addingTimeInterval(15)
        while model.busy && Date() < forceHDRDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.02))
        }
        try check(model.previewOutdated && model.error != nil,
                  "Force GPU rejects CPU-only HDR path honestly without silent CPU fallback")

        model.settings.hdr = nil
        model.setGPUModePreference(.auto, persist: true, defaults: suiteDefaults)
        try rendered(model)
        let recoveredEngineMode: sony2fuji_gpu_mode? = model.queue.sync { model.engine?.currentGPUMode }
        try check(MacGPUModePreference.current(defaults: suiteDefaults) == .auto &&
                  recoveredEngineMode == SONY2FUJI_GPU_AUTO &&
                  !model.previewOutdated && model.error == nil && model.result != nil,
                  "Switching GPU mode back to .auto restores SONY2FUJI_GPU_AUTO preview cleanly")

        model.settings.exposure = 0.85
        try check(model.saveEdits(), "Save edited photo before testing edited thumbnail cache clear")
        try rendered(model)
        let dummyPreviewA = cacheDir.appendingPathComponent("digestA.preview")
        let dummyPreviewB = cacheDir.appendingPathComponent("digestB.preview")
        try Data(repeating: 0xAB, count: 4096).write(to: dummyPreviewA)
        try Data(repeating: 0xCD, count: 2048).write(to: dummyPreviewB)
        try check(model.editedThumbnailCacheBytes() == 6144,
                  "editedThumbnailCacheBytes sums cached preview files on disk")

        let uneditedKey = PhotoThumbnailCacheKey(uneditedFileAt: photo)!
        let editedKey = PhotoThumbnailCacheKey(
            path: uneditedKey.path,
            fileSize: uneditedKey.fileSize,
            modified: uneditedKey.modified,
            fileNumber: uneditedKey.fileNumber,
            maxPixelSize: 256,
            appliesAdjustments: true,
            adjustmentRevision: "rev-wave-c"
        )
        let sampleThumb = NSImage(cgImage: model.result!.image, size: NSSize(width: 8, height: 6))
        PhotoThumbnails.shared.store(sampleThumb, for: uneditedKey)
        PhotoThumbnails.shared.store(sampleThumb, for: editedKey)
        try check(PhotoThumbnails.shared.cachedImage(for: uneditedKey) != nil &&
                  PhotoThumbnails.shared.cachedImage(for: editedKey) != nil &&
                  model.completedEditPreview != nil,
                  "Both unedited and edited thumbnails are populated in memory before cache clear")

        var clearNotificationReceived = false
        let observer = NotificationCenter.default.addObserver(
            forName: EditorModel.didClearEditedThumbnailCacheNotification,
            object: nil,
            queue: nil
        ) { _ in
            clearNotificationReceived = true
        }
        defer { NotificationCenter.default.removeObserver(observer) }

        model.clearEditedThumbnailCache()
        try check(model.editedThumbnailCacheBytes() == 0 &&
                  model.completedEditPreview == nil &&
                  clearNotificationReceived &&
                  PhotoThumbnails.shared.cachedImage(for: editedKey) == nil &&
                  PhotoThumbnails.shared.cachedImage(for: uneditedKey) != nil,
                  "clearEditedThumbnailCache removes disk preview files, evicts in-memory edited thumbnails while preserving unedited thumbnails, and notifies observers")
    }

    static func postLaunchRefinementChecks(root: URL, first: URL) throws {
        let dir = root.appendingPathComponent("post-launch-refinements")
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let photo = dir.appendingPathComponent("refinement.png")
        try FileManager.default.copyItem(at: first, to: photo)

        let model = EditorModel(
            lookDirectory: dir.appendingPathComponent("looks"),
            editDirectory: dir.appendingPathComponent("edits"),
            batchDirectory: dir.appendingPathComponent("batch"),
            presetDirectory: dir.appendingPathComponent("presets")
        )
        try check(model.maskOverlayEnabled == true,
                  "Mask magenta overlay defaults to enabled on fresh EditorModel")

        model.open(photo)
        try rendered(model)

        model.setInspectorExpansionMode(.groupExclusive, persist: false)
        model.selectAdjustmentGroup(.light)
        try check(model.isAdjustmentGroupExpanded(.light) &&
                  model.macLightExposureExpanded && model.macLightTonesExpanded &&
                  !model.isAdjustmentGroupExpanded(.color),
                  "GroupExclusive keeps a single major category open while co-expanding Light Exposure + Tones sub-items")
        model.toggleAdjustmentTool(.toneCurve)
        try check(model.isAdjustmentToolExpanded(.toneCurve) &&
                  model.macLightExposureExpanded && model.macLightTonesExpanded,
                  "GroupExclusive co-expands Tone Curve alongside Exposure + Tones within Light")

        model.selectAdjustmentGroup(.color)
        model.toggleAdjustmentTool(.hsl)
        model.toggleAdjustmentTool(.colorGrading)
        try check(model.isAdjustmentGroupExpanded(.color) &&
                  !model.isAdjustmentGroupExpanded(.light) &&
                  model.isAdjustmentToolExpanded(.whiteBalance) &&
                  model.isAdjustmentToolExpanded(.hsl) &&
                  model.isAdjustmentToolExpanded(.colorGrading),
                  "GroupExclusive switches major category exclusively while co-expanding WhiteBalance + HSL + ColorGrading inside Color")

        model.selectAdjustmentGroup(.light)
        try check(model.isAdjustmentGroupExpanded(.light) &&
                  !model.isAdjustmentGroupExpanded(.color) &&
                  model.isAdjustmentToolExpanded(.toneCurve),
                  "Returning to Light in GroupExclusive remembers previously co-expanded sub-items")

        model.selectLocalCategory()
        try check(model.localGroupExpanded &&
                  model.localEditMode == .localMasks &&
                  !model.isAdjustmentGroupExpanded(.light),
                  "Selecting unified Local category opens Local Masks sub-item and suspends adjustment groups")
        model.toggleLocalSubTool(.spotHeal)
        try check(model.localGroupExpanded && model.localEditMode == .spotHeal && model.maskOverlayImage == nil,
                  "Switching to Spot Heal inside Local category clears maskOverlayImage")
        model.toggleLocalSubTool(.spotHeal)
        try check(model.localGroupExpanded && model.localEditMode == .none,
                  "Collapsing active Spot Heal sub-item keeps Local category open with both sub-items collapsed")
        model.selectLocalCategory()
        try check(!model.localGroupExpanded && model.localEditMode == .none &&
                  model.isAdjustmentGroupExpanded(.light) &&
                  model.isAdjustmentToolExpanded(.toneCurve),
                  "Toggling Local category closed restores suspended GroupExclusive state")

        model.selectLocalEditMode(.localMasks)
        guard let brushLayer = model.createMaskLayer(kind: .brush),
              let brushComp = brushLayer.components.first(where: { $0.kind == .brush }) else {
            throw NSError(domain: "Failed to create brush mask layer", code: 1)
        }
        model.selectedMaskLayerID = brushLayer.id
        model.selectedMaskComponentID = brushComp.id
        let strokesBeforeDrag = model.settings.localMaskSettings.layers.first { $0.id == brushLayer.id }?.components.first { $0.id == brushComp.id }?.brush.strokes.count ?? -1
        try check(strokesBeforeDrag == 0, "Fresh brush layer starts with zero committed strokes")
        try check(model.beginMaskBrushStroke(at: LocalMaskPoint(x: 0.2, y: 0.2)), "Begin live brush stroke")
        model.appendMaskBrushPoint(LocalMaskPoint(x: 0.4, y: 0.35))
        model.appendMaskBrushPoint(LocalMaskPoint(x: 0.6, y: 0.5))
        let strokesDuringDrag = model.settings.localMaskSettings.layers.first { $0.id == brushLayer.id }?.components.first { $0.id == brushComp.id }?.brush.strokes.count ?? -1
        try check(strokesDuringDrag == 0 &&
                  model.activeBrushPreview.stroke?.points.count == 3,
                  "Live brush dragging updates decoupled activeBrushPreview without mutating model.settings on every mouseDragged tick")
        model.endMaskBrushStroke()
        try rendered(model)
        // 图层没有调整，照片不用重算；笔画提示要等新的蒙版区域画好才撤下。
        try SubjectMaskChecks.wait("mask area of the finished stroke") { model.activeBrushPreview.stroke == nil }
        let strokesAfterEnd = model.settings.localMaskSettings.layers.first { $0.id == brushLayer.id }?.components.first { $0.id == brushComp.id }?.brush.strokes.count ?? -1
        try check(strokesAfterEnd == 1 && model.activeBrushPreview.stroke == nil,
                  "Ending brush stroke commits decimated stroke once and clears activeBrushPreview")

        model.selectLocalEditMode(.spotHeal)
        try check(model.beginSpotHealGesture(at: SpotHealPoint(x: 0.3, y: 0.3)), "Begin spot heal item")
        model.endSpotHealGesture()
        try rendered(model)
        try check(!model.settings.localMaskSettings.isEmpty && !model.settings.spotHealSettings.isEmpty,
                  "Both Local Masks and Spot Heal have active edits before category reset")
        model.resetAllLocalAdjustments()
        try rendered(model)
        try check(model.settings.localMaskSettings.isEmpty && model.settings.spotHealSettings.isEmpty,
                  "resetAllLocalAdjustments resets both Local Masks and Spot Heal together")

        let expectedInline: Set<EditorAdjustmentTool> = [
            .saturation, .vibrance,
            .clarity, .dehaze, .texture,
            .hdrPeakLimit, .hdrSDRExposure, .hdrSDRContrast, .hdrSDRSaturation
        ]
        for tool in EditorAdjustmentTool.allCases {
            try check(tool.isInlineSingleParameter == expectedInline.contains(tool),
                      "Inline single-parameter classification for \(tool.rawValue)")
        }
        model.setInspectorExpansionMode(.exclusive, persist: false)
        model.selectAdjustmentGroup(.color)
        try check(model.isAdjustmentToolExpanded(.whiteBalance) &&
                  model.isAdjustmentToolExpanded(.saturation) &&
                  model.isAdjustmentToolExpanded(.vibrance) &&
                  !model.isAdjustmentToolExpanded(.hsl),
                  "Exclusive Color group keeps Saturation and Vibrance always inline while WhiteBalance is active and HSL is collapsed")
        model.selectAdjustmentTool(.hsl)
        try check(!model.isAdjustmentToolExpanded(.whiteBalance) &&
                  model.isAdjustmentToolExpanded(.saturation) &&
                  model.isAdjustmentToolExpanded(.vibrance) &&
                  model.isAdjustmentToolExpanded(.hsl),
                  "Switching to HSL in Exclusive mode collapses WhiteBalance while keeping Saturation and Vibrance inline")

        final class ObservationFlag: @unchecked Sendable { var fired = false }
        let photoUndo = root.appendingPathComponent("undo-obs.png")
        try FileManager.default.copyItem(at: first, to: photoUndo)
        model.open(photoUndo)
        try rendered(model)
        try check(!model.canUndoAdjustment && !model.canRedoAdjustment,
                  "Freshly opened photo starts with canUndoAdjustment == false")
        let undoObs = ObservationFlag()
        withObservationTracking {
            _ = model.canUndoAdjustment
        } onChange: {
            undoObs.fired = true
        }
        model.beginAdjustmentInteraction()
        model.settings.exposure = 0.75
        model.finishAdjustmentInteraction()
        try rendered(model)
        try check(undoObs.fired && model.canUndoAdjustment,
                  "commitAdjustmentAsync invalidates @Observable canUndoAdjustment so Cmd+Z enables immediately")
        let redoObs = ObservationFlag()
        withObservationTracking {
            _ = model.canRedoAdjustment
        } onChange: {
            redoObs.fired = true
        }
        model.undoAdjustment()
        try rendered(model)
        try check(redoObs.fired && !model.canUndoAdjustment && model.canRedoAdjustment &&
                  abs(model.settings.exposure) < 1e-6,
                  "undoAdjustment invalidates @Observable canRedoAdjustment and restores exposure")
        model.redoAdjustment()
        try rendered(model)
        try check(model.canUndoAdjustment && !model.canRedoAdjustment &&
                  abs(model.settings.exposure - 0.75) < 1e-6,
                  "redoAdjustment restores committed exposure")

        model.activateLocalMaskTool(kind: .brush)
        try check(model.localEditMode == .localMasks && model.selectedMaskComponent?.kind == .brush,
                  "K shortcut enters Local Masks and auto-creates/selects a Brush component")
        model.activateLocalMaskTool(kind: .linearGradient)
        try check(model.localEditMode == .localMasks && model.selectedMaskComponent?.kind == .linearGradient,
                  "M shortcut switches to/creates a Linear Gradient mask component")
        model.activateLocalMaskTool(kind: .radialGradient)
        try check(model.localEditMode == .localMasks && model.selectedMaskComponent?.kind == .radialGradient,
                  "Shift+M shortcut switches to/creates a Radial Gradient mask component")
        model.activateLocalMaskTool(kind: .radialGradient)
        try check(model.localEditMode == .none,
                  "Pressing active mask shortcut again exits Local Masks back to global editing")

        let photoMaskAtomic = root.appendingPathComponent("mask-atomic-undo.png")
        try FileManager.default.copyItem(at: first, to: photoMaskAtomic)
        model.open(photoMaskAtomic)
        try rendered(model)
        model.selectLocalEditMode(.localMasks)
        try check(model.settings.localMaskSettings.isEmpty && !model.canUndoAdjustment,
                  "Fresh photo starts with empty localMaskSettings and no undo history")

        try check(model.beginMaskBrushStroke(at: LocalMaskPoint(x: 0.25, y: 0.25)),
                  "beginMaskBrushStroke auto-creates layer 1 on empty stack")
        try check(model.settings.localMaskSettings.layers.count == 1 && model.isMaskBrushStrokeActive,
                  "Auto-created layer 1 is present while brush stroke is active")
        RunLoop.main.run(until: Date().addingTimeInterval(0.05))
        model.appendMaskBrushPoint(LocalMaskPoint(x: 0.45, y: 0.45))
        model.cancelMaskBrushStroke()
        try rendered(model)
        try check(model.settings.localMaskSettings.isEmpty &&
                  model.selectedMaskLayerID == nil &&
                  model.selectedMaskComponentID == nil &&
                  model.activeBrushPreview.stroke == nil &&
                  !model.canUndoAdjustment,
                  "cancelMaskBrushStroke rolls back auto-created layer 1, clears live preview, and records zero Undo entries")

        try check(model.beginMaskBrushStroke(at: LocalMaskPoint(x: 0.2, y: 0.3)),
                  "beginMaskBrushStroke starts long auto-created layer stroke")
        RunLoop.main.run(until: Date().addingTimeInterval(0.45))
        model.appendMaskBrushPoint(LocalMaskPoint(x: 0.5, y: 0.5))
        model.appendMaskBrushPoint(LocalMaskPoint(x: 0.75, y: 0.65))
        model.endMaskBrushStroke()
        try rendered(model)
        try check(model.settings.localMaskSettings.layers.count == 1 &&
                  model.settings.localMaskSettings.layers[0].components.first?.brush.strokes.count == 1 &&
                  model.canUndoAdjustment,
                  "Long brush stroke commits auto-created layer and stroke together")
        model.undoAdjustment()
        try rendered(model)
        try check(model.settings.localMaskSettings.isEmpty && !model.canUndoAdjustment && model.canRedoAdjustment,
                  "Single Cmd+Z undoes BOTH the brush stroke AND the auto-created first mask layer in one atomic step")
        model.redoAdjustment()
        try rendered(model)
        try check(model.settings.localMaskSettings.layers.count == 1 &&
                  model.settings.localMaskSettings.layers[0].components.first?.brush.strokes.count == 1,
                  "Single Redo restores both auto-created mask layer and committed brush stroke")

        try check(model.beginMaskBrushStroke(at: LocalMaskPoint(x: 0.1, y: 0.1)),
                  "beginMaskBrushStroke on existing brush layer")
        model.appendMaskBrushPoint(LocalMaskPoint(x: 0.8, y: 0.8))
        model.cancelMaskBrushStroke()
        try rendered(model)
        try check(model.settings.localMaskSettings.layers.count == 1 &&
                  model.settings.localMaskSettings.layers[0].components.first?.brush.strokes.count == 1 &&
                  model.activeBrushPreview.stroke == nil,
                  "cancelMaskBrushStroke on existing layer preserves prior strokes and discards aborted stroke")

        model.activeBrushPreview.stroke = .init(
            layerID: model.settings.localMaskSettings.layers[0].id,
            componentID: model.settings.localMaskSettings.layers[0].components[0].id,
            radius: 0.03, feather: 50, flow: 100, density: 100, autoMask: false, erase: false,
            points: [LocalMaskPoint(x: 0.3, y: 0.3)], awaitingOverlayEpoch: 99
        )
        model.resetAllLocalMasks()
        try check(model.activeBrushPreview.stroke == nil && model.settings.localMaskSettings.isEmpty,
                  "resetAllLocalMasks clears stale activeBrushPreview stroke")

        let detachedModel = EditorModel(
            lookDirectory: dir.appendingPathComponent("detached-looks"),
            editDirectory: dir.appendingPathComponent("detached-edits"),
            batchDirectory: dir.appendingPathComponent("detached-batch"),
            presetDirectory: dir.appendingPathComponent("detached-presets")
        )
        detachedModel.localEditMode = .localMasks
        detachedModel.maskOverlayEnabled = true
        let detachedLayer = detachedModel.createMaskLayer(kind: .brush)!
        detachedModel.activeBrushPreview.stroke = .init(
            layerID: detachedLayer.id,
            componentID: detachedLayer.components[0].id,
            radius: 0.03, feather: 50, flow: 100, density: 100, autoMask: false, erase: false,
            points: [LocalMaskPoint(x: 0.4, y: 0.4)], awaitingOverlayEpoch: nil
        )
        detachedModel.endMaskBrushStroke()
        try check(detachedModel.activeBrushPreview.stroke == nil && !detachedModel.maskOverlayLoading,
                  "endMaskBrushStroke never resurrects activeBrushPreview.stroke when refreshMaskOverlayIfNeeded cleared cache synchronously")

        let addNormal = EditorModel.brushStrokePreviewBehavior(erase: false, op: .add, componentInverted: false, layerInverted: false, isFirstEnabledComponent: true)
        let addErase = EditorModel.brushStrokePreviewBehavior(erase: true, op: .add, componentInverted: false, layerInverted: false, isFirstEnabledComponent: true)
        let subSecond = EditorModel.brushStrokePreviewBehavior(erase: false, op: .subtract, componentInverted: false, layerInverted: false, isFirstEnabledComponent: false)
        let subFirst = EditorModel.brushStrokePreviewBehavior(erase: false, op: .subtract, componentInverted: false, layerInverted: false, isFirstEnabledComponent: true)
        let addCompInv = EditorModel.brushStrokePreviewBehavior(erase: false, op: .add, componentInverted: true, layerInverted: false, isFirstEnabledComponent: true)
        let addLayerInv = EditorModel.brushStrokePreviewBehavior(erase: false, op: .add, componentInverted: false, layerInverted: true, isFirstEnabledComponent: true)
        try check(!addNormal.isNoOp && !addNormal.erases &&
                  !addErase.isNoOp && addErase.erases &&
                  !subSecond.isNoOp && subSecond.erases &&
                  subFirst.isNoOp &&
                  !addCompInv.isNoOp && addCompInv.erases &&
                  !addLayerInv.isNoOp && addLayerInv.erases,
                  "Boolean brush live preview accounts for op (.subtract vs .add/.intersect), component.inverted, layer.inverted, and first-component subtract no-op")
    }
}
