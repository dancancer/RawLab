import Foundation
import Observation
import RawLabKit
import SwiftUI

extension EditorCoordinator {

    func syncGeometryDraft() {
        guard var draft = workspaceDraft, draft.tool == .geometry || draft.tool == .lens else { return }
        var value = draft.value
        if let geometryDraft { value.setGeometrySettings(geometryDraft) }
        if let lensDraft { value.lensCorrection = lensDraft.lensCorrection }
        draft.update(value, geometry: geometryDraftState, interactive: isAdjustingSlider)
        workspaceDraft = draft
    }

    func undoEditorDraft() {
        if objectSelect.state.canStepBack {
            stepBackObjectSelect()
            return
        }
        let previousLayerIDs = Set(workingSettings.localMaskSettings.layers.map(\.id))
        workspaceDraft?.undo()
        selectRestoredMaskLayerIfNeeded(previousLayerIDs: previousLayerIDs)
        restoreDraftControls()
    }

    func redoEditorDraft() {
        let previousLayerIDs = Set(workingSettings.localMaskSettings.layers.map(\.id))
        workspaceDraft?.redo()
        selectRestoredMaskLayerIfNeeded(previousLayerIDs: previousLayerIDs)
        restoreDraftControls()
    }

    /// C13：仅在撤销或重做带回某个蒙版图层时主动选中该图层，外部/代理编辑不改当前选中图层。
    func selectRestoredMaskLayerIfNeeded(previousLayerIDs: Set<String>, in candidate: RawSettings? = nil) {
        let layers = (candidate ?? workingSettings).localMaskSettings.layers
        if let restored = layers.last(where: { !previousLayerIDs.contains($0.id) }) {
            selectedMaskLayerID = restored.id
            selectedMaskComponentID = restored.components.first?.id
        }
    }

    /// 放弃一次没做完的画布操作。双指缩放常先落下一指画出半笔，撤掉后撤销和重做记录要和落指前完全一样。
    func discardCanvasInteraction(restoring before: EditorToolDraft?) {
        workspaceDraft = before
        isAdjustingSlider = false
    }

    func restoreDraftControls() {
        guard let draft = workspaceDraft else { return }
        if geometrySelected { geometryDraft = draft.value.geometrySettings }
        if lensSelected { lensDraft = draft.value }
        geometryAspectPreset = CropAspectPreset(rawValue: draft.step.geometry.preset) ?? .free
        geometryLockedRatio = draft.step.geometry.lockedRatio
        geometryAspectSwapped = draft.step.geometry.swapped
        geometryGrid = draft.step.geometry.grid
        syncLocalWorkspaceSelectionFromSettings()
    }

    func preserveEditorDraft() {
        guard var draft = workspaceDraft, let identity = backend?.sourceIdentity else { return }
        syncGeometryDraft()
        draft = workspaceDraft ?? draft
        draft.finishInteraction()
        do {
            try draftStoreProvider().save(identity: identity, draft: draft)
        } catch {
            backend?.statusMessage = L10n.text("无法保存编辑草稿。")
        }
    }

    func restoreEditorDraft() {
        guard workspaceDraft == nil, let identity = backend?.sourceIdentity, !editorBusy else { return }
        do {
            guard let draft = try draftStoreProvider().load(identity: identity, committed: settings) else { return }
            if draft.workspaceTool.isLocalWorkspace && settings.isHDREditing {
                clearRecoverableDraft()
                return
            }
            activateWorkspaceTool(draft.workspaceTool)
            workspaceDraft = draft
            exitMaskLayerIsolation(reschedule: false)
            restoreDraftControls()
            syncLocalWorkspaceSelectionFromSettings()
            previewEditorDraft()
        } catch {
            backend?.statusMessage = L10n.text("无法恢复编辑草稿，已保留已应用的调整。")
        }
    }

