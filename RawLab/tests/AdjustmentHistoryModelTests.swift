import RawLabKit
import Foundation
import ImageIO
import UIKit

@_silgen_name("rawlab_preflight_counter_reset")
func rawlabPreflightCounterReset()
@_silgen_name("rawlab_preflight_counter_process")
func rawlabPreflightCounterProcess() -> Int32
@_silgen_name("rawlab_preflight_counter_load_display_image")
func rawlabPreflightCounterLoadDisplayImage() -> Int32
@_silgen_name("rawlab_preflight_counter_cg_full_image")
func rawlabPreflightCounterCGFullImage() -> Int32
@_silgen_name("rawlab_preflight_counter_inspect_lens")
func rawlabPreflightCounterInspectLens() -> Int32
@_silgen_name("rawlab_preflight_counter_inspect_lens_metadata")
func rawlabPreflightCounterInspectLensMetadata() -> Int32
@_silgen_name("rawlab_preflight_counter_look_access")
func rawlabPreflightCounterLookAccess() -> Int32

@main
struct AdjustmentHistoryModelTests {
    private static var checks = 0
    private static func check(_ value: @autoclosure () throws -> Bool, _ message: String) throws {
        guard try value() else { throw NSError(domain: message, code: 1) }
        checks += 1
        print("PASS: \(message)")
    }

    static func main() throws {
        let directory = URL(fileURLWithPath: CommandLine.arguments[1], isDirectory: true)
        let source = directory.appendingPathComponent("source.png")
        try Data([1, 2, 3]).write(to: source)
        var rejectWrite = false
        let store = try EditPersistence(directory: directory.appendingPathComponent("store"), writeData: { data, url in
            if rejectWrite { throw CocoaError(.fileWriteNoPermission) }
            try data.write(to: url, options: .atomic)
        })
        let model = RawEditorViewModel(editPersistence: store)
        let summaryLook = directory.appendingPathComponent("summary.cube")
        try Data("fixture".utf8).write(to: summaryLook)
        model.lutMap["summary-look"] = LUTReference(id: "summary-look", name: "Summary look", sourceURL: summaryLook, isCustom: true)
        try check(model.adjustmentSummaryLookName(kind: "managed", id: "summary-look") == "Summary look",
                  "Summary resolves a readable managed look")
        try FileManager.default.removeItem(at: summaryLook)
        try check(model.adjustmentSummaryLookName(kind: "managed", id: "summary-look") == nil,
                  "Summary rejects a deleted look retained in the metadata cache")
        let identity = PhotoIdentity(resourceIdentifier: "native-history-a")
        model.sourceFile = .externallyManaged(source)
        model.sourceIdentity = identity
        model.sourceKind = .raster
        model.sourceDisplayName = "A"
        model.hasImage = true
        model.acceptImportedEditRecord(try store.readState(for: identity, isX3f: false), settings: .default)
        var settings = RawSettings.default
        try check(model.beginAdjustmentInteraction(settings: settings), "gesture begins with an accepted storage revision")
        for step in 1...30 {
            settings.exposure = Double(step) / 100
            settings.gradingSettings[.shadows] = ColorGradingWheel(hue: 231.25, saturation: 0)
            settings.gradingSettings[.midtones] = ColorGradingWheel(hue: 110.125, saturation: Double(step))
            model.queueSettingsSave(settings)
        }
        try check(model.editSaveWork == nil && store.state(for: identity) == nil,
                  "gesture previews never schedule debounce writes")
        try check(model.endAdjustmentInteraction(settings: settings), "gesture ending saves its final value")
        try check(model.adjustmentSession?.transactions.count == 1 && store.state(for: identity)?.settings == settings,
                  "one gesture creates exactly one transaction")
        let revision = try store.readState(for: identity, isX3f: false)
        model.queueSettingsSave(settings)
        try check(model.saveCurrentSettings(settings) && model.adjustmentSession?.transactions.count == 1,
                  "late SwiftUI value echo does not create a duplicate history entry")
        try check(store.readState(for: identity, isX3f: false).hasSameAdjustments(as: revision), "unchanged echo preserves the committed record")
        try check(model.beginAdjustmentInteraction(settings: settings), "second gesture begins")
        settings.exposure = 0.9
        settings.gradingSettings[.shadows] = ColorGradingWheel(hue: 80, saturation: 75)
        model.queueSettingsSave(settings)
        guard let restored = model.cancelAdjustmentInteraction() else { throw NSError(domain: "missing cancel snapshot", code: 1) }
        settings = restored
        try check(settings.exposure == 0.3 && settings.gradingSettings.shadows == ColorGradingWheel(hue: 231.25, saturation: 0) && model.pendingSettings == nil && model.consumePersistedEditorSettings(settings),
                  "cancel restores the exact gesture start and consumes the observer echo")
        try check(store.readState(for: identity, isX3f: false).hasSameAdjustments(as: revision), "cancel does not write or record history")
        let undo = model.performAdjustmentHistory(undo: true)
        try check(undo.count == 1, "undo returns exactly one photo outcome")
        try check(undo[0].status == .applied, "undo applies the original gesture transaction")
        var rasterDefaults = RawSettings.default
        rasterDefaults.exposureMode = .sensor
        try check(model.adjustmentRestoredSettings == rasterDefaults,
                  "undo publishes the complete raster defaults with sensor exposure")
        try check(store.state(for: identity) == nil, "undo restores record absence")
        _ = model.performAdjustmentHistory(undo: false)
        try check(store.state(for: identity)?.settings.exposure == 0.3,
                  "redo restores the successfully committed gesture")
        model.adjustmentRestoredSettings = nil
        try check(model.beginAdjustmentInteraction(settings: settings), "failed gesture begins")
        settings.exposure = 0.6
        model.queueSettingsSave(settings)
        rejectWrite = true
        try check(!model.endAdjustmentInteraction(settings: settings) && model.pendingSettings == settings,
                  "failed gesture save retains the current edit for retry")
        try check(model.adjustmentSession?.transactions.count == 1 && store.state(for: identity)?.settings.exposure == 0.3,
                  "failed save does not add history or change persistence")
        rejectWrite = false
        try check(model.saveCurrentSettings(settings) && model.adjustmentSession?.transactions.count == 2,
                  "retry saves exactly one new successful transaction")
        var external = settings; external.exposure = 0.8
        try store.save(identity, state: PhotoEditState(settings: external))
        settings.exposure = 1.0
        model.queueSettingsSave(settings)
        try check(model.saveCurrentSettings(settings) && store.state(for: identity)?.settings.exposure == 1.0,
                  "ordinary edits remain usable and replace an external saved value")
        try check(model.adjustmentSession?.transactions.count == 3, "ordinary replacement records one new transaction")
        try check(model.beginAdjustmentInteraction(settings: settings), "new source context can start a gesture")
        model.sourceRevision = UUID()
        try check(model.cancelAdjustmentInteraction() == nil, "stale gesture cancellation cannot restore another source context")
        try model.copyAdjustments(scope: .custom([.exposure, .hslHueRed]), settings: external)
        try check(model.adjustmentSession?.clipboard?[.exposure]?.number == external.exposure &&
                  model.adjustmentSession?.clipboard?.fields == [.exposure, .hslHueRed],
                  "native editor captures exactly the requested exposure and HSL fields")
        try storageRecovery(directory: directory)
        try discardPendingSave(directory: directory)
        try preflight(model, store: store, directory: directory)
        try cancelledImportMetadata(directory: directory)
        try presetCapture(directory: directory)
        try collection(directory: directory)
        try IOSQuickPresetModelChecks.run(directory: directory)
        try IOSBatchFlowModelChecks.preparedSourceChange(directory: directory)
        try IOSBatchFlowModelChecks.launchRequests(directory: directory)
        try recentLookHistory(directory: directory)
        try processingMigrationReset(directory: directory)
        try analogResetHostChecks(directory: directory)
        try processingV4PickerAndRawDetailChecks(directory: directory)
        print("PASS: native adjustment history model (\(checks) assertions)")
    }

