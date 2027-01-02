import Foundation
import Observation
import RawLabKit
import SwiftUI

extension EditorCoordinator {

    var showingBefore: Bool {
        get { photoViewing.holdingBefore }
        set {
            if newValue { photoViewing.beginHolding(isDraft: isEditorDraftActive) }
            else { photoViewing.endTemporaryViewing() }
        }
    }

    var editingLocked: Bool {
        isImporting || isSaving || (backend?.isBusy == true) || (batchExportHandle?.isRunning == true)
    }

    var editorBusy: Bool {
        (backend?.isBusy == true) || (backend?.isLoadingLUTs == true) || (backend?.isImportingLooks == true) || (backend?.isUpdatingLooks == true) || editingLocked
    }

    var workingSettings: RawSettings {
        get { editorDraftSnapshot.projecting(on: settings) }
        set {
            guard !editorBusy else { return }
            if var draft = workspaceDraft {
                draft.update(newValue, geometry: geometryDraftState, interactive: isAdjustingSlider)
                workspaceDraft = draft
            } else {
                settings = newValue
            }
            reconcileIsolatedMaskLayer(reschedule: true)
            updateObjectSelectPhoto()
        }
    }

    var geometryDraftState: EditorGeometryDraftState {
        EditorGeometryDraftState(
            preset: geometryAspectPreset.rawValue,
            lockedRatio: geometryLockedRatio,
            swapped: geometryAspectSwapped,
            grid: geometryGrid,
            includesLens: workspaceDraft?.step.geometry.includesLens ?? false
        )
    }

    var effectivePreviewSettings: RawSettings {
        editorDraftSnapshot.projecting(on: settings)
    }

    var editorDraftSnapshot: EditorDraftSnapshot {
        EditorDraftSnapshot(
            geometry: geometryDraft,
            lens: lensDraft,
            tool: currentEditorTool,
            destination: pendingToolSelection,
            workspace: !toolWorkspaceOpen ? nil : workspaceDraft
        )
    }

    var draftPreviewSettings: RawSettings {
        previewSettings(for: editorDraftSnapshot)
    }

    /// 专供主画布预览与清晰图块使用的参数入口；不改动共用的 `workingSettings` / `draftPreviewSettings` / `settings`。
    var canvasPreviewSettings: RawSettings {
        let base = draftPreviewSettings
        guard let id = activeIsolatedMaskLayerID else { return base }
        return base.isolatingMaskLayer(id: id)
    }

    func previewSettings(for draft: EditorDraftSnapshot) -> RawSettings {
        var result = draft.projecting(on: settings)
        if geometrySelected { result.setGeometrySettings(GeometrySettings()) }
        return result
    }

    var isEditorDraftActive: Bool {
        toolWorkspaceOpen && workspaceDraft != nil
    }

    var isEditorDraftChanged: Bool {
        editorDraftSnapshot.isChanged(from: settings)
    }

    var currentEditorTool: EditorToolSelection {
        if geometrySelected { return .geometry }
        if lensSelected { return .lens }
        if choosingMasterRecipe { return .recipe }
        if let selectedHDRRenditionTool { return selectedHDRRenditionTool }
        if let selectedColorScienceTool { return selectedColorScienceTool }
        return selectedAdjustment.map(EditorToolSelection.adjustment) ?? .film
    }

    var currentWorkspaceTool: IOSEditorWorkspaceTool {
        if localMasksSelected { return .localMasks }
        if spotHealSelected { return .spotHeal }
        return .standard(currentEditorTool)
    }

    var localMaskToolActive: Bool {
        localMasksSelected && isEditorDraftActive && !editorBusy &&
            adjustmentSheet == nil && !draftExitPresented && !resetConfirmationPresented &&
            !settings.isHDREditing
    }

    var spotHealToolActive: Bool {
        spotHealSelected && isEditorDraftActive && !editorBusy &&
            adjustmentSheet == nil && !draftExitPresented && !resetConfirmationPresented &&
            !settings.isHDREditing
    }

