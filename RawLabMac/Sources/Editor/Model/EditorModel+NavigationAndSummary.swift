import RawLabKit
import RawLabNative
import Foundation

extension EditorModel {
    var adjustmentAnalogAvailable: Bool { Self.analogAvailabilityOverride ?? AnalogBridge.isAvailable }
    static var analogAvailabilityOverride: Bool?

    var adjustmentContext: MacEditorAdjustmentContext {
        let isRaster = RenderEngine.isRasterInput(file)
        return MacEditorAdjustmentContext(isRaw: !isRaster,
            defaultExposureMode: isRaster ? .sensor : Adjustments().exposureMode, neutralFilmID: "",
            analogAvailable: adjustmentAnalogAvailable,
            defaultCaptureSharpening: openBaselineCaptureSharpening,
            isX3f: RenderEngine.isX3fInput(file),
            isCameraRawHDR: sourceIsBayerHDR,
            defaultWaveletDenoise: openBaselineWaveletDenoise)
    }

    func isAdjustmentModified(_ scope: EditorResetScope) -> Bool {
        var snapshot = editState(settings: settings)
        if let draft = geometryDraft {
            snapshot.settings.geometry = draft.geometry.isIdentity ? nil : draft.geometry
            snapshot.settings.lensCorrection = draft.lens == LensCorrectionSettings() ? nil : draft.lens
        }
        return MacEditorAdjustmentRules.isModified(scope: scope, snapshot: snapshot, context: adjustmentContext)
    }

    func collapsedToolSummary(_ tool: EditorAdjustmentTool) -> String? {
        var snapshot = editState(settings: settings)
        if let draft = geometryDraft {
            snapshot.settings.geometry = draft.geometry.isIdentity ? nil : draft.geometry
            snapshot.settings.lensCorrection = draft.lens == LensCorrectionSettings() ? nil : draft.lens
        }
        return EditorAdjustmentRules.collapsedSummary(
            for: tool,
            snapshot: snapshot,
            context: adjustmentContext,
            activeFilmName: selectedFilm?.name
        )
    }

    func isRecordModified(_ record: MacPhotoEditRecord) -> Bool {
        guard let state = record.state else { return false }
        let recordURL = URL(fileURLWithPath: record.identity.path)
        let raw = !RenderEngine.isRasterInput(recordURL)
        let x3f = RenderEngine.isX3fInput(recordURL)
        let isCurrentFile = file?.resolvingSymlinksInPath().standardizedFileURL.path == record.identity.path
        let baselineCS = isCurrentFile
            ? openBaselineCaptureSharpening
            : Self.resolveOpenBaselineCaptureSharpening(
                url: recordURL,
                restored: state,
                candidate: state.settings,
                configuredDefault: configuredCaptureSharpeningDefault
            )
        let baselineWavelet = isCurrentFile
            ? openBaselineWaveletDenoise
            : Self.resolveOpenBaselineWaveletDenoise(url: recordURL, restored: state, candidate: state.settings)
        let cameraRawHDR = isCurrentFile ? sourceIsBayerHDR : (raw && !x3f && state.settings.proRAWDecodeVersion == nil)
        let context = MacEditorAdjustmentContext(isRaw: raw,
            defaultExposureMode: raw ? Adjustments().exposureMode : .sensor, neutralFilmID: "",
            analogAvailable: adjustmentAnalogAvailable,
            defaultCaptureSharpening: baselineCS,
            isX3f: x3f,
            isCameraRawHDR: cameraRawHDR,
            defaultWaveletDenoise: baselineWavelet)
        return MacEditorAdjustmentRules.isModified(scope: .all, snapshot: state, context: context)
    }

    func cancelProbe(for tool: EditorAdjustmentTool) {
        switch tool {
        case .hsl:
            cancelHSLTarget(); hslTargetEnabled = false
        case .toneCurve:
            cancelCurveTarget(); curveTargetEnabled = false; cancelAdjustmentInteraction()
        case .whiteBalance:
            cancelWBProbe(); wbEyedropperEnabled = false
        case .pointColor:
            cancelPointColorEyedropper()
        case .colorGrading:
            cancelAdjustmentInteraction()
        case .captureSharpening:
            setCaptureSharpeningMaskPreview(false)
        case .sharpening:
            setSharpenMaskPreview(false)
        default:
            break
        }
    }

