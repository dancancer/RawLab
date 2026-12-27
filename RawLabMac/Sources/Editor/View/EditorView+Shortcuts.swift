import RawLabKit
import RawLabNative
import SwiftUI
import AppKit

extension EditorView {
    private func toggleBothSidebars() {
        guard workspaceLayout.mode != .preview else { return }
        if workspaceLayout.mode == .selection {
            workspaceLayout.toggleLibrary(width: windowWidth)
            return
        }
        let willHideInspector = showInspector && (showFiles || showInspector)
        if willHideInspector {
            ParameterValueField.cancelPendingInputs()
            model.requestLeavingGeometryDraft {
                exitHSLTarget()
                exitCurveTarget()
                exitWBProbe()
                exitPointColorEyedropper()
                model.cancelMaskRangeEyedropper()
                model.endMaskBrushStroke()
                model.endSpotHealGesture()
                model.inspection.pinModeEnabled = false
                model.closeQuickPresets()
                workspaceLayout.toggleBothPanels(width: windowWidth, hasPhoto: model.file != nil)
            }
        } else {
            workspaceLayout.toggleBothPanels(width: windowWidth, hasPhoto: model.file != nil)
        }
    }

    func handleCommandShortcut(_ event: NSEvent) -> Bool {
        guard model.adjustmentSheet == nil,
              !model.geometryDraftDeparturePending,
              model.resetConfirmation == nil,
              model.resetBlockedMessage == nil,
              model.lookImportReport == nil,
              !showsProcessingSettings,
              !showsHistogram,
              !showsSnapshots else { return false }
        let mods = event.modifierFlags.intersection([.command, .option, .control, .shift])
        let key = event.charactersIgnoringModifiers?.lowercased() ?? ""
        if mods == .command {
            switch key {
            case "z":
                guard model.canUndoStep else { return false }
                model.undoStep()
                return true
            case "y":
                guard model.canRedoAdjustment else { return false }
                model.redoAdjustment()
                return true
            case "u":
                guard !event.isARepeat, model.canAutoExposure else { return false }
                model.autoExposure()
                return true
            case "0":
                guard showsPhotoWorkspace, model.result != nil, model.geometryDraft == nil else { return false }
                fit()
                return true
            case "1":
                guard showsPhotoWorkspace, model.result != nil, model.geometryDraft == nil else { return false }
                actualPixels()
                return true
            case "+", "=":
                guard showsPhotoWorkspace, model.result != nil, model.geometryDraft == nil else { return false }
                zoom(1.25)
                return true
            case "-":
                guard showsPhotoWorkspace, model.result != nil, model.geometryDraft == nil else { return false }
                zoom(1 / 1.25)
                return true
            default:
                return false
            }
        }
        if mods == [.command, .shift] {
            switch key {
            case "z":
                guard model.canRedoAdjustment else { return false }
                model.redoAdjustment()
                return true
            case "r":
                guard !event.isARepeat, model.canResetAllAdjustments else { return false }
                model.requestAdjustmentReset(.all)
                return true
            case "+", "=":
                guard showsPhotoWorkspace, model.result != nil, model.geometryDraft == nil else { return false }
                zoom(1.25)
                return true
            default:
                return false
            }
        }
        return false
    }

    func handleEditorShortcut(_ event: NSEvent) -> Bool {
        guard model.adjustmentSheet == nil, !showsProcessingSettings, !showsHistogram, !showsSnapshots else { return false }
        let mods = event.modifierFlags.intersection([.command, .option, .control, .shift])
        guard mods.isSubset(of: [.shift]) else { return false }
        let shift = mods.contains(.shift)

        if event.keyCode == 48 {
            guard !event.isARepeat, workspaceLayout.mode != .preview else { return false }
            toggleBothSidebars()
            return true
        }
        if !shift && (event.keyCode == 123 || event.keyCode == 124) {
            guard !MacViewingKeyboard.isInteractiveControlResponder(event.window?.firstResponder ?? NSApp?.keyWindow?.firstResponder),
                  showsPhotoWorkspace, model.geometryDraft == nil, !anyTargetActive,
                  !model.exporting, !model.importing, !model.isAgentTakeoverLocked else { return false }
            return stepAdjacentPhoto(delta: event.keyCode == 123 ? -1 : 1)
        }
        if showsPhotoWorkspace && !model.isEditingLocked && model.handleLocalEditKeyDown(
            charactersIgnoringModifiers: event.charactersIgnoringModifiers,
            modifiers: event.modifierFlags
        ) {
            return true
        }
        guard !event.isARepeat, let key = event.charactersIgnoringModifiers?.lowercased() else { return false }
        switch key {
        case "g" where !shift:
            guard !model.exporting && !model.importing else { return false }
            switchWorkspace(to: .selection)
            return true
        case "d" where !shift:
            guard !model.exporting && !model.importing else { return false }
            switchWorkspace(to: .editing)
            return true
        case "f" where !shift:
            guard !model.exporting && !model.importing else { return false }
            if workspaceLayout.mode == .preview {
                switchWorkspace(to: .editing)
                return true
            }
            guard model.result != nil else { return false }
            switchWorkspace(to: .preview)
            return true
        case "z" where !shift:
            guard showsPhotoWorkspace, model.result != nil, model.geometryDraft == nil else { return false }
            toggleActualPixels(at: model.inspection.liveOutputPoint)
            return true
        case "j" where !shift:
            guard showsPhotoWorkspace, model.result != nil, model.geometryDraft == nil else { return false }
            clipping.toggle()
            return true
        case "y":
            guard showsPhotoWorkspace, model.result != nil, model.canComparePreview, model.neutral != nil else { return false }
            let targetMode: MacCompareMode = shift ? .wipe : .sideBySide
            if viewing.enabled && viewing.preferredMode == targetMode {
                viewing.close()
            } else {
                viewing.select(targetMode)
            }
            return true
        case "r" where !shift:
            guard !model.isEditingLocked else { return false }
            return toggleCropShortcut()
        case "w" where !shift:
            guard !model.isEditingLocked else { return false }
            return toggleWBProbeShortcut()
        case "q" where !shift:
            guard !model.isEditingLocked else { return false }
            return toggleSpotHealShortcut()
        case "k" where !shift:
            guard !model.isEditingLocked else { return false }
            return activateLocalMaskShortcut(kind: .brush)
        case "m":
            guard !model.isEditingLocked else { return false }
            return activateLocalMaskShortcut(kind: shift ? .radialGradient : .linearGradient)
        default:
            return false
        }
    }