    var pointColorEyedropperActive: Bool {
        pointColorEyedropperEnabled && isEditorDraftActive &&
            currentEditorTool == .pointColor && !editorBusy &&
            adjustmentSheet == nil && !draftExitPresented && !resetConfirmationPresented &&
            !settings.isHDREditing
    }

    var hslTargetActive: Bool {
        hslTargetEnabled && selectedAdjustment == .hsl && isEditorDraftActive &&
            currentEditorTool == .adjustment(.hsl) && !editorBusy &&
            adjustmentSheet == nil && !draftExitPresented && !resetConfirmationPresented
    }

    var curveTargetActive: Bool {
        curveTargetEnabled && selectedAdjustment == .toneCurve && isEditorDraftActive &&
            currentEditorTool == .adjustment(.toneCurve) && !editorBusy &&
            adjustmentSheet == nil && !draftExitPresented && !resetConfirmationPresented
    }

    var canUseWBProbe: Bool {
        guard let backend, !workingSettings.isHDREditing else { return false }
        if backend.isRasterSource { return !workingSettings.hasLegacyRecipeTint }
        guard backend.isRawSource else { return false }
        if backend.isX3fSource && workingSettings.x3fMode == .normal { return false }
        return backend.cameraWhiteBalance != nil
    }

    var wbProbeActive: Bool {
        wbEyedropperEnabled && canUseWBProbe && (selectedAdjustment == .temperature || selectedAdjustment == .tint) &&
            isEditorDraftActive &&
            (currentEditorTool == .adjustment(.temperature) || currentEditorTool == .adjustment(.tint)) &&
            !editorBusy && adjustmentSheet == nil && !draftExitPresented && !resetConfirmationPresented &&
            !settings.isHDREditing
    }

    var canStartFileExport: Bool {
        !isSaving && !showingExportSize && fileExportRequest == nil
    }

    var resetSnapshot: PhotoEditState {
        let state = backend?.currentEditState(settings: settings)
            ?? PhotoEditState(settings: settings, updatedAt: Date(timeIntervalSince1970: 0))
        return state.replacing(settings: effectivePreviewSettings, preservingFilmID: state.filmID)
    }

    var resetContext: EditorAdjustmentContext {
        let wb = backend?.cameraWhiteBalance
        return EditorAdjustmentContext(
            isRaw: backend?.isRawSource == true,
            defaultExposureMode: RawSettings.default.exposureMode,
            cameraTemperature: wb?.isCalibrated == true ? wb?.temperature : nil,
            cameraTint: wb?.isCalibrated == true ? wb?.tint : nil,
            analogAvailable: backend?.adjustmentAnalogAvailable ?? true,
            defaultCaptureSharpening: backend?.defaultCaptureSharpening ?? .v4LegacyDefault,
            isX3f: backend?.isX3fSource == true,
            isCameraRawHDR: backend?.isCameraRawHDR == true
        )
    }

    func resetModified(_ scope: EditorAdjustmentScope) -> Bool {
        EditorAdjustmentRules.isModified(scope, snapshot: resetSnapshot, context: resetContext)
    }

    func normalizeHDRNavigation(isHDREditing: Bool) {
        if isHDREditing {
            exitMaskLayerIsolation(reschedule: false)
            leaveObjectSelect()
            if localGroupSelected {
                localGroupSelected = false
                selectedGroup = .light
            }
            if localMasksSelected || spotHealSelected {
                if toolWorkspaceOpen {
                    discardEditorDraft()
                }
                localMasksSelected = false
                spotHealSelected = false
                toolWorkspaceOpen = false
                maskOverlayVisible = false
                maskRangeEyedropperActive = false
                maskRangeSampleNotice = nil
                selectedAdjustment = .exposure
                selectedGroup = .light
                backend?.hasAdjustmentDraft = false
            }
            if selectedColorScienceTool != nil &&
                !(selectedColorScienceTool == .captureSharpening && backend?.isCameraRawHDR == true && backend?.rawSourceSupportsDetail == true) {
                selectedColorScienceTool = nil
                selectedAdjustment = .exposure
                selectedGroup = .light
                selectedHDRRenditionTool = nil
                pointColorEyedropperEnabled = false
            }
            return
        }
        if selectedGroup == .hdrRendition || selectedHDRRenditionTool != nil {
            selectedGroup = .light
            selectedHDRRenditionTool = nil
            selectedAdjustment = .exposure
        }
    }