    func cancelInactiveCanvasProbes() {
        if hslTargetEnabled && !isAdjustmentToolExpanded(.hsl) {
            cancelHSLTarget(); hslTargetEnabled = false
        }
        if curveTargetEnabled && !isAdjustmentToolExpanded(.toneCurve) {
            cancelCurveTarget(); curveTargetEnabled = false
        }
        if wbEyedropperEnabled && !isAdjustmentToolExpanded(.whiteBalance) {
            cancelWBProbe(); wbEyedropperEnabled = false
        }
        if pointColorEyedropperEnabled && !isAdjustmentToolExpanded(.pointColor) {
            cancelPointColorEyedropper()
        }
        if sharpenMaskPreviewActive && !isAdjustmentToolExpanded(.sharpening) {
            setSharpenMaskPreview(false)
        }
        if captureSharpeningMaskPreviewActive && !isAdjustmentToolExpanded(.captureSharpening) {
            setCaptureSharpeningMaskPreview(false)
        }
    }

    func normalizeAdjustmentNavigation() {
        var nav = adjustmentNavigation
        var expansion = inspectorExpansion
        if settings.isHDREditing {
            let wasLocal = localEditMode != .none || localGroupExpanded
            if wasLocal {
                localEditMode = .none
                localGroupExpanded = false
            }
            cancelMaskRangeEyedropper()
            clearMaskOverlayCache()
            if wasLocal && !quickPresetsVisible && geometryDraft == nil {
                _ = expansion.restoreFromModal(navigation: &nav, isHDREditing: true)
            }
        }
        expansion.normalize(navigation: &nav, isHDREditing: settings.isHDREditing)
        if inspectorExpansion != expansion { inspectorExpansion = expansion }
        if adjustmentNavigation != nav { adjustmentNavigation = nav }
        cancelInactiveCanvasProbes()
    }

    func promoteActiveAdjustmentTool(_ tool: EditorAdjustmentTool) {
        guard inspectorExpansionMode.allowsToolCoExpansion, !inModalInspectorMode, tool.group.isCoExpandable else { return }
        guard adjustmentNavigation.tool != tool || adjustmentNavigation.expandedGroup != tool.group else { return }
        adjustmentNavigation.expandedGroup = tool.group
        adjustmentNavigation.tool = tool
    }

    func revealLooksGroup() {
        guard !exporting, !importing else { return }
        if inspectorExpansionMode.allowsToolCoExpansion {
            if !isAdjustmentGroupExpanded(.looks) {
                selectAdjustmentGroup(.looks)
            } else if !settings.isHDREditing && !isAdjustmentToolExpanded(.film) && !isAdjustmentToolExpanded(.recipe) {
                selectAdjustmentTool(.film)
            }
            return
        }
        if geometryDraft != nil {
            selectAdjustmentGroup(.looks)
            return
        }
        if localEditMode != .none || localGroupExpanded {
            selectLocalEditMode(.none, restoreExpansion: false)
        }
        if quickPresetsVisible {
            closeQuickPresets(restoreExpansion: false)
        }
        if !isAdjustmentGroupExpanded(.looks) {
            selectAdjustmentGroup(.looks)
        } else {
            collapsedExclusiveTool = nil
        }
    }

    func selectAdjustmentGroup(_ group: EditorAdjustmentGroup) {
        guard group.isVisible(isHDREditing: settings.isHDREditing) else { return }
        if inspectorExpansionMode.allowsToolCoExpansion {
            selectAdjustmentGroupMulti(group)
            return
        }
        if localEditMode != .none || localGroupExpanded {
            selectLocalEditMode(.none, restoreExpansion: false)
            var target = adjustmentNavigation
            target.expandedGroup = nil
            target.selectGroup(group)
            navigateAdjustment(to: target)
            return
        }
        if group == .looks && !quickPresetsVisible && geometryDraft != nil {
            showQuickPresets(); return
        }
        if quickPresetsVisible { closeQuickPresets(restoreExpansion: false) }
        else if settings.isHDREditing && group != .looks { cancelQuickPreset() }
        var target = adjustmentNavigation
        target.selectGroup(group)
        if group == .detail && target.expandedGroup == .detail && target.tool == .captureSharpening && !showsCaptureSharpeningCard {
            target.tool = .denoise
        }
        navigateAdjustment(to: target)
    }