    private static func storageRecovery(directory: URL) throws {
        let store = try EditPersistence(directory: directory.appendingPathComponent("recovered-store"))
        let identity = PhotoIdentity(resourceIdentifier: "recovered-photo")
        // SDR 对比度保存为倍率，界面上的 +12 对应 1.12。
        var saved = RawSettings.default; saved.exposure = 0.7; saved.contrast = 1.12
        try store.save(identity, state: PhotoEditState(settings: saved))
        let model = RawEditorViewModel(editPersistence: store)
        model.sourceFile = .externallyManaged(directory.appendingPathComponent("source.png"))
        model.sourceIdentity = identity; model.sourceKind = .raster; model.hasImage = true
        model.editPersistence = nil; model.adjustmentSession = nil
        model.openEditPersistence = { store }
        model.acceptImportedEditRecord(nil, settings: .default)
        model.retrySave(settings: .default)
        try check(model.adjustmentRestoredSettings == saved && model.loadedEditRecord?.state?.settings == saved,
                  "recovering an unread store restores saved settings before the next edit")
        var next = model.adjustmentRestoredSettings!; next.exposure = 0.9
        model.queueSettingsSave(next)
        try check(model.saveCurrentSettings(next), "the first edit after recovery saves successfully")
        try check(store.readState(for: identity, isX3f: false).state?.settings == next,
                  "the first edit after recovery preserves other saved adjustments")
        try check(model.performAdjustmentHistory(undo: true).first?.status == .applied &&
                  store.readState(for: identity, isX3f: false).state?.settings == saved && model.adjustmentRestoredSettings == saved,
                  "recovered history retains the real saved before state")

        model.editPersistence = nil; model.adjustmentSession = nil
        model.acceptImportedEditRecord(nil, settings: .default)
        var pending = RawSettings.default; pending.exposure = 1.1
        model.queueSettingsSave(pending)
        model.openEditPersistence = { throw CocoaError(.fileReadNoPermission) }
        model.retrySave(settings: pending)
        try check(model.pendingSettings == pending && store.state(for: identity)?.settings == saved,
                  "failed store recovery preserves pending edits and the existing disk record")
        model.openEditPersistence = { store }
        model.retrySave(settings: pending)
        try check(model.pendingSettings == nil && store.state(for: identity)?.settings == pending,
                  "retry reopens the unavailable store even with pending edits")
        try check(model.performAdjustmentHistory(undo: true).first?.status == .applied &&
                  store.state(for: identity)?.settings == saved,
                  "retrying unread edits preserves the original saved adjustments in undo")
    }

    private static func discardPendingSave(directory: URL) throws {
        let store = try EditPersistence(directory: directory.appendingPathComponent("discard-store"))
        let identity = PhotoIdentity(resourceIdentifier: "discard-photo")
        var saved = RawSettings.default; saved.exposure = 0.4
        try store.save(identity, state: PhotoEditState(settings: saved))
        let record = try store.readState(for: identity, isX3f: false)
        let model = RawEditorViewModel(editPersistence: store)
        model.sourceFile = .externallyManaged(directory.appendingPathComponent("source.png"))
        model.sourceIdentity = identity; model.sourceKind = .raster; model.hasImage = true
        model.acceptImportedEditRecord(record, settings: saved)
        var pending = saved; pending.exposure = 1.2
        model.queueSettingsSave(pending)
        model.failedDraftSource = model.editorEditSource
        model.hasAdjustmentDraft = true
        model.editSaveState = .failed("injected draft failure")
        // 放弃失败草稿会重新排入普通保存；恢复已保存参数必须取消它。
        model.discardDraftSaveFailure(settings: pending)
        let restored = try model.restoreCommittedSettings()
        try check(restored == saved && model.pendingSettings == nil && model.editSaveWork == nil &&
                  !model.hasFailedDraftSave && model.adjustmentTargetIsCurrent(identity.key),
                  "discard clears queued, pending and failed state for collection operations")
        try check(model.consumePersistedEditorSettings(restored), "discard consumes the UI settings echo")
        RunLoop.current.run(until: Date().addingTimeInterval(0.5))
        try check(store.readState(for: identity, isX3f: false) == record && model.adjustmentSession?.transactions.isEmpty == true,
                  "discarded values cannot be saved later by the debounce callback")
    }

    private static func recentLookHistory(directory: URL) throws {
        var failWrite = false
        let store = try EditPersistence(directory: directory.appendingPathComponent("look-browser")) { data, url in
            if failWrite { throw CocoaError(.fileWriteNoPermission) }
            try data.write(to: url, options: .atomic)
        }
        let model = RawEditorViewModel(editPersistence: store)
        let identity = PhotoIdentity(resourceIdentifier: "look-browser")
        model.sourceFile = .externallyManaged(directory.appendingPathComponent("source.png"))
        model.sourceIdentity = identity; model.sourceKind = .raster; model.hasImage = true
        model.acceptImportedEditRecord(try store.readState(for: identity, isX3f: false), settings: .default)
        model.availableLUTs = [LUTOption(id: "first", name: "Été"), LUTOption(id: "second", name: "Winter")]
        let firstURL = directory.appendingPathComponent("first.cube"), secondURL = directory.appendingPathComponent("second.cube")
        try Data("fixture".utf8).write(to: firstURL); try Data("fixture".utf8).write(to: secondURL)
        model.lutMap = ["first": LUTReference(id: "first", name: "Été", sourceURL: firstURL, isCustom: true),
                        "second": LUTReference(id: "second", name: "Winter", sourceURL: secondURL, isCustom: true)]
        var settings = RawSettings.default; settings.lutID = "first"
        model.queueSettingsSave(settings)
        try check(model.saveCurrentSettings(settings) && model.recentLooks.ids == ["first"], "Saved look application updates recent")
        failWrite = true; settings.lutID = "second"; model.queueSettingsSave(settings)
        try check(!model.saveCurrentSettings(settings) && model.recentLooks.ids == ["first"], "Failed look save preserves recent history")
        failWrite = false
        try check(model.saveCurrentSettings(settings) && model.recentLooks.ids == ["second", "first"], "Successful retry records the same applied look")
        let restored = RawEditorViewModel(editPersistence: store)
        try check(restored.recentLooks == model.recentLooks, "Recent look preferences survive model recreation")
        restored.availableLUTs = [LUTOption(id: "first", name: "Renamed"), LUTOption(id: "second", name: "Winter")]
        restored.lutMap = model.lutMap
        try FileManager.default.removeItem(at: secondURL)
        restored.pruneRecentLooks()
        try check(restored.recentLooks.ids == ["first"], "Missing managed bytes are pruned while renamed identity survives")
    }