    func syncLocalWorkspaceSelectionFromSettings() {
        reconcileIsolatedMaskLayer(reschedule: true)
        if localMasksSelected {
            let layers = workingSettings.localMaskSettings.layers
            if let layerID = selectedMaskLayerID, let layer = layers.first(where: { $0.id == layerID }) {
                if let compID = selectedMaskComponentID, !layer.components.contains(where: { $0.id == compID }) {
                    selectedMaskComponentID = layer.components.first?.id
                }
            } else {
                selectedMaskLayerID = layers.first?.id
                selectedMaskComponentID = layers.first?.components.first?.id
            }
        } else if spotHealSelected {
            let items = workingSettings.spotHealSettings.items
            if let itemID = selectedSpotHealID, !items.contains(where: { $0.id == itemID }) {
                selectedSpotHealID = items.first?.id
            } else if selectedSpotHealID == nil {
                selectedSpotHealID = items.first?.id
            }
        }
    }

    func clearRecoverableDraft() {
        guard let identity = backend?.sourceIdentity else { return }
        try? draftStoreProvider().clear(identity: identity)
    }

    func selectEditorTool(_ selection: EditorToolSelection) {
        selectWorkspaceTool(.standard(selection))
    }

    func selectWorkspaceTool(_ selection: IOSEditorWorkspaceTool) {
        guard !editorBusy else { return }
        if selection.isLocalWorkspace && settings.isHDREditing {
            backend?.statusMessage = L10n.text("HDR 模式暂不支持此工具。")
            return
        }
        closeQuickPresets()
        if selection == currentWorkspaceTool && toolWorkspaceOpen {
            return
        }
        if isEditorDraftChanged {
            pendingWorkspaceTool = selection
            pendingToolSelection = selection.standardTool
            draftExitPresented = true
            return
        }
        activateWorkspaceTool(selection)
    }

    func activateEditorTool(_ selection: EditorToolSelection, resettingFine: Bool = true, leavingWorkspace: Bool = false) {
        activateWorkspaceTool(.standard(selection), resettingFine: resettingFine, leavingWorkspace: leavingWorkspace)
    }

    func activateWorkspaceTool(_ selection: IOSEditorWorkspaceTool, resettingFine: Bool = true, leavingWorkspace: Bool = false) {
        if selection.isLocalWorkspace && settings.isHDREditing {
            return
        }
        cancelAutoAdjust()
        backend?.closeQuickPresets()
        cancelHSLTarget()
        cancelCurveTarget()
        cancelSliderInteraction()
        if resettingFine && selection != currentWorkspaceTool { adjustmentFine = false }
        let leavingDraft = isEditorDraftActive || leavingWorkspace
        if leavingDraft {
            clearRecoverableDraft()
            backend?.discardDraftSaveFailure(settings: settings)
        }
        pendingToolSelection = nil
        pendingWorkspaceTool = nil
        draftExitPresented = false
        cancelRulerFocus()
        geometryDraft = nil
        lensDraft = nil
        geometrySelected = selection == .standard(.geometry)
        lensSelected = selection == .standard(.lens)
        localMasksSelected = selection == .localMasks
        spotHealSelected = selection == .spotHeal
        maskRangeEyedropperActive = false
        maskRangeSampleNotice = nil
        if !localMasksSelected {
            maskOverlayVisible = false
        }
        if selection != .standard(.captureSharpening) {
            backend?.clearCaptureSharpeningMaskPreviewCache()
        }
        pointColorEyedropperEnabled = false

        switch selection {
        case .localMasks:
            choosingMasterRecipe = false
            localGroupSelected = true
            maskOverlayVisible = true
            selectedAdjustment = nil
            selectedHDRRenditionTool = nil
            selectedColorScienceTool = nil
        case .spotHeal:
            choosingMasterRecipe = false
            localGroupSelected = true
            selectedAdjustment = nil
            selectedHDRRenditionTool = nil
            selectedColorScienceTool = nil
        case .standard(let standard):
            choosingMasterRecipe = standard == .recipe
            localGroupSelected = false
            selectedGroup = EditorAdjustmentRules.groupFor(standard)
            if case .adjustment(let adjustment) = standard {
                selectedAdjustment = adjustment
                selectedHDRRenditionTool = nil
                selectedColorScienceTool = nil
            } else if standard.hdrRenditionKeyPath != nil {
                selectedAdjustment = nil
                selectedHDRRenditionTool = standard
                selectedColorScienceTool = nil
            } else if standard == .pointColor || standard == .selectiveColor || standard == .bwMixer ||
                        standard == .cameraCalibration || standard == .halation || standard == .bloom ||
                        standard == .captureSharpening {
                selectedAdjustment = nil
                selectedHDRRenditionTool = nil
                selectedColorScienceTool = standard
            } else {
                selectedAdjustment = nil
                selectedHDRRenditionTool = nil
                selectedColorScienceTool = nil
            }
            if geometrySelected {
                geometryAspectPreset = .free
                geometryLockedRatio = nil
                geometryAspectSwapped = false
                geometryDraft = settings.geometrySettings
            }
            if lensSelected { lensDraft = settings }
        }
        workspaceDraftID = UUID()
        workspaceDraft = EditorToolDraft(workspaceTool: selection, original: settings)
        toolWorkspaceOpen = true
        syncLocalWorkspaceSelectionFromSettings()
        backend?.hasAdjustmentDraft = editorDraftSnapshot.isActive
        if leavingDraft && !geometrySelected && !lensSelected {
            backend?.committedPreviewSettings = settings
            backend?.updateCoordinatorPreview(settings: settings, includeHistogram: true, quality: .final)
        } else if geometrySelected || lensSelected {
            previewEditorDraft()
        }
    }