    private func selectAdjustmentGroupMulti(_ group: EditorAdjustmentGroup) {
        guard resetReturnTool == nil, resetConfirmation == nil else { return }
        if group == .geometry {
            let hadPriorModal = localEditMode != .none || localGroupExpanded || quickPresetsVisible
            if localEditMode != .none || localGroupExpanded {
                selectLocalEditMode(.none, restoreExpansion: false)
            }
            if quickPresetsVisible { closeQuickPresets(restoreExpansion: false) }
            if geometryDraft != nil {
                requestLeavingGeometryDraft { [weak self] in
                    guard let self else { return }
                    var nav = self.adjustmentNavigation
                    var expansion = self.inspectorExpansion
                    if expansion.restoreFromModal(navigation: &nav, isHDREditing: self.settings.isHDREditing) {
                        self.inspectorExpansion = expansion
                        self.adjustmentNavigation = nav
                    }
                    self.cancelInactiveCanvasProbes()
                }
                return
            }
            var target = adjustmentNavigation
            target.selectTool(.geometry)
            navigateAdjustment(to: target, restoreOnDraftAbort: hadPriorModal)
            return
        }
        if group == .looks && !quickPresetsVisible && geometryDraft != nil {
            showQuickPresets(); return
        }
        if geometryDraft != nil {
            if settings.isHDREditing && group != .looks { cancelQuickPreset() }
            if quickPresetsVisible { closeQuickPresets(restoreExpansion: false) }
            requestLeavingGeometryDraft { [weak self] in
                guard let self else { return }
                var nav = self.adjustmentNavigation
                var expansion = self.inspectorExpansion
                expansion.restoreFromModalAndEnsureGroup(group, navigation: &nav, isHDREditing: self.settings.isHDREditing)
                self.inspectorExpansion = expansion
                self.adjustmentNavigation = nav
                self.cancelInactiveCanvasProbes()
            }
            return
        }
        let wasModal = localEditMode != .none || localGroupExpanded || quickPresetsVisible
        if localEditMode != .none || localGroupExpanded {
            selectLocalEditMode(.none, restoreExpansion: false)
        }
        if quickPresetsVisible { closeQuickPresets(restoreExpansion: false) }
        else if settings.isHDREditing && group != .looks { cancelQuickPreset() }
        ParameterValueField.cancelPendingInputs()
        var nav = adjustmentNavigation
        var expansion = inspectorExpansion
        if wasModal {
            expansion.restoreFromModalAndEnsureGroup(group, navigation: &nav, isHDREditing: settings.isHDREditing)
            inspectorExpansion = expansion
            adjustmentNavigation = nav
            cancelInactiveCanvasProbes()
        } else {
            let closed = expansion.toggleGroup(group, navigation: &nav, isHDREditing: settings.isHDREditing)
            if group == .detail && expansion.expandedGroups.contains(.detail) && !showsCaptureSharpeningCard && expansion.expandedTools.contains(.captureSharpening) {
                expansion.expandedTools.remove(.captureSharpening)
                expansion.expandedTools.insert(.denoise)
                if nav.tool == .captureSharpening { nav.tool = .denoise }
            }
            inspectorExpansion = expansion
            adjustmentNavigation = nav
            for tool in closed { cancelProbe(for: tool) }
        }
    }

    func selectAdjustmentTool(_ tool: EditorAdjustmentTool) {
        guard tool.group.isVisible(isHDREditing: settings.isHDREditing) else { return }
        if inspectorExpansionMode.allowsToolCoExpansion && tool.group.isCoExpandable {
            guard resetReturnTool == nil, resetConfirmation == nil else { return }
            if [.exposure, .contrast].contains(tool) { macLightExposureExpanded = true }
            if [.highlights, .shadows, .whitePoint, .blackPoint].contains(tool) { macLightTonesExpanded = true }
            if geometryDraft != nil {
                requestLeavingGeometryDraft { [weak self] in
                    guard let self else { return }
                    var nav = self.adjustmentNavigation
                    var expansion = self.inspectorExpansion
                    expansion.restoreFromModalAndEnsureTool(tool, navigation: &nav, isHDREditing: self.settings.isHDREditing)
                    self.inspectorExpansion = expansion
                    self.adjustmentNavigation = nav
                    self.cancelInactiveCanvasProbes()
                }
                return
            }
            let wasModal = localEditMode != .none || localGroupExpanded || quickPresetsVisible
            if localEditMode != .none || localGroupExpanded {
                selectLocalEditMode(.none, restoreExpansion: false)
            }
            if quickPresetsVisible { closeQuickPresets(restoreExpansion: false) }
            else if settings.isHDREditing && tool.group != .looks { cancelQuickPreset() }
            ParameterValueField.cancelPendingInputs()
            var nav = adjustmentNavigation
            var expansion = inspectorExpansion
            if wasModal {
                expansion.restoreFromModalAndEnsureTool(tool, navigation: &nav, isHDREditing: settings.isHDREditing)
            } else {
                let previousTools = Set(expansion.expandedTools.filter { expansion.expandedGroups.contains($0.group) && $0.group != tool.group })
                expansion.ensureToolExpanded(tool, navigation: &nav, isHDREditing: settings.isHDREditing)
                if inspectorExpansionMode == .groupExclusive {
                    for hidden in previousTools { cancelProbe(for: hidden) }
                }
            }
            inspectorExpansion = expansion
            adjustmentNavigation = nav
            cancelInactiveCanvasProbes()
            return
        }
        guard localEditMode != .none || localGroupExpanded || quickPresetsVisible || tool != adjustmentNavigation.tool || adjustmentNavigation.expandedGroup == nil else { return }
        let hadPriorModal = localEditMode != .none || localGroupExpanded || quickPresetsVisible
        if localEditMode != .none || localGroupExpanded {
            selectLocalEditMode(.none, restoreExpansion: false)
        }
        if quickPresetsVisible { closeQuickPresets(restoreExpansion: false) }
        else if settings.isHDREditing && tool.group != .looks { cancelQuickPreset() }
        var target = adjustmentNavigation; target.selectTool(tool)
        navigateAdjustment(to: target, restoreOnDraftAbort: hadPriorModal)
    }