    func handleSettingsChange(_ newValue: RawSettings) {
        cancelAutoAdjust()
        normalizeHDRNavigation(isHDREditing: newValue.isHDREditing)
        reconcileIsolatedMaskLayer(reschedule: false)
        if !canUseWBProbe {
            wbEyedropperEnabled = false
            wbProbeNotice = nil
        }
        settingsRevision = UUID()
        backend?.committedPreviewSettings = newValue
        if backend?.consumeRestoredSettings(newValue) == true { return }
        if backend?.consumePersistedEditorSettings(newValue) == true { return }
        queueEditorSettingsChange(newValue)
    }

    func handleDraftSnapshotChange(old: EditorDraftSnapshot, draft: EditorDraftSnapshot) {
        backend?.hasAdjustmentDraft = draft.isActive
        if draft.isActive, previewSettings(for: old) != previewSettings(for: draft) {
            previewEditorDraft()
        }
    }

    func queueEditorSettingsChange(_ newSettings: RawSettings) {
        showingBefore = false
        backend?.queueSettingsSave(newSettings)
        let canvasSettings = canvasPreviewSettings
        let isolatedID = activeIsolatedMaskLayerID
        if isAdjustingSlider {
            backend?.scheduleCoordinatorPreviewUpdate(settings: canvasSettings, delay: 0,
                                                      includeHistogram: false, quality: .interactive,
                                                      isolatedMaskLayerID: isolatedID)
        } else {
            _ = backend?.saveCurrentSettings(newSettings)
            backend?.updateCoordinatorPreview(settings: canvasSettings, includeHistogram: true, quality: .final,
                                              isolatedMaskLayerID: isolatedID)
        }
    }

    func previewEditorDraft() {
        guard let backend, !editorBusy, backend.hasImage else { return }
        showingBefore = false
        backend.committedPreviewSettings = draftPreviewSettings
        let canvasSettings = canvasPreviewSettings
        let isolatedID = activeIsolatedMaskLayerID
        if isAdjustingSlider {
            backend.scheduleCoordinatorPreviewUpdate(settings: canvasSettings, delay: 0,
                                                     includeHistogram: false, quality: .interactive,
                                                     isolatedMaskLayerID: isolatedID)
        } else {
            backend.updateCoordinatorPreview(settings: canvasSettings, includeHistogram: true, quality: .final,
                                             isolatedMaskLayerID: isolatedID)
        }
    }

    func setSliderEditing(_ editing: Bool, reduceMotion: Bool = false) {
        guard !editorBusy else {
            isAdjustingSlider = false
            backend?.setLookPreviewInteracting(false)
            cancelRulerFocus()
            return
        }
        let wasEditing = isAdjustingSlider
        if !isEditorDraftActive {
            if editing && !wasEditing {
                guard backend?.beginAdjustmentInteraction(settings: settings) == true else { return }
            } else if !editing && (wasEditing || backend?.adjustmentInteractionRejected == true) {
                _ = backend?.endAdjustmentInteraction(settings: settings)
            }
        }
        isAdjustingSlider = editing
        backend?.setLookPreviewInteracting(editing)
        updateRulerFocus(editing: editing, wasEditing: wasEditing, reduceMotion: reduceMotion)
        if !editing {
            workspaceDraft?.finishInteraction()
            if !geometrySelected {
                backend?.updateCoordinatorPreview(settings: canvasPreviewSettings, includeHistogram: true, quality: .final,
                                                  isolatedMaskLayerID: activeIsolatedMaskLayerID)
            }
        }
    }

