import RawLabKit
import AppKit

struct AdjustmentHistoryRequest {
    let transactionID: UUID
    let photo: URL?
    let undo: Bool
}

extension EditorModel {
    func requireAdjustmentSession() throws -> AdjustmentTransferSession {
        if editStore == nil { editStore = try MacEditPersistence(directory: editDirectory) }
        if adjustmentSession == nil { adjustmentSession = AdjustmentTransferSession(store: editStore!) }
        return adjustmentSession!
    }

    var canUndoAdjustment: Bool {
        _ = adjustmentHistoryRevision
        return file.map { adjustmentSession?.canUndoPhoto($0) == true } == true && !exporting && !scheduler.interacting && !aiState.isRunning && !isAgentTakeoverLocked && geometryDraft == nil && adjustmentSheet == nil
    }
    var canRedoAdjustment: Bool {
        _ = adjustmentHistoryRevision
        return file.map { adjustmentSession?.canRedoPhoto($0) == true } == true && !exporting && !scheduler.interacting && !aiState.isRunning && !isAgentTakeoverLocked && geometryDraft == nil && adjustmentSheet == nil
    }

    @discardableResult func commitAdjustment(_ candidate: MacPhotoEditState,
                                             clearsProcessingMigration: Bool = false) -> Bool {
        guard let file else { return false }
        do {
            let session = try requireAdjustmentSession()
            if committedEdit?.identity.path != file.resolvingSymlinksInPath().standardizedFileURL.path {
                committedEdit = try editStore!.readState(for: file)
            }
            var persisted = candidate
            if sourceUsesSDRFallback { persisted.settings.hdr = committedEdit?.state?.settings.hdr }
            let outcome = session.commitEdit(expected: committedEdit!, state: persisted,
                                             clearsProcessingMigration: clearsProcessingMigration)
            unsettledAsyncCommitTokens.removeAll()
            guard let saved = outcome.saved else {
                throw outcome.error ?? AdjustmentTransferError.incompatible("save")
            }
            let previous = committedEdit?.state
            committedEdit = saved
            if clearsProcessingMigration {
                pendingAllResetRevision = nil
                processingMigrationReceipt = nil
                pendingMigrationClearToken = nil
            }
            if let state = saved.state { recordSavedLookChange(from: previous, to: state) }
            if let remote = activeRemotePhoto,
               saved.identity.path == remote.cacheURL.resolvingSymlinksInPath().standardizedFileURL.path {
                onLocalEditCommitted?(saved, remote)
            }
            shareCompletedEditPreview()
            adjustmentHistoryRevision &+= 1
            saveError = nil; saveStatusKey = "调整已保存"
            clearSaveStatusLater()
            return true
        } catch {
            saveError = L10n.format("调整未保存：%@", adjustmentErrorMessage(error))
            return false
        }
    }