    private static func collection(directory: URL) throws {
        let store = try EditPersistence(directory: directory.appendingPathComponent("collection-edits"))
        let model = RawEditorViewModel(editPersistence: store)
        let format = UIGraphicsImageRendererFormat(); format.scale = 1
        let image = UIGraphicsImageRenderer(size: CGSize(width: 40, height: 30), format: format).image { context in
            UIColor(red: 0.2, green: 0.3, blue: 0.4, alpha: 1).setFill()
            context.fill(CGRect(x: 0, y: 0, width: 40, height: 30))
        }
        let file = directory.appendingPathComponent("collection-native.png")
        try image.pngData()!.write(to: file)
        let a = PhotoIdentity(resourceIdentifier: "native-collection-source")
        let b = PhotoIdentity(resourceIdentifier: "native-collection-target")
        model.sourceFile = .externallyManaged(file); model.sourceIdentity = a; model.sourceKind = .raster
        model.sourceDisplayName = "same.png"; model.hasImage = true
        model.acceptImportedEditRecord(try store.readState(for: a, isX3f: false), settings: .default)
        var settings = RawSettings.default; settings.exposure = 0.75
        model.queueSettingsSave(settings)
        try check(model.saveCurrentSettings(settings), "collection source saves before synchronization capture")
        model.batchSelection.append(model.currentAdjustmentPhoto!)
        model.batchSelection.append(.init(identity: b, displayName: "same.png", file: .externallyManaged(file), isRaw: false))
        try model.copyAdjustments(scope: .custom([.contrast]), settings: settings)
        let clipboard = model.adjustmentSession?.clipboard
        model.hasAdjustmentDraft = true
        var blocked = false
        do { _ = try model.captureCollectionSynchronization(scope: .custom([.exposure]), settings: settings) } catch { blocked = true }
        try check(blocked, "native collection source draft blocks capture")
        model.hasAdjustmentDraft = false
        let sync = try model.captureCollectionSynchronization(scope: .custom([.exposure]), settings: settings)
        try check(sync.photos.map(\.id) == [b.key] && model.adjustmentSession?.clipboard == clipboard,
                  "native collection capture excludes source and preserves clipboard")
        var prepared: Result<IOSPreparedAdjustmentTransfer, Error>?
        model.prepareAdjustmentPaste(sync.payload, photos: sync.photos, action: .synchronize) { prepared = $0 }
        let deadline = Date().addingTimeInterval(30)
        while prepared == nil && Date() < deadline { RunLoop.current.run(until: Date().addingTimeInterval(0.02)) }
        guard let prepared else { throw NSError(domain: "collection preparation timed out", code: 1) }
        let operation = try prepared.get()
        let results = model.applyAdjustmentPaste(operation, skipping: [])
        try check(results.map(\.status) == [.applied] && model.batchSelection.selection.lastSynchronization == operation.id,
                  "native synchronization saves target and retains its transaction entry")
        model.sourceIdentity = b; model.sourceRevision = UUID()
        model.acceptImportedEditRecord(try store.readState(for: b, isX3f: false), settings: settings)
        _ = model.batchSelection.selection.beginEditing(b.key)
        settings.contrast = 0.4; model.queueSettingsSave(settings)
        try check(model.saveCurrentSettings(settings), "native micro-edit commits only the current collection photo")
        model.batchSelection.selection.returnToCollection()
        try check(model.batchSelection.selection.returnPosition == b.key && model.batchSelection.selection.selected == Set([a.key, b.key])
            && model.batchSelection.selection.lastSynchronization == operation.id, "micro-edit return preserves collection and synchronization history")
        model.hasAdjustmentDraft = true
        let draft = model.batchSelection.prepareExport(store: store, skipping: [], format: .jpeg, longEdge: nil, x3fDefaultMode: { _ in .legacy }, probeHDR: { _ in false },
            validateActive: model.validateCollectionActive, resolveLook: { _ in (nil, nil) })
        try check(!draft.ready && draft.rows.first { $0.id == b.key }?.error != nil, "native export preflight inspects the active editor draft")
        let skipped = model.batchSelection.prepareExport(store: store, skipping: [b.key], format: .jpeg, longEdge: nil, x3fDefaultMode: { _ in .legacy }, probeHDR: { _ in false },
            validateActive: model.validateCollectionActive, resolveLook: { _ in (nil, nil) })
        try check(skipped.ready && model.hasAdjustmentDraft && model.batchSelection.selection.selected.contains(b.key),
                  "native export Skip preserves the active draft and selection")
        model.hasAdjustmentDraft = false
        let review = model.batchSelection.prepareExport(store: store, skipping: [], format: .jpeg, longEdge: nil, x3fDefaultMode: { _ in .legacy }, probeHDR: { _ in false },
            validateActive: model.validateCollectionActive, resolveLook: { _ in (nil, nil) })
        let journal = try BatchJournalStore(directory: directory.appendingPathComponent("collection-jobs"))
        let job = try model.batchSelection.freeze(review, store: store, journal: journal, validateActive: model.validateCollectionActive)
        settings.exposure = -0.5; model.queueSettingsSave(settings)
        try check(model.saveCurrentSettings(settings), "editor remains independently editable after freezing")
        let batch = BatchExportModel(job: job, journalStore: journal)
        let bytes = try job.targets.map { try batch.render(target: $0, settings: job.settings(for: $0), look: job.look(for: $0), longEdge: nil) }
        try check(bytes[0] != bytes[1] && job.targets[1].frozen?.settings.exposure == 0.75,
                  "native JPEG rendering retains per-photo contrast and ignores later editor exposure")
    }

    private static func presetCapture(directory: URL) throws {
        var rejectWrite = false
        let store = try EditPersistence(directory: directory.appendingPathComponent("preset-edits"), writeData: { data, url in
            if rejectWrite { throw CocoaError(.fileWriteNoPermission) }
            try data.write(to: url, options: .atomic)
        })
        let library = AdjustmentPresetStore(directory: directory.appendingPathComponent("preset-library"))
        let model = RawEditorViewModel(editPersistence: store, presetStore: library)
        let source = directory.appendingPathComponent("preset-source.png")
        try Data([1, 2, 3]).write(to: source)
        let identity = PhotoIdentity(resourceIdentifier: "preset-capture")
        model.sourceFile = .externallyManaged(source); model.sourceIdentity = identity
        model.sourceKind = .raster; model.hasImage = true
        model.acceptImportedEditRecord(try store.readState(for: identity, isX3f: false), settings: .default)
        var settings = RawSettings.default; settings.exposure = 0.75
        model.queueSettingsSave(settings)
        try check(model.saveCurrentSettings(settings), "preset source edit commits before capture")
        try model.copyAdjustments(scope: .custom([.contrast]), settings: settings)
        let clipboard = model.adjustmentSession?.clipboard
        let revision = try store.readState(for: identity, isX3f: false)
        let historyCount = model.adjustmentSession?.transactions.count
        let captured = try model.capturePresetAdjustments(scope: .custom([.exposure]), settings: settings)
        _ = try library.create(name: "Native iOS", payload: captured)
        try check(captured.fields == [.exposure] && captured[.exposure]?.number == 0.75,
                  "preset capture uses the exact selected committed values")
        try check(try model.adjustmentSession?.clipboard == clipboard && model.adjustmentSession?.transactions.count == historyCount
                  && store.readState(for: identity, isX3f: false).hasSameAdjustments(as: revision),
                  "preset capture and library save leave clipboard, photo receipt and history unchanged")
        model.hasAdjustmentDraft = true
        var rejected = false
        do { _ = try model.capturePresetAdjustments(scope: .all, settings: settings) } catch { rejected = true }
        try check(rejected, "unresolved geometry draft prevents preset capture")
        model.hasAdjustmentDraft = false
        settings.exposure = 1.0; model.queueSettingsSave(settings); rejectWrite = true
        try check(!model.saveCurrentSettings(settings), "preset capture fixture retains failed pending edits")
        rejected = false
        do { _ = try model.capturePresetAdjustments(scope: .all, settings: settings) } catch { rejected = true }
        try check(rejected && model.adjustmentSession?.clipboard == clipboard,
                  "failed pending photo save prevents preset capture without changing clipboard")
        rejectWrite = false
        try check(model.saveCurrentSettings(settings), "preset source can recover through the existing save retry")
        let historyBeforeExternal = model.adjustmentSession?.transactions.map(\.id)
        var external = settings; external.exposure = 1.4
        try store.save(identity, state: PhotoEditState(settings: external))
        let externalReceipt = try store.readState(for: identity, isX3f: false)
        var capturedExternal: AdjustmentTransferPayload?
        rejected = false
        do { capturedExternal = try model.capturePresetAdjustments(scope: .custom([.exposure]), settings: settings) } catch { rejected = true }
        try check(!rejected && capturedExternal?[.exposure]?.number == settings.exposure && store.readState(for: identity, isX3f: false).state?.settings.exposure == 1.4 && library.list().count == 1 &&
                  model.adjustmentSession?.clipboard == clipboard && model.adjustmentSession?.transactions.map(\.id) == historyBeforeExternal,
                  "external disk edits do not block preset capture from the session's committed snapshot")
        model.acceptImportedEditRecord(externalReceipt, settings: external)
        settings = external
        var uncommitted = settings; uncommitted.exposure = 1.8
        rejected = false
        do { _ = try model.capturePresetAdjustments(scope: .custom([.exposure]), settings: uncommitted) } catch { rejected = true }
        try check(rejected, "pure preset capture rejects values outside the committed snapshot")
        try Data([4, 5, 6, 7]).write(to: source)
        rejected = false
        do { _ = try model.capturePresetAdjustments(scope: .custom([.exposure]), settings: settings) } catch { rejected = true }
        try check(try rejected && library.list().count == 1 && model.adjustmentSession?.clipboard == clipboard,
                  "changed source identity blocks capture and preserves the existing library")
    }