    func cancelSliderInteraction() {
        hslTargetInteraction.cancel()
        hslTargetHistoryActive = false
        hslTargetPoint = nil
        hslTargetNotice = nil
        curveTargetInteraction.cancel()
        curveTargetHistoryActive = false
        curveTargetPoint = nil
        curveTargetNotice = nil
        if let original = backend?.cancelAdjustmentInteraction() {
            settings = original
            backend?.updateCoordinatorPreview(settings: original, includeHistogram: true, quality: .final)
        }
        isAdjustingSlider = false
        backend?.setLookPreviewInteracting(false)
        cancelRulerFocus()
    }

    func cancelHSLTarget() {
        guard hslTargetPoint != nil || hslTargetNotice != nil || hslTargetInteraction.isWaiting ||
              hslTargetInteraction.isDragging || hslTargetInteraction.selection != nil ||
              hslTargetHistoryActive else { return }
        hslTargetInteraction.cancel()
        hslTargetPoint = nil
        hslTargetNotice = nil
        if hslTargetHistoryActive {
            hslTargetHistoryActive = false
            cancelSliderInteraction()
        }
    }

    func cancelCurveTarget() {
        guard curveTargetPoint != nil || curveTargetNotice != nil || curveTargetInteraction.isWaiting ||
              curveTargetInteraction.isDragging || curveTargetInteraction.selection != nil ||
              curveTargetHistoryActive else { return }
        curveTargetInteraction.cancel()
        curveTargetPoint = nil
        curveTargetNotice = nil
        if curveTargetHistoryActive {
            curveTargetHistoryActive = false
            cancelSliderInteraction()
        }
    }

    func updateRulerFocus(editing: Bool, wasEditing: Bool, reduceMotion: Bool = false) {
        rulerFocusTask?.cancel()
        if editing {
            withAnimation(reduceMotion ? nil : .easeOut(duration: 0.1)) { rulerFocusPhase = .dragging }
            return
        }
        guard wasEditing, !reduceMotion else {
            rulerFocusPhase = .idle
            return
        }
        rulerFocusPhase = .holding
        rulerFocusTask = Task { @MainActor in
            do { try await Task.sleep(for: .milliseconds(160)) } catch { return }
            withAnimation(.easeOut(duration: 0.18)) { rulerFocusPhase = .restoring }
            do { try await Task.sleep(for: .milliseconds(180)) } catch { return }
            rulerFocusPhase = .idle
        }
    }

    func cancelRulerFocus() {
        rulerFocusTask?.cancel()
        rulerFocusTask = nil
        rulerFocusPhase = .idle
        isAdjustingSlider = false
        backend?.setLookPreviewInteracting(false)
    }
}

enum IndeterminateProgressMath {
    static let cycleDuration: TimeInterval = 1.25

    static func segment(elapsed: TimeInterval) -> ClosedRange<Double> {
        guard elapsed.isFinite else { return segment(forPhase: 0) }
        let wrapped = elapsed.truncatingRemainder(dividingBy: cycleDuration)
        let normalizedElapsed = wrapped >= 0 ? wrapped : wrapped + cycleDuration
        return segment(forPhase: normalizedElapsed / cycleDuration)
    }

    static func segment(forPhase phase: Double) -> ClosedRange<Double> {
        let p = phase.isFinite ? min(max(phase, 0), 1) : 0
        let front = min(1.0, pow(p, 0.72) * 1.28)
        let tail = max(0.0, pow(p, 1.55) * 1.28 - 0.28)
        return min(tail, front)...front
    }
}

struct EditorLoadingPresentation: Equatable {
    let showsTopProgressLine: Bool
    /// 只是在重算画面时，进度条和说明一样等一会儿再出现，很快算完就不闪。
    let delaysTopProgressLine: Bool
    let showsEmptyCanvasLoading: Bool
    let topBannerMessageKey: String?
    let showsTopBannerImmediately: Bool
    let progressAccessibilityKey: String