    @discardableResult func commitAdjustmentAsync(_ candidate: MacPhotoEditState,
                                                  clearsProcessingMigration: Bool = false) -> Bool {
        guard let file else { return false }
        let activePath = file.resolvingSymlinksInPath().standardizedFileURL.path
        do {
            let session = try requireAdjustmentSession()
            _ = editStore?.deliverReadyCompletedCommits()
            if committedEdit?.identity.path != activePath {
                committedEdit = try editStore!.readState(for: file)
            }
            var persisted = candidate
            if sourceUsesSDRFallback { persisted.settings.hdr = committedEdit?.state?.settings.hdr }
            var previous: MacPhotoEditState?
            var savedPendingAllResetRevision: UUID?
            var savedMigrationReceipt: ProcessingMigrationReceipt<PhotoEditState>?
            let clearToken = clearsProcessingMigration ? UUID() : nil
            let commitToken = UUID()
            let outcome = session.commitEditAsync(
                expected: committedEdit!,
                state: persisted,
                clearsProcessingMigration: clearsProcessingMigration,
                onWillEnqueue: {
                    previous = self.committedEdit?.state
                    savedPendingAllResetRevision = self.pendingAllResetRevision
                    savedMigrationReceipt = self.processingMigrationReceipt
                    if let clearToken {
                        self.pendingMigrationClearToken = clearToken
                    }
                    self.unsettledAsyncCommitTokens.append(commitToken)
                },
                completion: { [weak self] finalOutcome, rolledBackRecord in
                    guard let self else { return }
                    switch finalOutcome.status {
                    case .applied:
                        self.unsettledAsyncCommitTokens.removeAll { $0 == commitToken }
                        if let clearToken, self.pendingMigrationClearToken == clearToken {
                            self.pendingMigrationClearToken = nil
                        }
                        if let state = finalOutcome.saved?.state {
                            self.recordSavedLookChange(from: previous, to: state)
                        }
                        if let saved = finalOutcome.saved,
                           let remote = self.activeRemotePhoto,
                           saved.identity.path == remote.cacheURL.resolvingSymlinksInPath().standardizedFileURL.path {
                            self.onLocalEditCommitted?(saved, remote)
                        }
                        self.shareCompletedEditPreview()
                        if !self.hasPendingEditCommits {
                            self.documentState.pendingEditCommitRevision &+= 1
                            self.flushDeferredExternalEditsCheckIfNeeded()
                        }
                    case .unchanged:
                        self.unsettledAsyncCommitTokens.removeAll { $0 == commitToken }
                        if let clearToken, self.pendingMigrationClearToken == clearToken {
                            self.pendingMigrationClearToken = nil
                        }
                        if !self.hasPendingEditCommits {
                            self.documentState.pendingEditCommitRevision &+= 1
                            self.flushDeferredExternalEditsCheckIfNeeded()
                        }
                    case .failed, .blocked, .conflict, .skipped:
                        guard let idx = self.unsettledAsyncCommitTokens.firstIndex(of: commitToken) else { return }
                        self.unsettledAsyncCommitTokens.removeSubrange(idx...)
                        if self.file?.resolvingSymlinksInPath().standardizedFileURL.path == activePath {
                            self.committedEdit = rolledBackRecord
                            if self.editState(settings: self.settings) != rolledBackRecord?.state {
                                self.dirty = true
                            }
                            if let clearToken, self.pendingMigrationClearToken == clearToken {
                                self.pendingMigrationClearToken = nil
                                if self.pendingAllResetRevision == nil {
                                    self.pendingAllResetRevision = savedPendingAllResetRevision
                                }
                                if self.processingMigrationReceipt == nil {
                                    self.processingMigrationReceipt = savedMigrationReceipt
                                }
                            }
                            self.saveError = L10n.format("调整未保存：%@", self.adjustmentErrorMessage(finalOutcome.error))
                            self.saveStatusKey = ""
                            self.adjustmentHistoryRevision &+= 1
                            if !self.hasPendingEditCommits {
                                self.flushDeferredExternalEditsCheckIfNeeded()
                            }
                        }
                    }
                }
            )
            guard let saved = outcome.saved else {
                unsettledAsyncCommitTokens.removeAll { $0 == commitToken }
                if let clearToken, pendingMigrationClearToken == clearToken {
                    pendingMigrationClearToken = nil
                }
                throw outcome.error ?? AdjustmentTransferError.incompatible("save")
            }
            committedEdit = saved
            if clearsProcessingMigration {
                pendingAllResetRevision = nil
                processingMigrationReceipt = nil
            }
            adjustmentHistoryRevision &+= 1
            saveError = nil; saveStatusKey = "调整已保存"
            clearSaveStatusLater()
            return true
        } catch {
            saveError = L10n.format("调整未保存：%@", adjustmentErrorMessage(error))
            return false
        }
    }

    func beginAdjustmentInteraction() {
        guard geometryDraft == nil else { return }
        _ = saveEdits()
        interactionEntry = editState(settings: settings)
        interactionWasDirty = dirty
        saveWork?.cancel()
    }

    func finishAdjustmentInteraction() {
        interactionEntry = nil
        if geometryDraft == nil { _ = saveEditsAsync() }
    }

    func cancelAdjustmentInteraction() {
        guard let entry = interactionEntry else { return }
        saveWork?.cancel()
        scheduler.setInteracting(false)
        let aiChanged = settings.aiDenoiseEnabled != entry.settings.aiDenoiseEnabled ||
            settings.aiDenoiseMode != entry.settings.aiDenoiseMode ||
            settings.hdrCameraAIEnabled != entry.settings.hdrCameraAIEnabled
        var restored = entry
        restored.settings.aiDenoiseEnabled = settings.aiDenoiseEnabled
        restored.settings.aiDenoiseMode = settings.aiDenoiseMode
        restored.settings.hdrCameraAIEnabled = settings.hdrCameraAIEnabled
        restoreAdjustmentState(restored)
        dirty = interactionWasDirty || aiChanged
        interactionEntry = nil
        editRevision = UUID()
        if dirty { _ = saveEdits() }
        schedule(forceExact: true)
    }

    func undoAdjustment() { changeAdjustmentHistory(undo: true) }
    func redoAdjustment() { changeAdjustmentHistory(undo: false) }

    private func changeAdjustmentHistory(undo: Bool) {
        guard geometryDraft == nil, !exporting, !scheduler.interacting, !aiState.isRunning, !isAgentTakeoverLocked, adjustmentSheet == nil, let file,
              ParameterValueField.resolvePendingInputs() else { return }
        guard saveEdits(), let session = adjustmentSession else { return }
        guard let id = session.photoHistoryID(file, undo: undo) else { return }
        let request = AdjustmentHistoryRequest(transactionID: id, photo: file, undo: undo)
        performAdjustmentHistory(request)
        if adjustmentOutcomes.contains(where: { [.failed, .blocked, .conflict].contains($0.status) }) {
            pendingAdjustmentHistory = request
            adjustmentSheetInCollection = false; adjustmentSheet = .history
        }
    }