    private static func cancelledImportMetadata(directory: URL) throws {
        let store = try EditPersistence(directory: directory.appendingPathComponent("cancel-store"))
        let identity = PhotoIdentity(resourceIdentifier: "cancel-original"), other = PhotoIdentity(resourceIdentifier: "cancel-other")
        var settings = RawSettings.default; settings.lutID = "retained-unavailable-look"
        let state = PhotoEditState(settings: settings).replacing(settings: settings, preservingFilmID: nil)
        try store.save(identity, state: state)
        let before = try store.readState(for: identity, isX3f: false)
        let queue = DispatchQueue(label: "cancelled-import-metadata")
        var deliveries: [() -> Void] = []
        let model = RawEditorViewModel(editPersistence: store, importQueue: queue, resultDelivery: { deliveries.append($0) })
        let png = directory.appendingPathComponent("valid.png")
        model.sourceFile = .externallyManaged(png)
        model.sourceIdentity = identity; model.sourceKind = .raster; model.hasImage = true
        model.currentPreviewSettings = settings; model.committedPreviewSettings = settings
        model.acceptImportedEditRecord(before, settings: settings)
        queue.suspend()
        let request = model.importImage(from: .raster(png), identity: other)
        model.cancelImageImport(request)
        queue.resume(); queue.sync {}
        deliveries.forEach { $0() }
        model.queueSettingsSave(settings)
        try check(model.saveCurrentSettings(settings), "retained photo remains editable after cancelling a new import")
        try check(store.readState(for: identity, isX3f: false).hasSameAdjustments(as: before) && model.adjustmentSession?.transactions.isEmpty == true,
                  "cancelled import retains explicit nil metadata without a false edit transaction")
        settings.exposure = 0.2
        model.queueSettingsSave(settings)
        try check(model.saveCurrentSettings(settings) && store.state(for: identity)?.filmID == nil && store.state(for: other) == nil,
                  "scalar save after cancelled import keeps the original receipt, identity and nil film metadata")
    }