    func toggleAdjustmentTool(_ tool: EditorAdjustmentTool) {
        if tool.usesGeometryDraft {
            selectAdjustmentGeometryTab(tool == .lens ? .lens : .crop)
            return
        }
        if inspectorExpansionMode.allowsToolCoExpansion {
            guard tool.group.isVisible(isHDREditing: settings.isHDREditing),
                  resetReturnTool == nil, resetConfirmation == nil else { return }
            if inModalInspectorMode {
                selectAdjustmentTool(tool)
                return
            }
            ParameterValueField.cancelPendingInputs()
            var nav = adjustmentNavigation
            var expansion = inspectorExpansion
            let opened = expansion.toggleTool(tool, navigation: &nav, isHDREditing: settings.isHDREditing)
            inspectorExpansion = expansion
            adjustmentNavigation = nav
            if !opened { cancelProbe(for: tool) }
            else if inspectorExpansionMode == .groupExclusive { cancelInactiveCanvasProbes() }
            return
        }
        let open = adjustmentNavigation.tool == tool && collapsedExclusiveTool != tool
        if adjustmentNavigation.tool != tool {
            collapsedExclusiveTool = nil
            selectAdjustmentTool(tool)
        } else if open {
            cancelProbe(for: tool)
            ParameterValueField.cancelPendingInputs()
            collapsedExclusiveTool = tool
        } else {
            collapsedExclusiveTool = nil
        }
    }

    func selectAdjustmentGeometryTab(_ tab: MacGeometryTab) {
        let tool: EditorAdjustmentTool = tab == .lens ? .lens : .geometry
        let hadPriorModal = localEditMode != .none || localGroupExpanded || quickPresetsVisible
        if localEditMode != .none || localGroupExpanded {
            selectLocalEditMode(.none, restoreExpansion: false)
        }
        if quickPresetsVisible {
            closeQuickPresets(restoreExpansion: false)
        }
        if geometryDraft != nil && adjustmentNavigation.tool == tool {
            _ = selectGeometryDraftTab(tab)
            return
        }
        var target = adjustmentNavigation; target.selectTool(tool)
        navigateAdjustment(to: target, geometryTab: tab, restoreOnDraftAbort: hadPriorModal)
    }

    private func navigateAdjustment(
        to target: EditorAdjustmentNavigation,
        geometryTab: MacGeometryTab? = nil,
        restoreOnDraftAbort: Bool = false
    ) {
        cancelHSLTarget(); hslTargetEnabled = false
        cancelCurveTarget(); curveTargetEnabled = false
        cancelWBProbe(); wbEyedropperEnabled = false
        cancelPointColorEyedropper()
        cancelMaskRangeEyedropper()
        if target.expandedGroup == nil || target.tool != .captureSharpening {
            setCaptureSharpeningMaskPreview(false)
        }
        if hasActiveInteractiveCurveOrGrading { cancelAdjustmentInteraction() }
        ParameterValueField.cancelPendingInputs()
        guard resetReturnTool == nil, resetConfirmation == nil else {
            if restoreOnDraftAbort && !inModalInspectorMode {
                var nav = adjustmentNavigation
                var expansion = inspectorExpansion
                if expansion.restoreFromModal(navigation: &nav, isHDREditing: settings.isHDREditing) {
                    inspectorExpansion = expansion
                    adjustmentNavigation = nav
                }
            }
            return
        }
        let action = { [weak self] in
            guard let self else { return }
            if target.expandedGroup != nil && target.tool.usesGeometryDraft {
                guard self.beginGeometryDraft(tab: geometryTab ?? (target.tool == .lens ? .lens : .crop)) else {
                    if restoreOnDraftAbort && !self.inModalInspectorMode {
                        var nav = self.adjustmentNavigation
                        var expansion = self.inspectorExpansion
                        if expansion.restoreFromModal(navigation: &nav, isHDREditing: self.settings.isHDREditing) {
                            self.inspectorExpansion = expansion
                            self.adjustmentNavigation = nav
                        }
                    }
                    return
                }
            }
            self.collapsedExclusiveTool = nil
            self.adjustmentNavigation = target
        }
        if geometryDraft != nil { requestLeavingGeometryDraft(action) }
        else { action() }
    }
}