    func acceptAdjustmentOutcomes(_ outcomes: [AdjustmentTransferOutcome], selectRestoredMaskLayer: Bool = false) {
        adjustmentOutcomes = outcomes
        adjustmentHistoryRevision &+= 1
        let path = file?.resolvingSymlinksInPath().standardizedFileURL.path
        if !dirty, geometryDraft == nil,
           let saved = outcomes.first(where: { $0.targetID == path && $0.saved != nil })?.saved,
           let file, committedEdit?.identity == saved.identity, adjustmentSession?.isCurrentSave(saved) == true {
            if !quickPresetState.isPreparing { cancelQuickPreset() }
            let shown = settings, shownFilmID = selectedFilmID
            do {
                let restored = try saved.state ?? MacPhotoEditState(settings: defaultSettingsForOpenPhoto(file), filmID: "")
                let previous = committedEdit?.state
                committedEdit = saved
                restoreAdjustmentState(restored, selectRestoredMaskLayer: selectRestoredMaskLayer)
                recordSavedLookChange(from: previous, to: restored)
            } catch { saveError = error.localizedDescription; return }
            dirty = false; saveError = nil
            saveWork?.cancel()
            renewEditRevision(from: shown, sameLook: selectedFilmID == shownFilmID)
            schedule(forceExact: true)
        }
    }

    func restoreAdjustmentState(_ snapshot: MacPhotoEditState, selectRestoredMaskLayer: Bool = false) {
        let returningToCameraSDR = sourceSupportsCameraHDR && settings.isHDREditing && !snapshot.settings.isHDREditing
        let camera = settings.asShotWhiteBalance, support = settings.supportsRawNoiseReduction
        let previousLayerIDs = Set(settings.localMaskSettings.layers.map(\.id))
        updatingMetadata = true
        settings = snapshot.settings
        if sourceUsesSDRFallback { settings.hdr?.mode = .sdr }
        if !returningToCameraSDR {
            settings.resolveWhiteBalance(camera)
            settings.resolveRawNoiseReductionSupport(support)
        }
        selectedFilmID = snapshot.settings.masterRecipeID != nil ? "" :
            films.first(where: { $0.id == snapshot.filmID || "builtin:\($0.url.lastPathComponent)" == snapshot.filmID })?.id ?? (snapshot.filmID ?? "")
        updatingMetadata = false
        if selectRestoredMaskLayer,
           let restoredLayer = settings.localMaskSettings.layers.last(where: { !previousLayerIDs.contains($0.id) }) {
            selectedMaskLayerID = restoredLayer.id
            selectedMaskComponentID = restoredLayer.components.first?.id
        }
        normalizeAdjustmentNavigation()
        reconcileLocalEditSelections()
        if maskOverlayEnabled { refreshMaskOverlayIfNeeded() }
    }

    func adjustmentErrorMessage(_ error: Error?) -> String {
        if let error = error as? AdjustmentCommitError {
            switch error {
            case .photoChanged: return L10n.text("原始文件已被替换，请重新选择照片。")
            case .expired: return L10n.text("此操作已过期，请重新操作。")
            case .historyOrder: return L10n.text("请按历史顺序撤销或重做。")
            }
        }
        switch error as? AdjustmentTransferError {
        case .emptyScope: return L10n.text("没有可复制的调整，请选择其他范围。")
        case .draftRequiresPreflight: return L10n.text("请先应用或放弃未完成的输入和几何草稿。")
        case .missingLook: return L10n.text("目标所需的外观不可用，请先导入外观。")
        case .unrepresentable: return L10n.text("目标无法保留未选参数，请调整复制范围。")
        case .incompatible(let field):
            if field == "ai.copy_scope" { return L10n.text("AI 降噪暂不支持复制。请选择自定义范围，只复制其他调整。") }
            if field == "ai.target_denoise" { return L10n.text("目标已启用 AI 降噪。请先关闭 AI，或取消选择普通降噪字段。") }
            if field == "HDR mode does not support SDR local masks or spot heal" {
                return L10n.text("HDR 模式不支持局部蒙版或污点修复，请取消选择后再试。")
            }
            return L10n.text("所选调整与目标不兼容，请调整范围或跳过目标。")
        case .unsupportedVersion, .invalidPayload: return L10n.text("调整内容无法读取，请重新复制。")
        case nil: return error?.localizedDescription ?? L10n.text("操作未完成，请重试。")
        }
    }
}