    func applyEditorDraft() {
        guard commitEditorDraft() else { return }
        finishEditorTool()
    }

    func finishEditorTool() {
        cancelHSLTarget()
        cancelCurveTarget()
        clearRecoverableDraft()
        workspaceDraftID = UUID()
        workspaceDraft = nil
        toolWorkspaceOpen = false
        pendingToolSelection = nil
        pendingWorkspaceTool = nil
        let keepLocalGroup = localGroupSelected || localMasksSelected || spotHealSelected
        geometrySelected = false
        lensSelected = false
        localGroupSelected = keepLocalGroup
        localMasksSelected = false
        spotHealSelected = false
        maskOverlayVisible = false
        maskRangeEyedropperActive = false
        maskRangeSampleNotice = nil
        maskActiveBrushPoint = nil
        maskActiveSpotPoint = nil
        toolState.maskCanvasSession = nil
        choosingMasterRecipe = false
        pointColorEyedropperEnabled = false
        backend?.clearCaptureSharpeningMaskPreviewCache()
        geometryDraft = nil
        lensDraft = nil
        backend?.hasAdjustmentDraft = false
        backend?.committedPreviewSettings = settings
        backend?.updateCoordinatorPreview(settings: settings, includeHistogram: true, quality: .final)
    }

    func commitEditorDraft() -> Bool {
        guard let backend,
              !editorBusy,
              !backend.previewRendering,
              !backend.previewResizePending,
              !backend.previewFailed,
              !isAdjustingSlider else { return false }
        if !isEditorDraftChanged {
            discardEditorDraft()
            return true
        }
        let snapshot = editorDraftSnapshot
        guard let prepared = backend.prepareDraft(settings: settings, revision: settingsRevision, draft: snapshot),
              backend.saveDraft(prepared, settings: settings, revision: settingsRevision, draft: snapshot) else {
            return false
        }
        backend.committedPreviewSettings = prepared.candidate.settings
        settings = prepared.candidate.settings
        clearRecoverableDraft()
        workspaceDraftID = UUID()
        workspaceDraft = nil
        geometryDraft = nil
        lensDraft = nil
        cancelRulerFocus()
        return true
    }

    func cancelEditorDraft() {
        discardEditorDraft()
        finishEditorTool()
    }

    func closeEditorDraftCleanly() -> Bool {
        cancelSliderInteraction()
        cancelHSLTarget()
        cancelCurveTarget()
        if isEditorDraftChanged && !commitEditorDraft() { return false }
        if isEditorDraftActive || toolWorkspaceOpen { finishEditorTool() }
        backend?.hasAdjustmentDraft = false
        return true
    }

