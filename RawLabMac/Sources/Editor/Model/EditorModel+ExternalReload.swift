import RawLabKit
import AppKit

struct PendingExternalReload: Equatable {
    let record: MacPhotoEditRecord
    let fingerprint: FileStatFingerprint?
}

extension EditorModel {
    var hasUnsavedManualDraft: Bool {
        dirty || hasPendingEditCommits || geometryDraft != nil || scheduler.interacting || interactionEntry != nil ||
            ParameterValueField.hasPendingInputs || (saveWork != nil && saveWork?.isCancelled == false)
    }

    var hasActiveExternalReloadBanner: Bool {
        pendingExternalReload != nil
    }

    func startExternalStoreWatcher() {
        externalStoreWatcher?.stop()
        let editsURL = editDirectory.appendingPathComponent("edits.json")
        let editsNotifyURL = editDirectory.appendingPathComponent(".edits.notify")
        let presetsURL = presetDirectory.appendingPathComponent("presets.json")
        let presetsNotifyURL = presetDirectory.appendingPathComponent(".presets.notify")
        let expectedEditsPath = ExternalStoreFileWatcher.canonicalTargetPath(for: editsURL)
        let expectedEditsNotifyPath = ExternalStoreFileWatcher.canonicalTargetPath(for: editsNotifyURL)
        let expectedPresetsPath = ExternalStoreFileWatcher.canonicalTargetPath(for: presetsURL)
        let expectedPresetsNotifyPath = ExternalStoreFileWatcher.canonicalTargetPath(for: presetsNotifyURL)

        externalStoreWatcher = ExternalStoreFileWatcher(urls: [editsURL, editsNotifyURL, presetsURL, presetsNotifyURL]) { [weak self] changedURL in
            let work = { [weak self] in
                guard let self else { return }
                let changedPath = ExternalStoreFileWatcher.canonicalTargetPath(for: changedURL)
                if changedPath == expectedPresetsPath || changedPath == expectedPresetsNotifyPath {
                    self.handleExternalPresetsFileChange(resolvedPath: changedPath)
                } else if changedPath == expectedEditsPath || changedPath == expectedEditsNotifyPath {
                    self.handleExternalEditsFileChange(resolvedPath: changedPath)
                }
            }
            if Thread.isMainThread {
                work()
            } else {
                DispatchQueue.main.async(execute: work)
            }
        }
    }

    func handleExternalPresetsFileChange(resolvedPath: String? = nil) {
        let presetsURL = presetDirectory.appendingPathComponent("presets.json")
        let path = resolvedPath ?? ExternalStoreFileWatcher.canonicalTargetPath(for: presetsURL)
        if presetStore.isSelfWrite(changedPath: path) {
            return
        }
        presetLibraryRevision &+= 1
    }

    func flushDeferredExternalEditsCheckIfNeeded() {
        guard !hasPendingEditCommits else { return }
        if deferredExternalReloadAccept {
            deferredExternalReloadAccept = false
            deferredExternalEditsCheck = false
            reloadFromExternalUpdate()
            return
        }
        guard deferredExternalEditsCheck else { return }
        deferredExternalEditsCheck = false
        handleExternalEditsFileChange()
    }

    func handleExternalEditsFileChange(resolvedPath: String? = nil) {
        guard let file else { return }
        var isDirectory: ObjCBool = false
        if FileManager.default.fileExists(atPath: editDirectory.path, isDirectory: &isDirectory), !isDirectory.boolValue {
            return
        }
        let editsURL = editDirectory.appendingPathComponent("edits.json")
        let resolvedEditsPath = ExternalStoreFileWatcher.canonicalTargetPath(for: editsURL)
        let changedPath = resolvedPath ?? resolvedEditsPath
        let currentFingerprint = FileStatFingerprint(resolvedPath: changedPath)
        if let editStore, editStore.isSelfWrite(changedPath: changedPath) {
            return
        }
        if hasPendingEditCommits {
            deferredExternalEditsCheck = true
            return
        }
        guard let store = try? (editStore ?? MacEditPersistence(directory: editDirectory)) else { return }
        if editStore == nil { editStore = store }
        if let acceptedOriginalSource, acceptedOriginalSource != referenceSource(file) {
            clearReferenceView(evictCache: true)
        }
        reloadEditSnapshots()
        guard let diskRecord = try? store.readState(for: file) else { return }
        evaluateExternalEditsRecord(diskRecord, fingerprint: currentFingerprint)
    }

