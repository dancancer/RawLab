import Foundation
import RawLabKit

extension EditorCoordinator {
    func openXmpPresetImport(_ draft: XmpPresetImportDraft) {
        pendingXmpPresetImport = draft
        if adjustmentSheet == nil {
            adjustmentSheet = .presets
        }
    }


    func showQuickPresets() {
        guard !editorBusy, backend?.hasImage == true else { return }
        guard closeEditorDraftCleanly() else { return }
        backend?.quickPresetsVisible = true
        localGroupSelected = false
        selectedGroup = .looks
    }

    func closeQuickPresets() {
        backend?.closeQuickPresets()
        if !localGroupSelected {
            selectedGroup = EditorAdjustmentRules.groupFor(currentEditorTool)
        }
    }

    func queuePresetAction(_ action: IOSAdjustmentAction) {
        queuedPresetAction = action
        adjustmentSheet = nil
    }

    func finishAdjustmentSheet() {
        presetLibraryRevision = UUID()
        if let action = queuedPresetAction {
            queuedPresetAction = nil
            requestAdjustmentAction(action)
        } else if returnToPresetLibrary {
            returnToPresetLibrary = false
            applyingPreset = nil
            adjustmentSheet = .presets
        } else {
            applyingPreset = nil
        }
    }

    func requestAdjustmentAction(_ action: IOSAdjustmentAction) {
        guard !editorBusy, let backend, backend.hasImage else { return }
        if backend.quickPresetStateIsPreparing { return }
        if (action == .copy || action == .presetSave) && !backend.isLookAvailable(for: settings) { return }
        cancelHSLTarget()
        cancelCurveTarget()
        cancelSliderInteraction()
        pendingAdjustmentAction = action
        if isEditorDraftChanged {
            draftExitPresented = true
            return
        }
        if isEditorDraftActive { finishEditorTool() }
        continueAdjustmentAction()
    }

    func continueAdjustmentAction() {
        guard let backend,
              let action = pendingAdjustmentAction,
              backend.saveCurrentSettings(settings) else { return }
        pendingAdjustmentAction = nil
        backend.hasAdjustmentDraft = false
        switch action {
        case .copy:
            guard backend.isLookAvailable(for: settings) else { return }
            adjustmentSheet = .copy
        case .paste:
            adjustmentSheet = .paste
        case .presetSave:
            guard backend.isLookAvailable(for: settings) else { return }
            adjustmentSheet = .presetSave
        case .presetApply(let preset):
            showQuickPresets()
            backend.applyPresetToCurrentPhoto(preset, settings: settings)
        case .presetApplyMultiple(let preset):
            applyingPreset = preset
            returnToPresetLibrary = true
            adjustmentSheet = .presetApply
        case .history:
            backend.clearAdjustmentHistoryRequest()
            adjustmentSheet = .history
        case .undo, .redo:
            let previousLayerIDs = Set(settings.localMaskSettings.layers.map(\.id))
            let results = backend.performAdjustmentHistoryStep(undo: action == .undo)
            let restored = results.last { $0.saved != nil }?.saved?.state?.settings ?? settings
            selectRestoredMaskLayerIfNeeded(previousLayerIDs: previousLayerIDs, in: restored)
            if results.contains(where: { [.failed, .blocked, .conflict].contains($0.status) }) {
                adjustmentSheet = .history
            }
        }
    }

    var showsProcessingVersionPicker: Bool {
        backend?.hasImage == true && (!settings.isHDREditing || (backend?.isRawSource == true && backend?.isCameraRawHDR == true))
    }

    var canChangeProcessingVersion: Bool {
        showsProcessingVersionPicker && !isEditorDraftActive && !editorBusy
    }

    var showsRawDetailToggle: Bool {
        EditorAdjustmentRules.showsRawDetailToggle(
            isRawSource: backend?.isRawSource == true,
            isX3fSource: backend?.isX3fSource == true,
            settings: settings,
            sourceSupportsRawDetail: backend?.rawSourceSupportsDetail == true,
            isCameraRawHDR: backend?.isCameraRawHDR == true
        )
    }

    var canToggleRawDetail: Bool {
        EditorAdjustmentRules.canToggleRawDetail(
            isRawSource: backend?.isRawSource == true,
            isX3fSource: backend?.isX3fSource == true,
            settings: settings,
            locked: isEditorDraftActive || editorBusy,
            sourceSupportsRawDetail: backend?.rawSourceSupportsDetail == true,
            isCameraRawHDR: backend?.isCameraRawHDR == true
        )
    }

    var showsCameraInputProfileControls: Bool {
        EditorAdjustmentRules.showsCameraInputProfileControls(
            isRawSource: backend?.isRawSource == true,
            isX3fSource: backend?.isX3fSource == true,
            settings: settings,
            sourceSupportsInputProfile: backend?.rawSourceSupportsDetail == true
        )
    }

    var canEditCameraInputProfile: Bool {
        EditorAdjustmentRules.canEditCameraInputProfile(
            isRawSource: backend?.isRawSource == true,
            isX3fSource: backend?.isX3fSource == true,
            settings: settings,
            locked: isEditorDraftActive || editorBusy,
            sourceSupportsInputProfile: backend?.rawSourceSupportsDetail == true
        )
    }