    func discardEditorDraft() {
        cancelHSLTarget()
        cancelCurveTarget()
        clearRecoverableDraft()
        workspaceDraftID = UUID()
        workspaceDraft = nil
        geometryDraft = nil
        lensDraft = nil
        maskActiveBrushPoint = nil
        maskActiveSpotPoint = nil
        toolState.maskCanvasSession = nil
        backend?.discardDraftSaveFailure(settings: settings)
        backend?.clearCaptureSharpeningMaskPreviewCache()
        cancelRulerFocus()
    }

    func finishDraftNavigation(apply: Bool, continueImport: (() -> Void)? = nil, continueCollection: (() -> Void)? = nil) {
        let leavingWorkspace = isEditorDraftActive
        if apply {
            guard commitEditorDraft() else { return }
        } else {
            discardEditorDraft()
        }
        toolWorkspaceOpen = false
        if pendingCollectionNavigation != nil {
            finishEditorTool()
            if let continueCollection {
                continueCollection()
            } else {
                continueCollectionNavigationWithoutFetch()
            }
            return
        }
        if pendingAdjustmentAction != nil {
            finishEditorTool()
            continueAdjustmentAction()
            return
        }
        if !pendingSystemPhotoURLs.isEmpty {
            finishEditorTool()
            return
        }
        if pendingFileImport || pendingPhotoImport {
            finishEditorTool()
            if let continueImport {
                continueImport()
            } else {
                continueEditorImport()
            }
            return
        }
        let nextWorkspace = pendingWorkspaceTool ?? pendingToolSelection.map(IOSEditorWorkspaceTool.standard)
        pendingToolSelection = nil
        pendingWorkspaceTool = nil
        if let nextWorkspace {
            activateWorkspaceTool(nextWorkspace, leavingWorkspace: leavingWorkspace)
        } else {
            finishEditorTool()
        }
    }

    func retryEditorSave(continueImport: (() -> Void)? = nil, continueCollection: (() -> Void)? = nil) {
        if isEditorDraftActive && backend?.hasFailedDraftSave == true {
            if pendingWorkspaceTool != nil || pendingToolSelection != nil || pendingFileImport ||
                pendingPhotoImport || !pendingSystemPhotoURLs.isEmpty || pendingAdjustmentAction != nil ||
                pendingCollectionNavigation != nil {
                finishDraftNavigation(apply: true, continueImport: continueImport, continueCollection: continueCollection)
            } else {
                applyEditorDraft()
            }
        } else if !pendingSystemPhotoURLs.isEmpty {
            continueImport?()
        } else if pendingFileImport || pendingPhotoImport {
            if let continueImport { continueImport() } else { continueEditorImport() }
        } else if pendingCollectionNavigation != nil {
            if let continueCollection { continueCollection() } else { continueCollectionNavigationWithoutFetch() }
        } else if pendingAdjustmentAction != nil {
            continueAdjustmentAction()
        } else {
            backend?.retrySave(settings: settings)
        }
    }

    func selectEditorGroup(_ group: EditorAdjustmentGroup) {
        guard !editorBusy else { return }
        closeQuickPresets()
        guard !isEditorDraftActive else { return }
        localGroupSelected = false
        selectedGroup = group
    }

    func selectLocalEditorGroup() {
        guard !editorBusy, !settings.isHDREditing else { return }
        closeQuickPresets()
        guard !isEditorDraftActive else { return }
        localGroupSelected = true
    }

    func requestToolWorkspaceExit() {
        guard toolWorkspaceOpen, !editorBusy else { return }
        if !hslTargetEnabled && !curveTargetEnabled { cancelSliderInteraction() }
        if isEditorDraftChanged {
            pendingToolSelection = nil
            pendingWorkspaceTool = nil
            draftExitPresented = true
        } else {
            finishEditorTool()
        }
    }

    func cancelDraftNavigation(onSystemPhotoSkipped: (@MainActor @Sendable () -> Void)? = nil) {
        let skippedSystemPhoto = !pendingSystemPhotoURLs.isEmpty
        if skippedSystemPhoto {
            let skipped = pendingSystemPhotoURLs.removeFirst()
            for url in skipped { releaseImportedFile(url) }
        }
        pendingCollectionNavigation = nil
        pendingAdjustmentAction = nil
        pendingFileImport = false
        pendingPhotoImport = false
        pendingToolSelection = nil
        pendingWorkspaceTool = nil
        if skippedSystemPhoto, let onSystemPhotoSkipped {
            DispatchQueue.main.async(execute: onSystemPhotoSkipped)
        }
    }