    private static func preflight(_ model: RawEditorViewModel, store: EditPersistence, directory: URL) throws {
        let png = directory.appendingPathComponent("valid.png")
        let format = UIGraphicsImageRendererFormat(); format.scale = 1
        let image = UIGraphicsImageRenderer(size: CGSize(width: 40, height: 30), format: format).image { context in
            UIColor.blue.setFill(); context.fill(CGRect(x: 0, y: 0, width: 40, height: 30))
        }
        try image.pngData()!.write(to: png)
        let bad = directory.appendingPathComponent("invalid.png")
        try Data("not an image".utf8).write(to: bad)
        let goodID = PhotoIdentity(resourceIdentifier: "valid-target"), badID = PhotoIdentity(resourceIdentifier: "invalid-target")
        let payload = try AdjustmentTransferPayload(source: .init(identifier: "source", isRaw: false, processingVersion: 2, recipe: nil),
                                                    values: ["light.exposure": .number(0.4)])
        var result: Result<IOSPreparedAdjustmentTransfer, Error>?
        model.prepareAdjustmentPaste(payload, photos: [
            .init(identity: goodID, displayName: "valid", file: .externallyManaged(png), isRaw: false),
            .init(identity: badID, displayName: "invalid", file: .externallyManaged(bad), isRaw: false)
        ]) { result = $0 }
        let deadline = Date().addingTimeInterval(30)
        while result == nil && Date() < deadline { RunLoop.current.run(until: Date().addingTimeInterval(0.02)) }
        guard let result else { throw NSError(domain: "preflight timed out", code: 1) }
        let operation = try result.get()
        try check(operation.targets.first { $0.id == goodID.key }?.error == nil, "actual display decoder accepts valid target pixels")
        try check(operation.targets.first { $0.id == badID.key }?.error != nil, "preflight rejects an undecodable target before any persistence")
        let blocked = model.applyAdjustmentPaste(operation, skipping: [])
        try check(blocked.allSatisfy { $0.status == .blocked } && store.state(for: goodID) == nil,
                  "one invalid target prevents default application to every target")
        let applied = model.applyAdjustmentPaste(operation, skipping: [badID.key])
        try check(applied.first { $0.targetID == goodID.key }?.status == .applied && store.state(for: badID) == nil,
                  "explicit skip applies only the compatible target")
        let saved = try store.readState(for: goodID, isX3f: false)
        _ = model.applyAdjustmentPaste(operation, skipping: [badID.key])
        try check(store.readState(for: goodID, isX3f: false).hasSameAdjustments(as: saved), "successful target is not rewritten on retry")
        let lens = try AdjustmentTransferPayload(source: .init(identifier: "raw-source", isRaw: true, processingVersion: 2, recipe: nil),
            values: ["geometry.lens.profile_id": .string("fixture-profile")])
        var pendingLens: Result<IOSPreparedAdjustmentTransfer, Error>?
        model.prepareAdjustmentPaste(lens, photos: [.init(identity: goodID, displayName: "valid", file: .externallyManaged(png), isRaw: false)]) { pendingLens = $0 }
        let lensDeadline = Date().addingTimeInterval(30)
        while pendingLens == nil && Date() < lensDeadline { RunLoop.current.run(until: Date().addingTimeInterval(0.02)) }
        guard let lensResult = pendingLens else { throw NSError(domain: "lens preflight timed out", code: 1) }
        let lensOperation = try lensResult.get()
        // #203 起栅格图允许保留未启用校正的手动镜头资料，只在请求校正时才要求真实标定。
        try check(lensOperation.targets.first?.error == nil,
                  "an inactive manual lens profile does not block a raster target")
        let lensOutcome = model.applyAdjustmentPaste(lensOperation, skipping: [])
        let afterLens = try store.readState(for: goodID, isX3f: false)
        try check(lensOutcome.first?.status == .applied &&
                  afterLens.state?.settings.lensSettings.profileID == "fixture-profile" &&
                  afterLens.state?.settings.lensSettings.isEnabled == false,
                  "raster keeps an inactive manual profile without claiming correction")

        // #510: Metadata-only preflight (0 full pixel decodes) + hoisted O(looks) look checks.
        let largeJPEG = directory.appendingPathComponent("preflight-large.jpg")
        let largeImage = UIGraphicsImageRenderer(size: CGSize(width: 1600, height: 1200), format: format).image { ctx in
            UIColor.red.setFill(); ctx.fill(CGRect(x: 0, y: 0, width: 1600, height: 1200))
        }
        try largeImage.jpegData(compressionQuality: 0.85)!.write(to: largeJPEG)
        let corruptRAW = directory.appendingPathComponent("corrupt-target.arw")
        try Data("not a raw file".utf8).write(to: corruptRAW)

        let lookCount = 5
        for i in 0..<lookCount {
            let lookURL = directory.appendingPathComponent("preflight-look-\(i).cube")
            try Data("TITLE \"Test\"\nLUT_3D_SIZE 2\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n".utf8).write(to: lookURL)
            model.lutMap["preflight-look-\(i)"] = LUTReference(id: "preflight-look-\(i)", name: "Look \(i)", sourceURL: lookURL, isCustom: true)
        }

        let targetIDs = (0..<4).map { PhotoIdentity(resourceIdentifier: "preflight-zero-decode-\($0)") }
        let targetPhotos = targetIDs.enumerated().map { idx, id in
            IOSAdjustmentPhoto(identity: id, displayName: "target-\(idx)",
                               file: .externallyManaged(idx.isMultiple(of: 2) ? png : largeJPEG), isRaw: false)
        }
        rawlabPreflightCounterReset()
        var batchResult: Result<IOSPreparedAdjustmentTransfer, Error>?
        model.prepareAdjustmentPaste(payload, photos: targetPhotos) { batchResult = $0 }
        let batchDeadline = Date().addingTimeInterval(30)
        while batchResult == nil && Date() < batchDeadline { RunLoop.current.run(until: Date().addingTimeInterval(0.02)) }
        let batchOp = try batchResult!.get()
        try check(batchOp.targets.allSatisfy { $0.error == nil },
                  "metadata-only preflight accepts valid PNG and large JPEG targets")
        try check(rawlabPreflightCounterProcess() == 0 &&
                  rawlabPreflightCounterLoadDisplayImage() == 0 &&
                  rawlabPreflightCounterCGFullImage() == 0,
                  "raster non-WB preflight performs 0 pixel decodes (process=\(rawlabPreflightCounterProcess()) loadDisplay=\(rawlabPreflightCounterLoadDisplayImage()) cgFull=\(rawlabPreflightCounterCGFullImage()))")
        try check(rawlabPreflightCounterLookAccess() == Int32(lookCount),
                  "look readability is hoisted O(looks)=\(lookCount) across \(targetPhotos.count) targets (got \(rawlabPreflightCounterLookAccess()))")

        // Active lens request on raster targets uses inspect_lens_metadata_v2 with 0 pixel decodes.
        let activeLensPayload = try AdjustmentTransferPayload(
            source: .init(identifier: "raw-source", isRaw: true, processingVersion: 2, recipe: nil),
            values: ["geometry.lens.distortion": .boolean(true)])
        rawlabPreflightCounterReset()
        var activeLensRes: Result<IOSPreparedAdjustmentTransfer, Error>?
        model.prepareAdjustmentPaste(activeLensPayload, photos: [targetPhotos[0], targetPhotos[1]]) { activeLensRes = $0 }
        let activeLensDeadline = Date().addingTimeInterval(30)
        while activeLensRes == nil && Date() < activeLensDeadline { RunLoop.current.run(until: Date().addingTimeInterval(0.02)) }
        let activeLensOp = try activeLensRes!.get()
        try check(activeLensOp.targets.allSatisfy { $0.error != nil },
                  "active lens request rejects raster targets lacking EXIF/lens match")
        try check(rawlabPreflightCounterProcess() == 0 &&
                  rawlabPreflightCounterLoadDisplayImage() == 0 &&
                  rawlabPreflightCounterCGFullImage() == 0 &&
                  rawlabPreflightCounterInspectLensMetadata() == 2,
                  "raster lens preflight uses inspect_lens_metadata_v2 with 0 pixel decodes (process=\(rawlabPreflightCounterProcess()) loadDisplay=\(rawlabPreflightCounterLoadDisplayImage()) inspectMeta=\(rawlabPreflightCounterInspectLensMetadata()))")

        // Corrupt RAW fails preflight with 0 full decodes.
        let corruptID = PhotoIdentity(resourceIdentifier: "corrupt-raw-target")
        rawlabPreflightCounterReset()
        var corruptRes: Result<IOSPreparedAdjustmentTransfer, Error>?
        model.prepareAdjustmentPaste(payload, photos: [.init(identity: corruptID, displayName: "corrupt.arw", file: .externallyManaged(corruptRAW), isRaw: true)]) { corruptRes = $0 }
        let corruptDeadline = Date().addingTimeInterval(30)
        while corruptRes == nil && Date() < corruptDeadline { RunLoop.current.run(until: Date().addingTimeInterval(0.02)) }
        let corruptOp = try corruptRes!.get()
        try check(corruptOp.targets.first?.error != nil && rawlabPreflightCounterProcess() == 0,
                  "corrupt RAW target fails preflight with 0 pixel decodes")

        if let rawPath = ProcessInfo.processInfo.environment["RAWLAB_TEST_RAW"], !rawPath.isEmpty {
            let rawURL = URL(fileURLWithPath: rawPath)
            let rawID = PhotoIdentity(resourceIdentifier: "preflight-real-raw-\(UUID().uuidString)")
            rawlabPreflightCounterReset()
            var rawRes: Result<IOSPreparedAdjustmentTransfer, Error>?
            model.prepareAdjustmentPaste(payload, photos: [.init(identity: rawID, displayName: rawURL.lastPathComponent, file: .externallyManaged(rawURL), isRaw: true)]) { rawRes = $0 }
            let rawDeadline = Date().addingTimeInterval(30)
            while rawRes == nil && Date() < rawDeadline { RunLoop.current.run(until: Date().addingTimeInterval(0.02)) }
            let rawOp = try rawRes!.get()
            try check(rawOp.targets.first?.error == nil && rawlabPreflightCounterProcess() == 0 &&
                      rawlabPreflightCounterInspectLens() >= 1,
                      "real RAW non-WB preflight succeeds via inspect_lens_v2 with 0 sony2fuji_process decodes")

            rawlabPreflightCounterReset()
            var rawLensRes: Result<IOSPreparedAdjustmentTransfer, Error>?
            model.prepareAdjustmentPaste(activeLensPayload, photos: [.init(identity: rawID, displayName: rawURL.lastPathComponent, file: .externallyManaged(rawURL), isRaw: true)]) { rawLensRes = $0 }
            let rawLensDeadline = Date().addingTimeInterval(30)
            while rawLensRes == nil && Date() < rawLensDeadline { RunLoop.current.run(until: Date().addingTimeInterval(0.02)) }
            _ = try rawLensRes!.get()
            try check(rawlabPreflightCounterProcess() == 0 && rawlabPreflightCounterInspectLens() >= 1,
                      "real RAW lens preflight runs inspect_lens_v2 with 0 sony2fuji_process decodes")
        }

    }

    /// 复位走宿主入口（RawEditorViewModel 的复位事务）：没有 Analog 引擎时已保存的 Analog 数据必须原样保留。
    private static func analogResetHostChecks(directory: URL) throws {
        defer { RawEditorViewModel.analogAvailabilityOverride = nil }
        for available in [false, true] {
            RawEditorViewModel.analogAvailabilityOverride = available
            for scope in [EditorAdjustmentScope.all, .group(.looks)] {
                let store = try EditPersistence(directory: directory.appendingPathComponent("analog-reset-\(available)-\(scope)"))
                let model = RawEditorViewModel(editPersistence: store)
                let source = directory.appendingPathComponent("analog-reset.png")
                try Data([1, 2, 3, 4]).write(to: source)
                model.sourceFile = .externallyManaged(source)
                model.sourceIdentity = PhotoIdentity(resourceIdentifier: "analog-reset-asset", contentIdentifier: "analog-reset-bytes")
                model.sourceKind = .raw
                model.hasImage = true
                var settings = RawSettings.default
                var diffusion = OpticalDiffusionSettings(); diffusion.enabled = true; diffusion.intensity = 1.5
                var film = FilmEmulsionSettings(); film.enabled = true; film.stock = "Portra 400"
                settings.opticalDiffusionSettings = diffusion
                settings.filmEmulsionSettings = film
                settings.exposure = 0.7
                let draft = EditorDraftSnapshot(geometry: nil, lens: nil, tool: .film)
                let revision = UUID()
                let result = model.prepareReset(scope, settings: settings, revision: revision, draft: draft)
                if !available && scope == .group(.looks) {
                    guard case .unchanged = result else {
                        throw NSError(domain: "looks-group reset without an engine must be unchanged", code: 1)
                    }
                    try check(true, "looks-group reset without an engine changes nothing and keeps Analog data")
                    continue
                }
                guard case .prepared(let prepared) = result,
                      let state = model.commitReset(prepared, settings: settings, revision: revision, draft: draft) else {
                    throw NSError(domain: "analog reset must commit (available=\(available), scope=\(scope))", code: 1)
                }
                if available {
                    try check(state.settings.opticalDiffusion == nil && state.settings.filmEmulsion == nil,
                              "iOS reset clears Analog when the engine is registered (scope=\(scope))")
                } else {
                    try check(state.settings.opticalDiffusionSettings == diffusion && state.settings.filmEmulsionSettings == film,
                              "iOS reset keeps saved Analog data without an engine (scope=\(scope))")
                }
                if scope == .all { try check(state.settings.exposure == 0, "iOS all-reset still clears other fields") }
            }
        }
    }