    var delayedBannerKey: String? {
        showsTopBannerImmediately ? nil : topBannerMessageKey
    }

    static func resolve(
        hasImage: Bool,
        isImporting: Bool,
        isViewModelBusy: Bool,
        isSaving: Bool,
        isExportingHDR: Bool,
        cameraHDRPreflight: Bool,
        isImportingLooks: Bool,
        isUpdatingLooks: Bool = false,
        isLoadingLUTs: Bool,
        previewRendering: Bool,
        previewResizePending: Bool,
        matchingProcessing: Bool,
        autoAdjusting: Bool,
        isBatchExportRunning: Bool,
        isAdjustingSlider: Bool
    ) -> EditorLoadingPresentation {
        let isOpeningPhoto = isImporting || (isViewModelBusy && !isSaving && !isExportingHDR && !cameraHDRPreflight)
        let isRendering = previewRendering || previewResizePending
        let hasLongTask = isOpeningPhoto || isExportingHDR || isSaving || cameraHDRPreflight ||
            isImportingLooks || isUpdatingLooks || isLoadingLUTs || matchingProcessing || autoAdjusting || isBatchExportRunning
        // 拖动滑块、涂抹时画面一直在重算，进度条跟着开关只会不停闪动。
        let showsTopProgressLine = hasLongTask || (isRendering && !isAdjustingSlider)
        let showsEmptyCanvasLoading = !hasImage && isOpeningPhoto

        let topBannerMessageKey: String?
        let showsTopBannerImmediately: Bool
        if isExportingHDR || isSaving {
            topBannerMessageKey = nil
            showsTopBannerImmediately = false
        } else if isOpeningPhoto {
            if showsEmptyCanvasLoading {
                topBannerMessageKey = nil
                showsTopBannerImmediately = false
            } else {
                topBannerMessageKey = "正在导入照片…"
                showsTopBannerImmediately = true
            }
        } else if cameraHDRPreflight {
            topBannerMessageKey = "正在显影…"
            showsTopBannerImmediately = true
        } else if isImportingLooks {
            topBannerMessageKey = "正在导入外观"
            showsTopBannerImmediately = true
        } else if matchingProcessing {
            topBannerMessageKey = "正在匹配原画面…"
            showsTopBannerImmediately = true
        } else if autoAdjusting {
            topBannerMessageKey = "正在处理"
            showsTopBannerImmediately = false
        } else if isRendering && !isAdjustingSlider {
            topBannerMessageKey = "正在显影…"
            showsTopBannerImmediately = false
        } else {
            topBannerMessageKey = nil
            showsTopBannerImmediately = false
        }

        let progressAccessibilityKey: String
        if isOpeningPhoto {
            progressAccessibilityKey = "正在导入照片…"
        } else if isExportingHDR {
            progressAccessibilityKey = "正在导出"
        } else if isSaving {
            progressAccessibilityKey = "正在保存"
        } else if isImportingLooks {
            progressAccessibilityKey = "正在导入外观"
        } else if isUpdatingLooks {
            progressAccessibilityKey = "正在处理"
        } else if matchingProcessing {
            progressAccessibilityKey = "正在匹配原画面…"
        } else if isLoadingLUTs {
            progressAccessibilityKey = "正在加载胶片"
        } else if autoAdjusting {
            progressAccessibilityKey = "正在处理"
        } else {
            progressAccessibilityKey = "正在显影…"
        }

        return EditorLoadingPresentation(
            showsTopProgressLine: showsTopProgressLine,
            delaysTopProgressLine: !hasLongTask,
            showsEmptyCanvasLoading: showsEmptyCanvasLoading,
            topBannerMessageKey: topBannerMessageKey,
            showsTopBannerImmediately: showsTopBannerImmediately,
            progressAccessibilityKey: progressAccessibilityKey
        )
    }
}