    private func stepAdjacentPhoto(delta: Int) -> Bool {
        if model.activeRemotePhoto != nil {
            return pinejay.stepPhoto(
                delta: delta,
                in: model,
                viewport: viewport,
                actualToFitRatio: actualToFitRatio
            )
        }
        guard let current = model.file else { return false }
        let currentStd = current.standardizedFileURL
        let folderPhotos: [URL]
        if let browsed = browser.folder?.photos,
           browsed.contains(where: { $0.standardizedFileURL == currentStd }) {
            folderPhotos = browsed
        } else {
            folderPhotos = (try? DirectoryContents.read(current.deletingLastPathComponent()).photos) ?? []
        }
        guard let index = folderPhotos.firstIndex(where: { $0.standardizedFileURL == currentStd }) else { return false }
        let targetIndex = index + delta
        guard folderPhotos.indices.contains(targetIndex) else { return false }
        model.updateBrowsingFolderPhotos(folderPhotos)
        openWorkspacePhoto(folderPhotos[targetIndex])
        return true
    }

    @discardableResult
    func toggleCropShortcut() -> Bool {
        guard model.file != nil, model.result != nil, !model.exporting, !model.importing else { return false }
        if model.geometryDraft != nil {
            if model.geometryDraftTab != .crop {
                _ = model.selectGeometryDraftTab(.crop)
            } else {
                model.requestLeavingGeometryDraft { model.cancelGeometryDraft() }
            }
            return true
        }
        if workspaceLayout.mode != .editing { workspaceLayout.setMode(.editing) }
        workspaceLayout.showInspector()
        model.selectAdjustmentGeometryTab(.crop)
        return true
    }

    @discardableResult
    func toggleWBProbeShortcut() -> Bool {
        guard model.file != nil, model.result != nil, !model.exporting, !model.importing else { return false }
        if model.wbEyedropperEnabled {
            exitWBProbe()
            return true
        }
        let enableWB = {
            if workspaceLayout.mode != .editing { workspaceLayout.setMode(.editing) }
            workspaceLayout.showInspector()
            model.selectAdjustmentTool(.whiteBalance)
            model.wbEyedropperEnabled = true
        }
        if model.geometryDraft != nil {
            model.requestLeavingGeometryDraft(enableWB)
        } else if ParameterValueField.resolvePendingInputs() {
            enableWB()
        }
        return true
    }

    @discardableResult
    func toggleSpotHealShortcut() -> Bool {
        guard model.file != nil, model.result != nil, !model.settings.isHDREditing,
              !model.exporting, !model.importing else { return false }
        if model.localEditMode == .spotHeal {
            model.selectLocalEditMode(.none, restoreExpansion: true, keepCategoryOpen: false)
            return true
        }
        let enterSpot = {
            if workspaceLayout.mode != .editing { workspaceLayout.setMode(.editing) }
            workspaceLayout.showInspector()
            model.selectLocalEditMode(.spotHeal, restoreExpansion: false, keepCategoryOpen: true)
        }
        if model.geometryDraft != nil {
            model.requestLeavingGeometryDraft(enterSpot)
        } else if ParameterValueField.resolvePendingInputs() {
            enterSpot()
        }
        return true
    }

    @discardableResult
    func activateLocalMaskShortcut(kind: LocalMaskComponentKind) -> Bool {
        guard model.file != nil, model.result != nil, !model.settings.isHDREditing,
              !model.exporting, !model.importing else { return false }
        if model.localEditMode == .localMasks && model.selectedMaskComponent?.kind == kind {
            model.selectLocalEditMode(.none, restoreExpansion: true, keepCategoryOpen: false)
            return true
        }
        let enterMask = {
            if workspaceLayout.mode != .editing { workspaceLayout.setMode(.editing) }
            workspaceLayout.showInspector()
            model.activateLocalMaskTool(kind: kind)
        }
        if model.geometryDraft != nil {
            model.requestLeavingGeometryDraft(enterMask)
        } else if ParameterValueField.resolvePendingInputs() {
            enterMask()
        }
        return true
    }
}