    private static func processingMigrationReset(directory: URL) throws {
        let storeRoot = directory.appendingPathComponent("migration-reset-model")
        var rejectResetWrite = false
        let store = try EditPersistence(directory: storeRoot, writeData: { data, url in
            if rejectResetWrite { throw CocoaError(.fileWriteNoPermission) }
            try data.write(to: url, options: .atomic)
        })
        let model = RawEditorViewModel(editPersistence: store)
        let source = directory.appendingPathComponent("migration-reset.png")
        try Data([1, 2, 3, 4]).write(to: source)
        let identity = PhotoIdentity(resourceIdentifier: "model-reset-asset", contentIdentifier: "model-reset-bytes")
        var old = RawSettings.default; old.processing = .c5; old.exposure = 0.6; old.contrast = 1.15
        let original = PhotoEditState(settings: old, filmID: "legacy-film", updatedAt: Date(timeIntervalSince1970: 20))
        try store.save(identity, state: original)
        var newer = old; newer.processing = .v3
        let migrated = original.replacing(settings: newer, preservingFilmID: original.filmID)
        let quality = ProcessingMigrationQuality(rgbRMSE: 0.001, p99Error: 0.002, worstTileRMSE: 0.002,
                                                 detailRMSE: 0.001, evaluations: 20)
        let accepted = try store.commitProcessingMigration(expected: store.readState(for: identity, isX3f: false),
                                                           candidate: migrated, quality: quality)
        model.sourceFile = .externallyManaged(source)
        model.sourceIdentity = identity
        model.sourceKind = .raw
        model.sourceDisplayName = "MigrationReset"
        model.hasImage = true
        model.acceptImportedEditRecord(accepted, settings: newer)
        model.adjustmentSession?.adoptProcessingMigration(accepted)
        model.processingMigrationReceipt = try store.processingMigration(for: identity)
        try check(model.processingMigrationReceipt?.status == .migrated && model.processingMigrationStatus != nil,
                  "imported migrated photo exposes processingMigrationReceipt in RawEditorViewModel")

        let draft = EditorDraftSnapshot(geometry: nil, lens: nil, tool: .film)
        let partialRev = UUID()
        guard case .prepared(let partial) = model.prepareReset(.group(.light), settings: newer, revision: partialRev, draft: draft),
              let partialCandidate = model.commitReset(partial, settings: newer, revision: partialRev, draft: draft) else {
            throw NSError(domain: "partial reset preparation failed", code: 1)
        }
        model.queueSettingsSave(partialCandidate.settings)
        try check(model.saveCurrentSettings(partialCandidate.settings) &&
                  model.processingMigrationReceipt?.status == .migrated &&
                  (try store.processingMigration(for: identity)?.status) == .migrated,
                  "partial group reset keeps processingMigrationReceipt in memory and on disk")

        // Active interaction cancelled after a pending full-reset intent must clear pendingResetMigrationClear and not leak to manual zeroing.
        try check(model.beginAdjustmentInteraction(settings: partialCandidate.settings), "interaction begins before cancel-leak check")
        let cancelRev = UUID()
        guard case .prepared(let cancelledReset) = model.prepareReset(.all, settings: partialCandidate.settings, revision: cancelRev, draft: draft),
              let cancelledCandidate = model.commitReset(cancelledReset, settings: partialCandidate.settings, revision: cancelRev, draft: draft) else {
            throw NSError(domain: "cancel-leak reset preparation failed", code: 1)
        }
        model.queueSettingsSave(cancelledCandidate.settings)
        try check(model.pendingResetMigrationClear != nil, "reset-all queues pendingResetMigrationClear before interaction cancel")
        let restoredFromCancel = model.cancelAdjustmentInteraction()
        try check(restoredFromCancel == partialCandidate.settings && model.pendingResetMigrationClear == nil,
                  "cancelAdjustmentInteraction clears pendingResetMigrationClear")
        var manualNeutral = cancelledCandidate.settings
        manualNeutral.lutID = nil
        model.queueSettingsSave(manualNeutral)
        try check(model.saveCurrentSettings(manualNeutral) &&
                  model.processingMigrationReceipt?.status == .migrated &&
                  (try store.processingMigration(for: identity)?.status) == .migrated,
                  "manual zeroing after cancelAdjustmentInteraction does not clear processingMigrationReceipt")

        // Failed full reset -> restoreCommittedSettings (discard) -> partial reset must also preserve the receipt.
        var lightOnly = manualNeutral; lightOnly.exposure = 0.45
        model.queueSettingsSave(lightOnly)
        try check(model.saveCurrentSettings(lightOnly), "re-apply single-group edit before failed-reset discard check")
        rejectResetWrite = true
        let failedRev = UUID()
        guard case .prepared(let failedFull) = model.prepareReset(.all, settings: lightOnly, revision: failedRev, draft: draft),
              let failedCandidate = model.commitReset(failedFull, settings: lightOnly, revision: failedRev, draft: draft) else {
            throw NSError(domain: "failed full reset preparation failed", code: 1)
        }
        model.queueSettingsSave(failedCandidate.settings)
        try check(!model.saveCurrentSettings(failedCandidate.settings) && model.pendingResetMigrationClear != nil,
                  "failed full reset retains pendingResetMigrationClear for retry until discarded")
        let discarded = try model.restoreCommittedSettings()
        try check(discarded == lightOnly && model.pendingResetMigrationClear == nil,
                  "restoreCommittedSettings clears pendingResetMigrationClear on discard")
        rejectResetWrite = false
        let postDiscardRev = UUID()
        guard case .prepared(let postDiscardPartial) = model.prepareReset(.group(.light), settings: discarded, revision: postDiscardRev, draft: draft),
              let postDiscardCandidate = model.commitReset(postDiscardPartial, settings: discarded, revision: postDiscardRev, draft: draft) else {
            throw NSError(domain: "post-discard partial reset preparation failed", code: 1)
        }
        model.queueSettingsSave(postDiscardCandidate.settings)
        try check(model.saveCurrentSettings(postDiscardCandidate.settings) &&
                  model.processingMigrationReceipt?.status == .migrated &&
                  (try store.processingMigration(for: identity)?.status) == .migrated,
                  "partial reset after failed-reset discard preserves processingMigrationReceipt")

        var beforeFinalReset = postDiscardCandidate.settings; beforeFinalReset.exposure = 0.5
        model.queueSettingsSave(beforeFinalReset)
        try check(model.saveCurrentSettings(beforeFinalReset), "re-apply edit before final full reset")
        let allRev = UUID()
        guard case .prepared(let full) = model.prepareReset(.all, settings: beforeFinalReset, revision: allRev, draft: draft),
              let fullCandidate = model.commitReset(full, settings: beforeFinalReset, revision: allRev, draft: draft) else {
            throw NSError(domain: "full reset preparation failed", code: 1)
        }
        model.queueSettingsSave(fullCandidate.settings)
        try check(model.saveCurrentSettings(fullCandidate.settings) &&
                  model.processingMigrationReceipt == nil && model.processingMigrationStatus == nil &&
                  store.state(for: identity)?.settings == fullCandidate.settings &&
                  fullCandidate.settings.processing == .v3 &&
                  (try store.processingMigration(for: identity)) == nil,
                  "full reset persists neutral current record and clears processingMigrationReceipt in RawEditorViewModel memory and on disk")
        try check(try EditPersistence(directory: storeRoot).processingMigration(for: identity) == nil,
                  "reopened EditPersistence still reports nil receipt after ViewModel reset-all")
        let undone = model.performAdjustmentHistory(undo: true)
        try check(undone.first?.status == .applied &&
                  model.currentPreviewSettings.exposure == 0.5 &&
                  model.processingMigrationReceipt == nil && model.processingMigrationStatus == nil &&
                  (try store.processingMigration(for: identity)) == nil,
                  "undoing full reset restores pre-reset adjustments while keeping processingMigrationReceipt nil")
        do {
            _ = try store.rollbackProcessingMigration(expected: store.readState(for: identity, isX3f: false), isX3f: false)
            throw NSError(domain: "rollback after undoing full reset must stay expired", code: 1)
        } catch AdjustmentCommitError.expired { }
        try unusableRecordImportRecovery(directory: directory.appendingPathComponent("unusable-record-import"))
    }