    func selectProcessingVersion(_ processing: ProcessingIdentity) {
        guard canChangeProcessingVersion, settings.processing != processing else { return }
        var next = settings
        next.processing = processing
        settings = next
    }

    func setRawDetail(_ on: Bool) {
        guard canToggleRawDetail, settings.rawDetail != on else { return }
        var next = settings
        next.rawDetail = on
        settings = next
    }

    var showsCaptureSharpeningToolEntry: Bool {
        backend?.isRawSource == true &&
            backend?.isX3fSource != true &&
            backend?.rawSourceSupportsDetail == true &&
            (!settings.isHDREditing || backend?.isCameraRawHDR == true)
    }

    var showsCaptureSharpeningControls: Bool {
        EditorAdjustmentRules.showsCaptureSharpeningControls(
            isRawSource: backend?.isRawSource == true,
            isX3fSource: backend?.isX3fSource == true,
            settings: workingSettings,
            sourceSupportsCaptureSharpening: backend?.rawSourceSupportsDetail == true,
            isCameraRawHDR: backend?.isCameraRawHDR == true
        )
    }

    var canEditCaptureSharpening: Bool {
        EditorAdjustmentRules.canEditCaptureSharpening(
            isRawSource: backend?.isRawSource == true,
            isX3fSource: backend?.isX3fSource == true,
            settings: workingSettings,
            locked: editorBusy || (isEditorDraftActive && currentEditorTool != .captureSharpening),
            sourceSupportsCaptureSharpening: backend?.rawSourceSupportsDetail == true,
            isCameraRawHDR: backend?.isCameraRawHDR == true
        )
    }

    var isBelowActualSizeForCaptureSharpening: Bool {
        canvasState.canvasFitScale > 0 &&
            canvasState.canvasFitScale < 0.995 &&
            canvasState.canvasZoomScale < 0.995
    }

    func updateCanvasZoom(scale: CGFloat, fitScale: CGFloat) {
        guard scale.isFinite, scale > 0, fitScale.isFinite, fitScale > 0 else { return }
        if abs(canvasState.canvasZoomScale - scale) >= 0.001 {
            canvasState.canvasZoomScale = scale
        }
        if abs(canvasState.canvasFitScale - fitScale) >= 0.001 {
            canvasState.canvasFitScale = fitScale
        }
    }

    func updateCaptureSharpening(_ mutate: (inout CaptureSharpeningSettings) -> Void) {
        guard canEditCaptureSharpening else { return }
        var next = workingSettings
        mutate(&next.captureSharpening)
        guard next.captureSharpening.isValid, next.captureSharpening != workingSettings.captureSharpening else { return }
        workingSettings = next
        if backend?.captureSharpeningMaskPreviewActive == true {
            backend?.setCaptureSharpeningMaskPreview(true, settings: workingSettings)
        }
    }

    func zoomToActualSizeForCaptureSharpening() {
        guard canvasState.canvasFitScale > 0 else { return }
        let targetRelativeScale = max(1.0, 1.0 / canvasState.canvasFitScale)
        photoViewport = PhotoViewport(relativeScale: targetRelativeScale, focus: photoViewport.focus)
    }

    func jumpToCaptureSharpeningTool() {
        showingProcessingContext = false
        guard showsCaptureSharpeningToolEntry else { return }
        localGroupSelected = false
        selectedGroup = .detail
        selectEditorTool(.captureSharpening)
    }

    func switchProcessingToV4ForCaptureSharpening() {
        guard showsCaptureSharpeningToolEntry, showsProcessingVersionPicker, !editorBusy, !settings.processing.supportsRawFrontEndV4 else { return }
        let reopenCaptureSharpening = isEditorDraftActive && currentEditorTool == .captureSharpening
        if reopenCaptureSharpening {
            guard !isEditorDraftChanged else { return }
            discardEditorDraft()
        } else if isEditorDraftActive {
            return
        }
        var next = settings
        next.processing = .v4
        settings = next
        if reopenCaptureSharpening {
            activateEditorTool(.captureSharpening)
        }
    }

    func selectEmbeddedMatrixInputProfile() {
        guard canEditCameraInputProfile, settings.inputProfile != nil else { return }
        var next = settings
        next.inputProfile = nil
        settings = next
    }

    func applyCameraInputProfile(_ profile: CameraInputProfileSettings) {
        guard canEditCameraInputProfile, settings.inputProfile != profile else { return }
        var next = settings
        next.inputProfile = profile
        settings = next
    }

    func setInputProfileHueSatMap(_ enabled: Bool) {
        guard canEditCameraInputProfile, var profile = settings.inputProfile, profile.hueSatMap != enabled else { return }
        profile.hueSatMap = enabled
        var next = settings
        next.inputProfile = profile
        settings = next
    }

    func setInputProfileLookTable(_ enabled: Bool) {
        guard canEditCameraInputProfile, var profile = settings.inputProfile, profile.lookTable != enabled else { return }
        profile.lookTable = enabled
        var next = settings
        next.inputProfile = profile
        settings = next
    }

    func setInputProfileToneCurve(_ enabled: Bool) {
        guard canEditCameraInputProfile, var profile = settings.inputProfile, profile.toneCurve != enabled else { return }
        profile.toneCurve = enabled
        var next = settings
        next.inputProfile = profile
        settings = next
    }
}