    func evaluateExternalEditsRecord(_ diskRecord: MacPhotoEditRecord, fingerprint: FileStatFingerprint? = nil) {
        guard let file else { return }
        let activePath = file.resolvingSymlinksInPath().standardizedFileURL.path
        guard diskRecord.identity.path == activePath else { return }
        guard let currentIdentity = try? OriginalFileIdentity(file), currentIdentity == diskRecord.identity else { return }

        let targetState = try? diskRecord.state ?? MacPhotoEditState(
            settings: defaultSettingsForOpenPhoto(file),
            filmID: ""
        )

        if !hasUnsavedManualDraft {
            if let targetState, editState(settings: settings) == targetState {
                if committedEdit?.state == diskRecord.state {
                    pendingExternalReload = nil
                    deferredExternalReloadAccept = false
                    return
                }
            }
            pendingExternalReload = nil
            deferredExternalReloadAccept = false
            applyExternalReloadRecord(diskRecord)
            return
        }

        if diskRecord.state == committedEdit?.state {
            return
        }
        if let fingerprint, dismissedExternalReloadFingerprints.contains(fingerprint),
           pendingExternalReload == nil {
            return
        }
        pendingExternalReload = PendingExternalReload(record: diskRecord, fingerprint: fingerprint)
    }

    func keepCurrentManualDraftOnExternalUpdate() {
        deferredExternalReloadAccept = false
        if let fp = pendingExternalReload?.fingerprint {
            dismissedExternalReloadFingerprints.insert(fp)
        }
        pendingExternalReload = nil
    }

    func reloadFromExternalUpdate() {
        guard let pending = pendingExternalReload else { return }
        ParameterValueField.cancelPendingInputs()
        if geometryDraft != nil {
            cancelGeometryDraft()
        }
        saveWork?.cancel()
        saveWork = nil
        interactionEntry = nil
        interactionWasDirty = false
        scheduler.setInteracting(false)
        if hasPendingEditCommits {
            deferredExternalReloadAccept = true
            deferredExternalEditsCheck = true
            return
        }
        deferredExternalReloadAccept = false
        deferredExternalEditsCheck = false
        pendingExternalReload = nil
        dismissedExternalReloadFingerprints.removeAll()
        dirty = false
        applyExternalReloadRecord(pending.record)
    }

    /// 供松鸦同步引擎在远端更新或冲突/快照恢复时把已落盘的新编辑直接应用到当前打开的画布。
    /// 清空这张照片的撤销和重做栈，以松鸦新版本作为起点，避免按 Cmd+Z 把对方修改静默抹掉。
    func applyRemoteSyncedRecord(_ diskRecord: MacPhotoEditRecord) {
        pendingExternalReload = nil
        deferredExternalReloadAccept = false
        guard let file, let session = try? requireAdjustmentSession() else { return }
        _ = session.flushPendingCommits()
        session.adoptProcessingMigration(diskRecord)

        guard let targetState = try? diskRecord.state ?? MacPhotoEditState(
            settings: defaultSettingsForOpenPhoto(file),
            filmID: ""
        ) else { return }

        let previous = committedEdit?.state
        committedEdit = diskRecord
        restoreAdjustmentState(targetState)
        recordSavedLookChange(from: previous, to: targetState)
        dirty = false
        saveError = nil
        saveWork?.cancel()
        saveWork = nil
        pendingAllResetRevision = nil
        adjustmentHistoryRevision &+= 1
        editRevision = UUID()
        reloadEditSnapshots()
        schedule(forceExact: true)
        invalidateEditedThumbnail(for: file)
    }

    private func applyExternalReloadRecord(_ diskRecord: MacPhotoEditRecord) {
        guard let file, let session = try? requireAdjustmentSession() else { return }
        let expected = committedEdit ?? MacPhotoEditRecord(identity: diskRecord.identity, state: nil)
        let outcome = session.adoptExternalReload(expected: expected, reloaded: diskRecord)
        guard outcome.status == .applied || outcome.status == .unchanged else { return }

        guard let targetState = try? diskRecord.state ?? MacPhotoEditState(
            settings: defaultSettingsForOpenPhoto(file),
            filmID: ""
        ) else { return }

        let previous = committedEdit?.state
        committedEdit = outcome.saved ?? diskRecord
        restoreAdjustmentState(targetState)
        recordSavedLookChange(from: previous, to: targetState)
        dirty = false
        saveError = nil
        saveWork?.cancel()
        pendingAllResetRevision = nil
        adjustmentHistoryRevision &+= 1
        editRevision = UUID()
        reloadEditSnapshots()
        schedule(forceExact: true)
        invalidateEditedThumbnail(for: file)
    }
}