    func resetForNewSource() {
        cancelAutoAdjust()
        clearExportSizeEstimate()
        leaveObjectSelect()
        workspaceDraft = nil
        toolWorkspaceOpen = false
        workspaceDraftID = UUID()
        geometrySelected = false
        lensSelected = false
        localGroupSelected = false
        localMasksSelected = false
        spotHealSelected = false
        selectedMaskLayerID = nil
        selectedMaskComponentID = nil
        maskOverlayVisible = false
        maskRangeEyedropperActive = false
        maskRangeSampleNotice = nil
        selectedSpotHealID = nil
        maskActiveBrushPoint = nil
        maskActiveSpotPoint = nil
        toolState.maskCanvasSession = nil
        toolState.preparedLocalResetCandidate = nil
        toolState.preparedLocalResetScope = nil
        selectedColorScienceTool = nil
        pointColorEyedropperEnabled = false
        selectedPointColorSwatchIndex = 0
        cancelHSLTarget()
        cancelCurveTarget()
        gradingZone = .shadows
        gradingGlobalSelected = false
        photoViewing.sourceChanged()
        referenceView.resetForPhotoSwitch()
        photoViewport = PhotoViewport()
        canvasState.canvasZoomScale = 0
        canvasState.canvasFitScale = 0
        backend?.clearCaptureSharpeningMaskPreviewCache()
        inspection.resetForNewSource()
        clearFocusPointCache()
        pendingFileImport = false
        pendingPhotoImport = false
        photoPickerKind = .photo
        showingSnapshots = false
        showingReferenceRecentPicker = false
        pendingAdjustmentAction = nil
        queuedPresetAction = nil
        applyingPreset = nil
        returnToPresetLibrary = false
        if adjustmentSheet == .presetSave || adjustmentSheet == .presetApply { adjustmentSheet = nil }
        adjustmentFine = false
        geometryDraft = nil
        lensDraft = nil
        pendingToolSelection = nil
        pendingWorkspaceTool = nil
        preparedReset = nil
        preparedResetScope = nil
        resetConfirmationPresented = false
        draftExitPresented = false
        cancelRulerFocus()
        let clearedTool = EditorToolSourceState(
            choosingMasterRecipe: choosingMasterRecipe
        ).afterSourceChange
        choosingMasterRecipe = clearedTool.choosingMasterRecipe
    }

    func requestLocalReset(_ scope: IOSAdjustmentResetScope) {
        guard !editorBusy else { return }
        switch scope {
        case .shared(let sharedScope):
            requestEditorReset(sharedScope)
        case .localMasks, .spotHeal, .allLocal:
            let baseState = backend?.currentEditState(settings: settings)
                ?? PhotoEditState(settings: settings, updatedAt: Date(timeIntervalSince1970: 0))
            let workingState = baseState.replacing(settings: effectivePreviewSettings, preservingFilmID: baseState.filmID)
            let result: EditorAdjustmentResetResult
            switch scope {
            case .localMasks: result = EditorAdjustmentRules.resetLocalMasks(in: workingState)
            case .spotHeal: result = EditorAdjustmentRules.resetSpotHeal(in: workingState)
            case .allLocal: result = EditorAdjustmentRules.resetAllLocalAdjustments(in: workingState)
            case .shared: return
            }
            switch result {
            case .unchanged:
                break
            case .blocked(let reason):
                backend?.statusMessage = reason.message
            case .candidate(let candidate, let requiresConfirmation):
                toolState.preparedLocalResetScope = scope
                toolState.preparedLocalResetCandidate = candidate
                if requiresConfirmation {
                    resetConfirmationPresented = true
                } else {
                    confirmEditorReset()
                }
            }
        }
    }


