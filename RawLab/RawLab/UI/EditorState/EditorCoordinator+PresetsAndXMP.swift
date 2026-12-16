import Foundation
import RawLabKit

extension EditorCoordinator {
    func openXmpPresetImport(_ draft: XmpPresetImportDraft) {
        pendingXmpPresetImport = draft
        if adjustmentSheet == nil {
            adjustmentSheet = .presets
        }
    }

    // MARK: - Adjustment transfer, quick presets & history modals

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
            let results = backend.performAdjustmentHistoryStep(undo: action == .undo)
            if results.contains(where: { [.failed, .blocked, .conflict].contains($0.status) }) {
                adjustmentSheet = .history
            }
        }
    }

    // 处理版本选择器与 RAW 细节优化（与 Mac 共用 EditorAdjustmentRules 规则）
    var showsProcessingVersionPicker: Bool {
        backend?.isRawSource == true && (!settings.isHDREditing || backend?.isCameraRawHDR == true)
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
