import RawLabKit
import AppKit

enum QuickPresetState {
    case idle, preparing(AdjustmentPreset), saved(AdjustmentPreset, UUID), unchanged(AdjustmentPreset), undone(AdjustmentPreset)
    case failed(AdjustmentPreset, String), undoFailed(AdjustmentPreset, UUID, String)
    var isPreparing: Bool { if case .preparing = self { return true }; return false }
}

extension EditorModel {
    var canUsePresetPhoto: Bool {
        file != nil && canApplyPresetToPhotos
    }

    var canCapturePresetPhoto: Bool {
        canUsePresetPhoto && !missingFilm && !missingMasterRecipe
    }

    var canApplyPresetToPhotos: Bool {
        !exporting && !lookLibraryBusy && !aiState.isRunning && !geometryDraftDeparturePending
    }

    @discardableResult func preparePresetAction(onStay: @escaping () -> Void = {}, _ action: @escaping () -> Void) -> Bool {
        guard canApplyPresetToPhotos, ParameterValueField.resolvePendingInputs() else { return false }
        if scheduler.interacting { setInteracting(false) }
        if file != nil { guard saveEdits() else { return false } }
        if geometryDraft != nil { requestLeavingGeometryDraft(action, onStay: onStay) }
        else { action() }
        return true
    }

    func showQuickPresets() {
        guard file != nil, !exporting, !importing, !lookLibraryBusy else { return }
        cancelHSLTarget()
        cancelCurveTarget()
        cancelWBProbe(); wbEyedropperEnabled = false
        cancelPointColorEyedropper()
        setCaptureSharpeningMaskPreview(false)
        if hasActiveInteractiveCurveOrGrading { cancelAdjustmentInteraction() }
        inspectorExpansion.suspendForModal(navigation: adjustmentNavigation)
        adjustmentNavigation.selectTool(.film)
        quickPresetsVisible = true
    }

    func closeQuickPresets(restoreExpansion: Bool = true) {
        let wasVisible = quickPresetsVisible
        quickPresetsVisible = false
        cancelQuickPreset()
        if wasVisible && geometryDraft != nil {
            adjustmentNavigation.selectTool(geometryDraftTab == .lens ? .lens : .geometry)
        } else if wasVisible && restoreExpansion && localEditMode == .none && !localGroupExpanded {
            var nav = adjustmentNavigation
            var expansion = inspectorExpansion
            if expansion.restoreFromModal(navigation: &nav, isHDREditing: settings.isHDREditing) {
                inspectorExpansion = expansion
                adjustmentNavigation = nav
            }
        }
    }

    func cancelQuickPreset() {
        quickPresetGeneration = UUID()
        quickPresetState = .idle
    }

    private var canApplyQuickPresetContext: Bool {
        quickPresetsVisible || (settings.isHDREditing && isAdjustmentGroupExpanded(.looks) && geometryDraft == nil)
    }

    func applyPresetToCurrentPhoto(_ preset: AdjustmentPreset) {
        guard canApplyQuickPresetContext, canUsePresetPhoto, !importing, !quickPresetState.isPreparing, let file else { return }
        let source = sourceRevision, generation = UUID()
        quickPresetGeneration = generation
        let accepted = preparePresetAction(onStay: { [weak self] in
            if self?.quickPresetGeneration == generation { self?.cancelQuickPreset() }
        }) { [weak self] in
            guard let self, self.canApplyQuickPresetContext, self.quickPresetGeneration == generation,
                  self.sourceRevision == source, self.file == file else { return }
            do {
                let session = try self.requireAdjustmentSession()
                guard let expected = self.committedEdit, try OriginalFileIdentity(file) == expected.identity else {
                    throw AdjustmentCommitError.photoChanged
                }
                let revision = self.editRevision
                let targets = self.adjustmentTransferTargets([file], payload: preset.payload)
                let prepare = self.prepareQuickPresetOperation
                self.quickPresetState = .preparing(preset)
                self.quickPresetQueue.async { [weak self] in
                    let result = Result { try prepare(session, preset.payload, targets) }
                    DispatchQueue.main.async {
                        guard let self, self.quickPresetGeneration == generation else { return }
                        guard self.canApplyQuickPresetContext, self.sourceRevision == source, self.file == file, self.editRevision == revision,
                              self.adjustmentSession === session, !self.importing, !self.exporting, !self.dirty,
                              self.geometryDraft == nil, !self.scheduler.interacting, !self.aiState.isRunning else {
                            self.cancelQuickPreset(); return
                        }
                        do {
                            let operation = try result.get()
                            if let error = operation.targets.first?.error { throw error }
                            guard operation.targets.count == 1 else { throw AdjustmentCommitError.expired }
                            self.applyAdjustmentPaste(operation)
                            guard let outcome = self.adjustmentOutcomes.first, let saved = outcome.saved,
                                  self.committedEdit == saved else {
                                throw self.adjustmentOutcomes.first?.error ?? AdjustmentCommitError.expired
                            }
                            switch outcome.status {
                            case .applied: self.quickPresetState = .saved(preset, operation.id)
                            case .unchanged: self.quickPresetState = .unchanged(preset)
                            default: throw outcome.error ?? AdjustmentCommitError.expired
                            }
                        } catch { self.quickPresetState = .failed(preset, self.quickPresetErrorMessage(error)) }
                    }
                }
            } catch { self.quickPresetState = .failed(preset, self.quickPresetErrorMessage(error)) }
        }
        if !accepted { quickPresetState = .failed(preset, saveError ?? adjustmentErrorMessage(AdjustmentTransferError.draftRequiresPreflight)) }
    }