    func prepareEditorReset(_ scope: EditorAdjustmentScope) -> EditorResetPreparation {
        guard let backend else { return .blocked(.sourceNotReady) }
        return backend.prepareReset(scope, settings: settings, revision: settingsRevision, draft: editorDraftSnapshot)
    }

    @discardableResult
    func commitEditorReset(_ prepared: PreparedEditorReset) -> Bool {
        guard let backend, !editorBusy,
              let candidate = backend.commitReset(prepared, settings: settings, revision: settingsRevision,
                                                  draft: editorDraftSnapshot) else {
            return false
        }
        if prepared.updatesDraft {
            if currentEditorTool == .geometry || currentEditorTool == .lens {
                var geometry = geometryDraftState
                if preparedResetScope == .group(.geometry) { geometry.includesLens = true }
                workspaceDraft?.update(candidate.settings, geometry: geometry)
                if geometrySelected { geometryDraft = candidate.settings.geometrySettings }
                if lensSelected { lensDraft = candidate.settings }
            } else {
                workspaceDraft?.update(candidate.settings)
            }
        } else {
            let parametersChanged = settings != candidate.settings
            workingSettings = candidate.settings
            if !parametersChanged {
                settingsRevision = UUID()
                queueEditorSettingsChange(candidate.settings)
            }
        }
        return true
    }

    func requestEditorReset(_ scope: EditorAdjustmentScope) {
        guard !editorBusy else { return }
        presentEditorReset(scope)
    }

    func presentEditorReset(_ scope: EditorAdjustmentScope) {
        switch prepareEditorReset(scope) {
        case .unchanged:
            break
        case .blocked(let reason):
            backend?.statusMessage = reason.message
        case .prepared(let candidate):
            preparedResetScope = scope
            preparedReset = candidate
            if candidate.requiresConfirmation {
                resetConfirmationPresented = true
            } else {
                confirmEditorReset()
            }
        }
    }

    func confirmEditorReset() {
        if let localCandidate = toolState.preparedLocalResetCandidate,
           let localScope = toolState.preparedLocalResetScope {
            toolState.preparedLocalResetCandidate = nil
            toolState.preparedLocalResetScope = nil
            if isEditorDraftActive {
                workspaceDraft?.update(localCandidate.settings)
            } else {
                workingSettings = localCandidate.settings
            }
            if localScope == .localMasks || localScope == .allLocal {
                exitMaskLayerIsolation(reschedule: true)
                selectedMaskLayerID = nil
                selectedMaskComponentID = nil
                maskRangeEyedropperActive = false
            }
            if localScope == .spotHeal || localScope == .allLocal {
                selectedSpotHealID = nil
            }
            return
        }
        guard let candidate = preparedReset else { return }
        if !commitEditorReset(candidate) {
            backend?.statusMessage = L10n.text("照片或调整已变化，请重新确认重置。")
        }
        preparedReset = nil
        preparedResetScope = nil
    }

    func cancelEditorReset() {
        toolState.preparedLocalResetCandidate = nil
        toolState.preparedLocalResetScope = nil
        preparedReset = nil
        preparedResetScope = nil
    }

    func cancelAutoAdjust() {
        autoAdjusting = false
        backend?.cancelAutoAdjust()
    }

    func handleScenePhaseChange(_ phase: ScenePhase) {
        backend?.setLookPreviewAppActive(phase == .active)
        if phase != .active { cancelAutoAdjust() }
        if phase == .background || phase == .inactive {
            preserveEditorDraft()
            cancelSliderInteraction()
            _ = backend?.saveCurrentSettings(settings)
        }
        backend?.pauseMemoryWait(phase == .background)
        if phase == .background {
            exitMaskLayerIsolation(reschedule: true)
            cancelSubjectMask()
            suspendObjectSelectForBackground()
            batchExportHandle?.cancel(forBackground: true)
            backend?.cancelHDRExport()
        } else if phase == .active {
            resumeObjectSelectFromBackground()
        }
        if phase != .active {
            collectionBatchHandoff.cancelAutomaticStart()
            backend?.cancelCollectionExportPreparation()
            backend?.cancelQuickPreset()
            cancelRulerFocus()
            photoViewing.endTemporaryViewing()
        }
    }
}