    private static func unusableRecordImportRecovery(directory: URL) throws {
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        let png = directory.appendingPathComponent("collection-photo.png")
        let format = UIGraphicsImageRendererFormat(); format.scale = 1
        let image = UIGraphicsImageRenderer(size: CGSize(width: 32, height: 24), format: format).image { context in
            UIColor.green.setFill(); context.fill(CGRect(x: 0, y: 0, width: 32, height: 24))
        }
        try image.pngData()!.write(to: png)

        let storeDir = directory.appendingPathComponent("edits")
        let store = try EditPersistence(directory: storeDir)
        let legacyAsset = PhotoIdentity(resourceIdentifier: "collection-legacy-broken")
        let collectionIdentity = try PhotoIdentity.fallback(for: png, resourceIdentifier: legacyAsset.resourceIdentifier)
        let recentStore = try RecentPhotoStore(directory: directory.appendingPathComponent("recents"))
        let healthyRecent = try recentStore.recordOpened(url: png,
                                                         identity: PhotoIdentity(resourceIdentifier: "healthy-recent"),
                                                         displayName: "Healthy.png", isRaw: false)
        let uneditedRecent = try recentStore.recordOpened(url: png,
                                                          identity: PhotoIdentity(resourceIdentifier: "unedited-recent"),
                                                          displayName: "Unedited.png", isRaw: false)
        let brokenRecent = try recentStore.recordOpened(url: png,
                                                        identity: PhotoIdentity(resourceIdentifier: "recent-broken"),
                                                        displayName: "Broken.png", isRaw: false)
        var healthySettings = RawSettings.default; healthySettings.exposure = 0.8
        try store.save(healthyRecent.identity, state: PhotoEditState(settings: healthySettings))

        let editsFile = storeDir.appendingPathComponent("edits.json")
        let healthyKeys = Set(((try JSONSerialization.jsonObject(with: Data(contentsOf: editsFile)) as! [String: Any])["records"] as! [String: Any]).keys)
        try store.save(brokenRecent.identity, state: PhotoEditState(settings: .default))
        var object = try JSONSerialization.jsonObject(with: Data(contentsOf: editsFile)) as! [String: Any]
        var records = object["records"] as! [String: Any]
        guard let brokenRecentRecordKey = Set(records.keys).subtracting(healthyKeys).first else {
            throw NSError(domain: "missing saved key for brokenRecent.identity", code: 1)
        }
        records[legacyAsset.key] = ["settings": ["exposure": 999], "updatedAt": 0]
        records[brokenRecentRecordKey] = ["settings": ["exposure": 999], "updatedAt": 0]
        object["records"] = records
        try JSONSerialization.data(withJSONObject: object).write(to: editsFile)

        let queue = DispatchQueue(label: "unusable-record-import")
        var deliveries: [() -> Void] = []
        let model = RawEditorViewModel(editPersistence: store, importQueue: queue, resultDelivery: { deliveries.append($0) })
        model.batchSelection.append(.init(identity: collectionIdentity, displayName: "CollectionBroken.png",
                                          file: .externallyManaged(png), isRaw: false))
        var callerRestored: RawSettings?
        var alertRestored: RawSettings?
        model.importImage(from: .raster(png), identity: collectionIdentity, onSettingsRestored: { restored in
            callerRestored = restored
            model.sourceDisplayName = "CollectionBroken.png"
            _ = model.batchSelection.selection.beginEditing(collectionIdentity.key)
        })
        queue.sync {}
        deliveries.forEach { $0() }; deliveries.removeAll()
        try check(!model.hasImage && model.statusMessage != nil && model.resetUnusableImportRecord != nil,
                  "broken legacy asset record enters importImage recovery with resetUnusableImportRecord")

        let recover = model.resetUnusableImportRecord
        model.statusMessage = nil
        recover? { restored in alertRestored = restored }
        queue.sync {}
        deliveries.forEach { $0() }; deliveries.removeAll()
        try check(model.hasImage && model.sourceIdentity == collectionIdentity &&
                  model.sourceDisplayName == "CollectionBroken.png" &&
                  model.batchSelection.selection.current == collectionIdentity.key &&
                  callerRestored != nil && alertRestored == callerRestored,
                  "confirming resetUnusableImportRecord preserves caller onSettingsRestored and collection context")

        var recentBrokenThrew = false
        do {
            _ = try EditPersistence(directory: storeDir).readState(for: brokenRecent.identity, isX3f: false)
        } catch is UnusableEditRecordError {
            recentBrokenThrew = true
        }
        try check(recentBrokenThrew, "brokenRecent.identity hits UnusableEditRecordError on readState")

        var reloadedLibrary: IOSPhotoPreviewLibrary?
        Task { @MainActor in
            let library = IOSPhotoPreviewLibrary(recentStore: recentStore,
                                                 cacheDirectory: directory.appendingPathComponent("preview-cache"))
            await library.reload(editDirectory: storeDir)
            reloadedLibrary = library
        }
        let reloadDeadline = Date().addingTimeInterval(10)
        while reloadedLibrary == nil && Date() < reloadDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.02))
        }
        var editedFlags: [String: Bool]?
        var libraryError: String?
        Task { @MainActor in
            editedFlags = reloadedLibrary?.edited
            libraryError = reloadedLibrary?.error
        }
        while editedFlags == nil && Date() < reloadDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.02))
        }
        try check(reloadedLibrary != nil && libraryError == nil &&
                  editedFlags?[healthyRecent.id] == true &&
                  editedFlags?[uneditedRecent.id] == false &&
                  editedFlags?[brokenRecent.id] == nil,
                  "recentStates omits unusable record instead of misclassifying it as unedited")

        let quarantineDir = directory.appendingPathComponent("quarantine-vm-edits")
        try FileManager.default.createDirectory(at: quarantineDir, withIntermediateDirectories: true)
        try Data("{corrupt-vm-root".utf8).write(to: quarantineDir.appendingPathComponent("edits.json"))
        let healedStore = try EditPersistence(directory: quarantineDir)
        let vm = RawEditorViewModel(editPersistence: healedStore)
        try check(vm.editSaveState == .idle && healedStore.consumeQuarantinedError() == nil,
                  "RawEditorViewModel opens healed store without failing and consumes quarantine diagnostic")
        let diagText = String(decoding: (try ErrorDiagnostics.app.reportData()) ?? Data(), as: UTF8.self)
        try check(diagText.contains("\"stage\" : \"quarantineStore\""),
                  "RawEditorViewModel records quarantineStore diagnostic in ErrorDiagnostics")
    }

    private static func processingV4PickerAndRawDetailChecks(directory: URL) throws {
        // Part A: ViewModel + EditPersistence + AdjustmentHistory (always runs)
        let store = try EditPersistence(directory: directory.appendingPathComponent("processing-v4-history"))
        let model = RawEditorViewModel(editPersistence: store)
        let dummyRaw = directory.appendingPathComponent("v4-picker-dummy.dng")
        try Data([0x49, 0x49, 0x2A, 0x00]).write(to: dummyRaw)
        let identity = PhotoIdentity(resourceIdentifier: "processing-v4-history-raw")
        model.sourceFile = .externallyManaged(dummyRaw)
        model.sourceIdentity = identity
        model.sourceKind = .raw
        model.sourceDisplayName = "v4-picker-dummy.dng"
        model.hasImage = true
        model.acceptImportedEditRecord(try store.readState(for: identity, isX3f: false), settings: .default)

        var settings = RawSettings.default
        try check(settings.processing == .v4 && settings.rawDetail,
                  "never-edited RAW defaults to processing v4 with RAW detail on")

        // Turn RAW detail off and commit
        settings.rawDetail = false
        model.queueSettingsSave(settings)
        try check(model.saveCurrentSettings(settings) &&
                  store.state(for: identity)?.settings.processing == .v4 &&
                  store.state(for: identity)?.settings.rawDetail == false &&
                  model.adjustmentSession?.transactions.count == 1,
                  "turning RAW detail off saves v4+off and records a history transaction")

        // Switch v4+off -> v3: didSet resets rawDetail to true in the same mutation
        settings.processing = .v3
        try check(settings.rawDetail, "switching from v4+off to v3 resets rawDetail to on in the same mutation")
        model.queueSettingsSave(settings)
        try check(model.saveCurrentSettings(settings) &&
                  store.state(for: identity)?.settings.processing == .v3 &&
                  store.state(for: identity)?.settings.rawDetail == true &&
                  model.adjustmentSession?.transactions.count == 2,
                  "switching to v3 saves v3+detail-on and records a second history transaction")

        // Undo v4->v3 restores v4 with previous rawDetail == false (Review Focus 2)
        let undoPicker = model.performAdjustmentHistory(undo: true)
        try check(undoPicker.count == 1 && undoPicker[0].status == .applied &&
                  model.adjustmentRestoredSettings?.processing == .v4 &&
                  model.adjustmentRestoredSettings?.rawDetail == false &&
                  store.state(for: identity)?.settings.processing == .v4 &&
                  store.state(for: identity)?.settings.rawDetail == false,
                  "undo after picker v4->v3 restores v4 with previous rawDetail off")

        // Second undo restores default (v4 + detail on) and removes persisted record
        let undoDetail = model.performAdjustmentHistory(undo: true)
        try check(undoDetail.count == 1 && undoDetail[0].status == .applied &&
                  model.adjustmentRestoredSettings?.processing == .v4 &&
                  model.adjustmentRestoredSettings?.rawDetail == true &&
                  store.state(for: identity) == nil,
                  "second undo restores v4 with rawDetail on and removes record")

        // Redo restores v4+off, then v3+on
        let redoDetail = model.performAdjustmentHistory(undo: false)
        try check(redoDetail.count == 1 && redoDetail[0].status == .applied &&
                  model.adjustmentRestoredSettings?.processing == .v4 &&
                  model.adjustmentRestoredSettings?.rawDetail == false,
                  "first redo restores v4 with rawDetail off")
        let redoPicker = model.performAdjustmentHistory(undo: false)
        try check(redoPicker.count == 1 && redoPicker[0].status == .applied &&
                  model.adjustmentRestoredSettings?.processing == .v3 &&
                  model.adjustmentRestoredSettings?.rawDetail == true,
                  "second redo restores v3 with rawDetail on")

        // Saved v3 stays v3 when read back (Review Focus 4)
        let savedV3 = try store.readState(for: identity, isX3f: false)
        try check(savedV3.state?.settings.processing == .v3 && savedV3.state?.settings.rawDetail == true,
                  "saved v3 photo stays v3 when read back")

        // Part B: Real RAW render & export (runs when RAWLAB_TEST_RAW is provided)
        if let rawPath = ProcessInfo.processInfo.environment["RAWLAB_TEST_RAW"], !rawPath.isEmpty {
            let rawURL = URL(fileURLWithPath: rawPath)
            let realStore = try EditPersistence(directory: directory.appendingPathComponent("processing-v4-real-raw"))
            let realModel = RawEditorViewModel(editPersistence: realStore)
            let realID = PhotoIdentity(resourceIdentifier: "v4-real-raw-\(UUID().uuidString)")

            var openedSettings: RawSettings?
            _ = realModel.importImage(from: .raw(rawURL), identity: realID, onSettingsRestored: { restored in
                openedSettings = restored
            })
            let openDeadline = Date().addingTimeInterval(60)
            while openedSettings == nil && Date() < openDeadline {
                RunLoop.main.run(until: Date().addingTimeInterval(0.02))
            }
            guard let initial = openedSettings else {
                throw NSError(domain: "timed out importing real RAW for v4 check", code: 1)
            }
            try check(initial.processing == .v4 && initial.rawDetail && !realModel.previewFailed,
                      "never-edited real RAW opens as processing v4 with RAW detail on")
            let initialKey = realModel.comparisonReferenceKey

            // Turn RAW detail off, save, and render preview
            var current = initial
            current.rawDetail = false
            realModel.queueSettingsSave(current)
            try check(realModel.saveCurrentSettings(current), "real RAW v4+detail-off saves")
            realModel.committedPreviewSettings = current
            realModel.updatePreview(settings: current, includeHistogram: true, quality: .final)
            let detailDeadline = Date().addingTimeInterval(60)
            while (realModel.previewRendering || realModel.acceptedPreviewRequest?.settings != current) && Date() < detailDeadline {
                RunLoop.main.run(until: Date().addingTimeInterval(0.02))
            }
            try check(!realModel.previewFailed &&
                      realModel.acceptedPreviewRequest?.settings == current &&
                      realModel.comparisonReferenceKey != initialKey &&
                      realModel.comparisonReferenceKey?.rawDetail == false,
                      "real RAW v4+detail-off renders preview and updates comparison reference key")

            // Switch v4+off -> v3, save, render preview, and export JPEG (Review Focus 1)
            current.processing = .v3
            try check(current.rawDetail, "real RAW v4+off -> v3 resets rawDetail to on")
            realModel.queueSettingsSave(current)
            try check(realModel.saveCurrentSettings(current), "real RAW v3 saves")
            realModel.committedPreviewSettings = current
            realModel.updatePreview(settings: current, includeHistogram: true, quality: .final)
            let v3Deadline = Date().addingTimeInterval(60)
            while (realModel.previewRendering || realModel.acceptedPreviewRequest?.settings != current) && Date() < v3Deadline {
                RunLoop.main.run(until: Date().addingTimeInterval(0.02))
            }
            try check(!realModel.previewFailed && realModel.acceptedPreviewRequest?.settings == current,
                      "next preview render after v4+off -> v3 succeeds")

            let exportResult = try realModel.processor.processRaw(
                url: rawURL,
                settings: current,
                previewLongEdge: nil,
                lutURL: nil,
                exportLongEdge: 512
            )
            let jpegData = try realModel.processor.makeJPEGData(
                from: exportResult.buffer,
                sourceURL: rawURL,
                orientation: exportResult.orientation,
                quality: 0.92,
                sourceIsRaw: true
            )
            try check(!jpegData.isEmpty, "next JPEG export after v4+off -> v3 succeeds")

            // Undo v4->v3 restores v4+off on real RAW (Review Focus 2)
            let realUndo = realModel.performAdjustmentHistory(undo: true)
            try check(realUndo.count == 1 && realUndo[0].status == .applied &&
                      realModel.adjustmentRestoredSettings?.processing == .v4 &&
                      realModel.adjustmentRestoredSettings?.rawDetail == false,
                      "real RAW undo after picker v4->v3 restores v4 with rawDetail off")

            // Redo back to v3, then reopen in a fresh ViewModel -> stays v3 (Review Focus 4)
            _ = realModel.performAdjustmentHistory(undo: false)
            let reopenedModel = RawEditorViewModel(editPersistence: realStore)
            var reopenedSettings: RawSettings?
            _ = reopenedModel.importImage(from: .raw(rawURL), identity: realID, onSettingsRestored: { restored in
                reopenedSettings = restored
            })
            let reopenDeadline = Date().addingTimeInterval(60)
            while reopenedSettings == nil && Date() < reopenDeadline {
                RunLoop.main.run(until: Date().addingTimeInterval(0.02))
            }
            try check(reopenedSettings?.processing == .v3 && reopenedSettings?.rawDetail == true,
                      "reopening a saved v3 real RAW stays v3")
        }
    }
}