    private func quickPresetErrorMessage(_ error: Error) -> String {
        switch error as? AdjustmentTransferError {
        case .incompatible(let field) where field == "hdr.relative_white_balance":
            return L10n.text("此预设包含 HDR 相对白平衡，当前编辑模式不支持。")
        case .incompatible(let field) where field.hasPrefix("select white balance mode"):
            return L10n.text("请将白平衡模式、色温和色调一起保存，再应用此预设。")
        case .incompatible(let field) where field == "target camera white balance unavailable":
            return L10n.text("此照片没有可用的相机白平衡校准。")
        case .incompatible(let field) where !field.hasPrefix("ai."):
            return L10n.text("此预设与当前照片不兼容，请选择其他预设。")
        case .unrepresentable:
            return L10n.text("此预设无法保留照片的其他调整，请选择其他预设。")
        default: return adjustmentErrorMessage(error)
        }
    }

    func undoQuickPreset() {
        let preset: AdjustmentPreset, transaction: UUID
        switch quickPresetState {
        case .saved(let value, let id), .undoFailed(let value, let id, _): preset = value; transaction = id
        default: return
        }
        guard canApplyQuickPresetContext, canUsePresetPhoto, geometryDraft == nil,
              ParameterValueField.resolvePendingInputs(), saveEdits() else { return }
        changeAdjustmentTransaction(transaction, undo: true)
        if let outcome = adjustmentOutcomes.first, outcome.status == .applied, outcome.saved == committedEdit {
            quickPresetState = .undone(preset)
        } else {
            quickPresetState = .undoFailed(preset, transaction, adjustmentErrorMessage(adjustmentOutcomes.first?.error))
        }
    }

    func capturePresetAdjustments(scope: AdjustmentTransferScope) throws -> AdjustmentTransferPayload {
        guard !missingFilm && !missingMasterRecipe else {
            throw AdjustmentTransferError.missingLook(missingLookTransferIdentifier)
        }
        guard canUsePresetPhoto, let file, geometryDraft == nil else { throw AdjustmentTransferError.draftRequiresPreflight }
        if scheduler.interacting { setInteracting(false) }
        guard saveEdits() else { throw AdjustmentTransferError.draftRequiresPreflight }
        guard let committedEdit, try OriginalFileIdentity(file) == committedEdit.identity else {
            throw AdjustmentCommitError.photoChanged
        }
        return try MacAdjustmentTransfer.capture(scope: scope, snapshot: editState(settings: settings),
            context: adjustmentTransferContext(for: file))
    }

    func previewAdjustmentPayload(scope: AdjustmentTransferScope) throws -> AdjustmentTransferPayload {
        guard !missingFilm && !missingMasterRecipe else {
            throw AdjustmentTransferError.missingLook(missingLookTransferIdentifier)
        }
        guard canUsePresetPhoto, let file, let committedEdit,
              committedEdit.identity.path == file.resolvingSymlinksInPath().standardizedFileURL.path,
              !dirty, !hasPendingEditCommits, geometryDraft == nil, !scheduler.interacting,
              !ParameterValueField.hasPendingInputs, saveError == nil else {
            throw AdjustmentTransferError.draftRequiresPreflight
        }
        let committedState: MacPhotoEditState?
        if let stored = committedEdit.state {
            committedState = stored
        } else {
            committedState = try MacPhotoEditState(
                settings: RenderEngine.defaultSettings(for: file, sourceIsHDR: sourceIsHDR, defaults: captureSharpeningDefaultsStore),
                filmID: ""
            )
        }
        return try MacAdjustmentTransfer.previewCapture(scope: scope, snapshot: editState(settings: settings),
            committed: committedState, context: adjustmentTransferContext(for: file))
    }

    func adjustmentSummaryLookName(kind: String, id: String) -> String? {
        if kind == "recipe" {
            guard let recipe = MasterRecipe.recipe(for: id), recipe.isLookAvailable() else { return nil }
            return recipe.title
        }
        if kind == "recipe_lut" {
            guard let recipe = MasterRecipe.recipe(for: id), let url = recipe.legacyLutURL(),
                  FileManager.default.isReadableFile(atPath: url.path) else { return nil }
            return recipe.title
        }
        return films.first { (kind == "builtin" ? $0.url.lastPathComponent == id : $0.managedID == id) &&
            FileManager.default.isReadableFile(atPath: $0.url.path) }?.name
    }

    func presetErrorMessage(_ error: Error) -> String {
        switch error as? AdjustmentPresetError {
        case .emptyName: return L10n.text("请输入预设名称。")
        case .duplicateName: return L10n.text("同名预设已存在，请使用其他名称。")
        case .changed: return L10n.text("预设已变化，请重新载入列表后重试。")
        case .corruptLibrary: return L10n.text("预设库无法读取，原文件保持不变。请从备份恢复后重试。")
        case .unsupportedVersion: return L10n.text("此预设库来自更新版本，请更新应用后重试。")
        case .identityCollision: return L10n.text("无法创建新的预设标识，请重试。")
        case nil:
            if error is AdjustmentTransferError || error is AdjustmentCommitError { return adjustmentErrorMessage(error) }
            return L10n.format("预设操作未完成：%@", error.localizedDescription)
        }
    }
}
