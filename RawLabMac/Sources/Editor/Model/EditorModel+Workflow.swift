import RawLabKit
import RawLabNative
import AppKit
import ImageIO
import SwiftUI
import UniformTypeIdentifiers

typealias MacDCPOptionsPrompt = (URL, DCPCompilerError, @escaping (DCPImportOptions?) -> Void) -> Void
typealias MacXmpLookPrompt = (URL, XmpEnhancedProfileConversion, @escaping (Bool) -> Void) -> Void
typealias MacXmpParametricRoutePrompt = (URL, XmpInspectionResult, @escaping (Bool) -> Void) -> Void

extension EditorModel {
    func editState(settings: Adjustments) -> MacPhotoEditState {
        let filmID = selectedFilm.map { $0.managedID ?? "builtin:\($0.url.lastPathComponent)" } ?? selectedFilmID
        return MacPhotoEditState(settings: settings, filmID: filmID, masterRecipeID: settings.masterRecipeID)
    }

    func prepareReset(scope: EditorResetScope) -> ResetPreparation {
        guard let file, let identity = try? OriginalFileIdentity(file) else { return .blocked(.sourceUnavailable) }
        let isGeometry = scope.usesGeometryDraft
        if geometryDraft != nil && !isGeometry { return .blocked(.geometryDraftActive) }
        if isGeometry && geometryDraft == nil { return .blocked(.geometryDraftRequired) }
        if scope == .tool(.geometry) && geometryDraftTab == .lens || scope == .tool(.lens) && geometryDraftTab != .lens {
            return .blocked(.geometryDraftRequired)
        }
        guard invalidGeometryDraftInputs.isEmpty else { return .blocked(.invalidDraftInputs) }
        let context = MacEditorAdjustmentContext(isRaw: !RenderEngine.isRasterInput(file),
                                              defaultExposureMode: RenderEngine.isRasterInput(file) ? .sensor : Adjustments().exposureMode, neutralFilmID: "",
                                              analogAvailable: adjustmentAnalogAvailable)
        let original = editState(settings: settings)
        var snapshot = original
        if let draft = geometryDraft {
            if case .blocked(let reason) = MacEditorAdjustmentRules.prepareReset(scope: scope, snapshot: original, context: context) {
                return .blocked(.adjustment(reason))
            }
            snapshot.settings.geometry = draft.geometry.isIdentity ? nil : draft.geometry
            snapshot.settings.lensCorrection = draft.lens == LensCorrectionSettings() ? nil : draft.lens
        }
        switch MacEditorAdjustmentRules.prepareReset(scope: scope, snapshot: snapshot, context: context) {
        case .unchanged: return .unchanged
        case .blocked(let reason): return .blocked(.adjustment(reason))
        case .candidate(let candidate):
            return .prepared(PreparedReset(scope: scope, source: file, identity: identity, revision: editRevision,
                                           original: original, candidate: candidate,
                                           selectedFilmID: selectedFilmID, draft: geometryDraft))
        }
    }

    @discardableResult func commitReset(_ prepared: PreparedReset) -> Bool {
        guard file == prepared.source, editRevision == prepared.revision,
              (try? OriginalFileIdentity(prepared.source)) == prepared.identity,
              editState(settings: settings) == prepared.original,
              selectedFilmID == prepared.selectedFilmID, geometryDraft == prepared.draft,
              invalidGeometryDraftInputs.isEmpty else { return false }
        if var draft = prepared.draft {
            let previousPreview = draft.previewGeometry, previousLens = draft.lens
            draft.geometry = prepared.candidate.settings.geometrySettings
            draft.lens = prepared.candidate.settings.lensSettings
            guard draft != geometryDraft else { return true }
            geometryDraft = draft
            if draft.geometry != prepared.draft?.geometry { cropAspectPreset = .free; cropAspectSwapped = false }
            geometryDraftRevision &+= 1
            if previousPreview != draft.previewGeometry || previousLens != draft.lens {
                geometryDraftPreviewReady = false
                schedule()
            }
        } else {
            guard prepared.candidate != prepared.original else { return true }
            if [.all, .group(.detail), .tool(.denoise)].contains(prepared.scope) { resetAITask() }
            updatingMetadata = true
            settings = prepared.candidate.settings
            // 普通组保留 UI selection；存储 ID 可能是 builtin:<filename>。
            if prepared.candidate.filmID != prepared.original.filmID { selectedFilmID = "" }
            updatingMetadata = false
            edited()
            pendingAllResetRevision = prepared.scope == .all ? editRevision : nil
        }
        return true
    }

    /// 开源构建没有 Analog 引擎，前台不暴露物理柔光镜/胶片显影（数据保持原样）。
    var adjustmentAnalogAvailable: Bool { Self.analogAvailabilityOverride ?? AnalogBridge.isAvailable }
    /// 仅测试用：模拟“已注册 Analog 引擎”的宿主。
    static var analogAvailabilityOverride: Bool?

    var adjustmentContext: MacEditorAdjustmentContext {
        MacEditorAdjustmentContext(isRaw: !RenderEngine.isRasterInput(file),
            defaultExposureMode: RenderEngine.isRasterInput(file) ? .sensor : Adjustments().exposureMode, neutralFilmID: "",
            analogAvailable: adjustmentAnalogAvailable)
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
        let raw = !RenderEngine.isRasterInput(URL(fileURLWithPath: record.identity.path))
        let context = MacEditorAdjustmentContext(isRaw: raw,
            defaultExposureMode: raw ? Adjustments().exposureMode : .sensor, neutralFilmID: "",
            analogAvailable: adjustmentAnalogAvailable)
        return MacEditorAdjustmentRules.isModified(scope: .all, snapshot: state, context: context)
    }

    func invalidateEditedThumbnail(for url: URL) {
        let path = PhotoThumbnailCacheKey.canonicalPath(for: url)
        if let editStore {
            editStore.notifyEditedInvalidation(forPaths: [path])
        } else {
            _ = PhotoThumbnails.shared.invalidateEdited(atPath: path)
        }
    }

    func invalidateEditedThumbnails(forLookIDs lookIDs: Set<String>) {
        guard !lookIDs.isEmpty else { return }
        if let file, lookIDs.contains(selectedFilmID) {
            invalidateEditedThumbnail(for: file)
        }
        guard let editStore else { return }
        DispatchQueue.global(qos: .utility).async { [weak self, weak editStore] in
            guard let editStore else { return }
            let scan = editStore.scanPathsReferencingFilms(lookIDs)
            DispatchQueue.main.async {
                self?.applyFilmInvalidationScan(scan, forLookIDs: lookIDs, includeCurrentFile: false)
            }
        }
    }

    func applyFilmInvalidationScan(_ scan: MacEditPersistence.FilmReferenceScanResult,
                                   forLookIDs lookIDs: Set<String>,
                                   includeCurrentFile: Bool = true) {
        recordLookInvalidationDiagnostics(scan.diagnostics)
        var paths = scan.pathsToInvalidate
        if includeCurrentFile, let file, lookIDs.contains(selectedFilmID) {
            paths.insert(PhotoThumbnailCacheKey.canonicalPath(for: file))
        }
        if scan.registryUnreadable, let file, isRecordModified(committedEdit ?? MacPhotoEditRecord(identity: (try? OriginalFileIdentity(file)) ?? OriginalFileIdentity(path: file.path, size: 0, modified: .distantPast, fileNumber: 0), state: nil)) {
            paths.insert(PhotoThumbnailCacheKey.canonicalPath(for: file))
        }
        guard !paths.isEmpty else { return }
        if let editStore {
            editStore.notifyEditedInvalidation(forPaths: paths)
        } else {
            for path in paths { _ = PhotoThumbnails.shared.invalidateEdited(atPath: path) }
        }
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

    var canResetAllAdjustments: Bool {
        file != nil && !busy && !exporting && !lookLibraryBusy && !geometryDraftDeparturePending &&
            !isAgentTakeoverLocked &&
            resetConfirmation == nil && resetReturnTool == nil && adjustmentSheet == nil &&
            (isAdjustmentModified(.all) || geometryDraftHasChanges)
    }

    var canAutoExposure: Bool {
        file != nil && result != nil && !importing && !autoExposing && !exporting &&
            !aiState.isRunning && !isAgentTakeoverLocked && geometryDraft == nil && adjustmentSheet == nil
    }

    func requestAdjustmentReset(_ scope: EditorResetScope) {
        cancelHSLTarget()
        cancelCurveTarget()
        cancelWBProbe()
        cancelPointColorEyedropper()
        cancelMaskRangeEyedropper()
        ParameterValueField.cancelPendingInputs()
        guard !busy, !exporting, !lookLibraryBusy, resetConfirmation == nil, resetReturnTool == nil else { return }
        if scope == .all, geometryDraft != nil {
            if !geometryDraftHasChanges && !isAdjustmentModified(.all) { return }
            resetReturnTool = adjustmentNavigation.tool
            resetReturnGeometryTab = geometryDraftTab
            resetSource = file
            requestLeavingGeometryDraft({ [weak self] in self?.prepareAdjustmentReset(scope) }, onStay: { [weak self] in
                self?.resetReturnTool = nil; self?.resetReturnGeometryTab = nil; self?.resetSource = nil
            })
        } else { prepareAdjustmentReset(scope) }
    }

    private func prepareAdjustmentReset(_ scope: EditorResetScope) {
        switch prepareReset(scope: scope) {
        case .unchanged:
            if [.all, .group(.detail), .tool(.denoise)].contains(scope) {
                let wasPreparing = aiManuallyRequested
                resetAITask()
                if wasPreparing { schedule() }
            }
            resumeResetToolIfReady()
        case .blocked(let reason): resetBlockedMessage = resetMessage(reason); resumeResetToolIfReady()
        case .prepared(let prepared):
            let needsConfirmation: Bool
            switch scope {
            case .all, .group, .hslAll, .allGrading, .tool(.hsl), .tool(.colorGrading): needsConfirmation = true
            case .tool(.film), .tool(.recipe): needsConfirmation = !resetConversions(prepared).isEmpty
            default: needsConfirmation = false
            }
            if needsConfirmation { resetConfirmationScope = scope; resetConfirmation = prepared }
            else if !commitReset(prepared) { resetBlockedMessage = L10n.text("照片或调整已变化，请重新确认重置。") }
        }
    }

    func finishAdjustmentReset(confirm: Bool) {
        let candidate = resetConfirmation
        resetConfirmation = nil; resetConfirmationScope = nil
        if confirm, let candidate, !commitReset(candidate) {
            resetBlockedMessage = L10n.text("照片或调整已变化，请重新确认重置。")
        }
        resumeResetToolIfReady()
    }

    func resumeResetToolIfReady() {
        guard resetConfirmation == nil, let tool = resetReturnTool else { return }
        guard file == resetSource else { resetReturnTool = nil; resetReturnGeometryTab = nil; resetSource = nil; return }
        guard !busy, pendingGeometryPresentation == nil else { return }
        if tool.usesGeometryDraft {
            guard beginGeometryDraft(tab: resetReturnGeometryTab ?? (tool == .lens ? .lens : .crop)) else { return }
        }
        adjustmentNavigation.selectTool(tool)
        normalizeAdjustmentNavigation()
        resetReturnTool = nil; resetReturnGeometryTab = nil; resetSource = nil
    }

    func resetConversions(_ prepared: PreparedReset) -> [String] {
        let before = prepared.original.settings, after = prepared.candidate.settings
        guard before.masterRecipeID != nil, after.masterRecipeID == nil else { return [] }
        var changes = [String]()
        for parameter in [AdjustmentParameter.exposure, .contrast, .highlights, .shadows, .saturation, .temperature, .tint,
                          .blackPoint, .whitePoint, .vibrance, .clarity, .dehaze] {
            if before[keyPath: parameter.spec.keyPath] != after[keyPath: parameter.spec.keyPath] { changes.append(parameter.spec.title) }
        }
        if before.whiteBalanceMode != after.whiteBalanceMode { changes.append(L10n.text("白平衡")) }
        if before.hslSettings != after.hslSettings { changes.append("HSL") }
        if before.toneCurve != after.toneCurve || before.curveSettings != after.curveSettings { changes.append(L10n.text("曲线")) }
        if before.gradingSettings != after.gradingSettings { changes.append(L10n.text("颜色分级")) }
        return changes
    }

    private func resetMessage(_ reason: ResetBlockedReason) -> String {
        switch reason {
        case .adjustment(.missingAsShotWhiteBalance): return L10n.text("缺少拍摄时白平衡数据，无法保留配方效果。")
        case .adjustment(.unrepresentableRecipe): return L10n.text("现有参数范围无法保留配方的全部效果。你可以取消，或另行确认重置全部调整。")
        case .adjustment(.invalidSnapshot("masterRecipe")), .adjustment(.invalidSnapshot("masterRecipeID")):
            return L10n.text("当前配方不可用，无法安全重置外观。")
        case .geometryDraftActive, .geometryDraftRequired, .invalidDraftInputs: return L10n.text("预览尚未就绪，请稍后重试。")
        default: return L10n.text("当前照片或调整记录无效，无法安全重置。")
        }
    }

    func selectMasterRecipe(_ recipe: MasterRecipe?) {
        guard geometryDraft == nil,!settings.isHDREditing else { return }
        guard recipe != nil || settings.masterRecipeID != nil else { return }
        updatingMetadata = true
        if let recipe {
            settings.applyMasterRecipe(recipe)
            selectedFilmID = ""
        } else {
            guard settings.clearMasterRecipe(isRaw: adjustmentContext.isRaw) else {
                updatingMetadata = false
                resetBlockedMessage = L10n.text("现有参数范围无法保留配方的全部效果。你可以取消，或另行确认重置全部调整。")
                return
            }
        }
        updatingMetadata = false
        edited()
    }

    var readableLookBrowserIDs: Set<String> {
        Set(filmChoices.filter { FileManager.default.isReadableFile(atPath: $0.url.path) }.map(\.browserID))
    }

    func recordSavedLookChange(from previous: MacPhotoEditState?, to saved: MacPhotoEditState) {
        guard saved.settings.masterRecipeID == nil, saved.filmID != previous?.filmID else { return }
        recentLooks.record(saved.filmID ?? "", available: readableLookBrowserIDs)
        // 最近使用是界面偏好；偏好写入失败不能把已保存的照片报告为失败。
        try? recentLooks.save(to: recentLooksURL)
    }

    func pruneRecentLooks() {
        recentLooks.prune(available: readableLookBrowserIDs)
        try? recentLooks.save(to: recentLooksURL)
    }

    func selectFilm(_ id: String) {
        guard !settings.isHDREditing,(id != selectedFilmID || settings.masterRecipeID != nil),
              id.isEmpty || filmChoices.contains(where: { $0.id == id }) else { return }
        selectedFilmID = id
        guard selectedFilmID == id, settings.masterRecipeID == nil else { return }
        onUsage(.filmSelected(id.isEmpty ? .none : selectedFilm?.managedID == nil ? .builtIn : .custom))
    }

    func edited() {
        editRevision = UUID()
        guard file != nil else { return }
        synchronizeAI()
        dirty = true
        saveStatusKey = ""
        saveWork?.cancel()
        saveWork = nil
        if !scheduler.interacting {
            // 同一个原生事件的联动 setter 合为一次；拖动由 begin/end 明确提交。
            let work = DispatchWorkItem { [weak self] in
                self?.saveWork = nil
                _ = self?.saveEditsAsync()
            }
            saveWork = work
            DispatchQueue.main.async(execute: work)
        }
        schedule()
    }

    @discardableResult func saveEditsAsync() -> Bool {
        saveWork?.cancel()
        saveWork = nil
        guard file != nil, dirty else { return true }
        let clearsMigration = pendingAllResetRevision == editRevision
        guard !scheduler.interacting,
              commitAdjustmentAsync(editState(settings: settings), clearsProcessingMigration: clearsMigration) else { return false }
        dirty = false
        return true
    }

    @discardableResult func saveEdits() -> Bool {
        saveWork?.cancel()
        saveWork = nil
        let flushedOK = editStore?.flushPendingCommits() ?? true
        guard flushedOK else { return false }
        guard file != nil else { return true }
        guard dirty else { return true }
        let clearsMigration = pendingAllResetRevision == editRevision
        guard !scheduler.interacting,
              commitAdjustment(editState(settings: settings), clearsProcessingMigration: clearsMigration) else { return false }
        dirty = false
        return true
    }

    func clearSaveStatusLater() {
        let message = saveStatusKey
        DispatchQueue.main.asyncAfter(deadline: .now() + 3) { [weak self] in
            if self?.saveStatusKey == message { self?.saveStatusKey = "" }
        }
    }

    @discardableResult func applyCurrentSettings(to urls: [URL]) throws -> Int {
        guard file != nil, !exporting, !aiState.isRunning, !lookLibraryBusy, !missingFilm, !missingMasterRecipe, geometryDraft == nil else {
            throw RenderError.failed(L10n.text("当前照片的设置尚不可用。"))
        }
        let sourcePath = file!.resolvingSymlinksInPath().standardizedFileURL.path
        let targets = Array(Set(urls.map { $0.resolvingSymlinksInPath().standardizedFileURL })).filter { $0.path != sourcePath }
        guard !targets.isEmpty else { return 0 }
        guard saveEdits(), let file else { throw AdjustmentTransferError.draftRequiresPreflight }
        let payload = try MacAdjustmentTransfer.capture(scope: .standard(isHDR: settings.isHDREditing), snapshot: editState(settings: settings),
            context: adjustmentTransferContext(for: file))
        let operation = try prepareAdjustmentPaste(payload: payload, targets: targets, excludingSource: sourcePath)
        applyAdjustmentPaste(operation)
        if let failure = adjustmentOutcomes.first(where: { [.blocked, .failed, .conflict].contains($0.status) }) {
            throw failure.error ?? AdjustmentTransferError.incompatible("target")
        }
        let count = adjustmentOutcomes.filter { $0.status == .applied || $0.status == .unchanged }.count
        statusState = .applied(count)
        return count
    }

    func confirmApplySettings(to url: URL, directory: Bool) {
        guard canApplySettings, adjustmentSheet == nil, let file else { return }
        do {
            let targets = directory ? try DirectoryContents.read(url).photos : [url]
            try presentApplySettings(to: targets, sourceFile: file)
        } catch { self.error = error.localizedDescription }
    }

    func confirmApplySettings(to urls: [URL]) {
        guard canApplySettings, adjustmentSheet == nil, let file else { return }
        do {
            try presentApplySettings(to: urls, sourceFile: file)
        } catch { self.error = error.localizedDescription }
    }

    private func presentApplySettings(to rawTargets: [URL], sourceFile: URL) throws {
        let sourcePath = sourceFile.resolvingSymlinksInPath().standardizedFileURL.path
        let targets = rawTargets.filter { $0.resolvingSymlinksInPath().standardizedFileURL.path != sourcePath }
        guard !targets.isEmpty else { throw RenderError.failed(L10n.text("没有可处理目标，请重新选择照片。")) }
        guard ParameterValueField.resolvePendingInputs(), saveEdits() else { return }
        adjustmentSheetPayload = try MacAdjustmentTransfer.capture(scope: .standard(isHDR: settings.isHDREditing),
            snapshot: editState(settings: settings), context: adjustmentTransferContext(for: sourceFile))
        adjustmentSheetTargets = targets
        adjustmentSheetExcludedSource = sourcePath
        pendingAdjustmentHistory = nil
        adjustmentSheetInCollection = false; adjustmentSheet = .paste
    }

    func prepareBatch() -> Bool {
        guard canExport, let file else { return false }
        if batch?.validating == true || batch?.previewing == true { return true }
        if let batch, batch.job.started && batch.job.succeededCount < batch.job.selectedCount {
            let alert = NSAlert()
            alert.messageText = L10n.text("上次批量任务尚未完成")
            alert.informativeText = L10n.text("继续查看上次任务，或保留已导出文件并新建任务。")
            alert.addButton(withTitle: L10n.text("查看任务")); alert.addButton(withTitle: L10n.text("新建任务"))
            if alert.runModal() == .alertFirstButtonReturn { return true }
        }
        var quarantined: Error?
        do {
            if let batch {
                try batchJournal.discard(batch.job)
                quarantined = batchJournal.consumeQuarantinedError()
            }
            let lookURL = settings.isHDREditing ? nil : (settings.masterRecipe?.lutURL(forSettingsVersion: settings.recipeSettingsVersion) ?? selectedFilm?.url)
            let lookName = settings.masterRecipe?.title ?? selectedFilm?.name ?? "中性"
            var job = MacBatchExportJob(source: file, settings: settings, look: nil, lookName: lookName)
            if settings.isHDREditing { job.format = .hdrJPEG }
            job.longEdge = exportLongEdge
            let copiedLook = try batchJournal.snapshotLook(lookURL, jobID: job.id, contentIdentifier: lookURL.map { try MacBatchFrozenSettings.checksum($0) })
            job.look = copiedLook
            do {
                try batchJournal.save(job)
                quarantined = batchJournal.consumeQuarantinedError() ?? quarantined
            } catch {
                quarantined = batchJournal.consumeQuarantinedError() ?? quarantined
                if let copiedLook { try? FileManager.default.removeItem(at: copiedLook) }
                throw error
            }
            if let quarantined {
                self.error = L10n.format("无法读取上次批量任务：%@", String(describing: quarantined.localizedDescription))
            }
            attachBatch(job)
            return true
        } catch {
            if let quarantined {
                self.error = L10n.format("无法读取上次批量任务：%@", String(describing: quarantined.localizedDescription)) + "\n" + error.localizedDescription
            } else {
                self.error = error.localizedDescription
            }
            return false
        }
    }

    func attachBatch(_ job: MacBatchExportJob) {
        let preparer=job.settings.isHDREditing ? editStore.map { MacHDRBatchPreparation(source:job.source,settings:job.settings,store:$0,films:filmChoices,probeHDRSource:probeHDRSource) } : nil
        let x3fResolver = editStore.map {
            MacBatchExportJob.x3fModeResolver(store: $0, defaultMode: RenderEngine.x3fDefaultMode(for:))
        } ?? MacBatchExportJob.x3fModeResolver(directory: editDirectory, defaultMode: RenderEngine.x3fDefaultMode(for:))
        let model = BatchExportModel(job: job, journal: batchJournal, hdrPreparation: preparer, gpuMode: desiredEngineGPUMode, probeHDRSource: probeHDRSource, resolveX3fMode: x3fResolver, aiModelAccessTracker: aiModelAccessTracker, onUsage: onUsage)
        model.sourceEditingGeometry = geometryDraft != nil
        model.onActivity = { [weak self] active in self?.exporting = active }
        model.onDiscard = { [weak self] in self?.batch = nil }
        model.onQuarantineOnDiscard = { [weak self] message in self?.error = message }
        batch = model
    }

    func openPanel() {
        guard !exporting, !isAgentTakeoverLocked else { return }
        ParameterValueField.cancelPendingInputs()
        let panel = NSOpenPanel()
        panel.canChooseDirectories = false; panel.allowsMultipleSelection = false
        panel.title = L10n.text("打开照片")
        panel.allowedContentTypes = DirectoryContents.supportedExtensions.compactMap { UTType(filenameExtension: $0) }
        if panel.runModal() == .OK, let url = panel.url { open(url) }
    }
    func open(_ url: URL) {
        let url = (try? MacBatchExportItem.resourceKey(url)).flatMap { batchSelectionPhotos[$0]?.url } ?? url
        guard !exporting, !isAgentTakeoverLocked else { return }
        cancelQuickPreset()
        pendingOpenID=UUID(); importing=false
        cancelHSLTarget()
        cancelCurveTarget()
        if file == url && result != nil, acceptedOriginalSource == referenceSource(url) { return }
        ParameterValueField.cancelPendingInputs()
        if geometryDraft != nil {
            requestLeavingGeometryDraft { [weak self] in self?.open(url) }
            return
        }
        if hasActiveInteractiveCurveOrGrading { cancelAdjustmentInteraction() }
        if scheduler.interacting { setInteracting(false) }
        AnalogBridge.trimMemory()
        guard saveEdits() else { return }
        let session: AdjustmentTransferSession
        do {
            session = try requireAdjustmentSession()
        } catch {
            saveError = L10n.format("无法恢复调整：%@", String(describing: error.localizedDescription))
            return
        }
        var restoredRecord: MacPhotoEditRecord
        do {
            let openRepair = try editStore!.repairLegacyNormalX3fOnOpen(for: url)
            restoredRecord = openRepair.record
            if let writeError = openRepair.writeError {
                DiagnosticCenter.appErrorDiagnostics.record(
                    writeError as NSError,
                    operation: .editPersistence,
                    stage: "repairLegacyNormalX3fOnOpen"
                )
            }
            if openRepair.repaired {
                session.rememberExternalSave(restoredRecord)
            }
        } catch let unusable as UnusableEditRecordError {
            guard let cleared = recoverUnusableRecordOnOpen(url, message: unusable.localizedDescription, session: session) else {
                return
            }
            restoredRecord = cleared
        } catch {
            saveError = L10n.format("无法恢复调整：%@", String(describing: error.localizedDescription))
            return
        }
        let info: HDRSourceInfo?
        var sdrFallback = false
        var openContext: [String: String] = [:]
        if let ext = ErrorDiagnostics.fileNameExtension(url) { openContext["extension"] = ext }
        DiagnosticCenter.recordBreadcrumb(category: "import", stage: "openStart", message: "Opening photo", context: openContext)
        do { info=try probeHDRSource(url, { sdrFallback = true }) }
        catch {
            DiagnosticCenter.appErrorDiagnostics.record(error as NSError, operation: .photoImport, stage: "probeHDR", context: openContext)
            clearReferenceView(evictCache: true)
            self.error=error.localizedDescription; return
        }
        var candidate: Adjustments
        do { candidate = try restoredRecord.state?.settings ?? RenderEngine.defaultSettings(for: url, sourceIsHDR: info != nil) }
        catch {
            DiagnosticCenter.appErrorDiagnostics.record(error as NSError, operation: .photoImport, stage: "defaultSettings", context: openContext)
            clearReferenceView(evictCache: true)
            self.error=error.localizedDescription; return
        }
        if sdrFallback { candidate.hdr?.mode = .sdr }
        // SDR RAW 打开时不在主线程同步做 LibRaw open_file / CIRAWFilter 探测，改在首帧后台渲染并行完成；
        // 仅已保存 HDR 编辑态时同步探测以校验 ProRAW 解码版本与进入 HDR 打开分支。
        var cameraHDR = (info == nil && candidate.isHDREditing) ? try? probeCameraRAWSource(url, candidate.processing.core) : nil
        guard !candidate.isHDREditing || info != nil || cameraHDR != nil else {
            clearReferenceView(evictCache: true)
            self.error=L10n.text("此照片没有可编辑的 HDR 增益图。")
            return
        }
        if restoredRecord.state != nil, candidate.isHDREditing, let hdrSource = info ?? cameraHDR {
            do {
                try hdrSource.validateEditDecodeVersion(candidate.proRAWDecodeVersion)
            } catch HDRSettings.ModeError.invalidSettings {
                let message = HDRSettings.ModeError.invalidSettings.localizedDescription
                guard let cleared = recoverUnusableRecordOnOpen(url, message: message, session: session) else {
                    clearReferenceView(evictCache: true)
                    return
                }
                restoredRecord = cleared
                do { candidate = try RenderEngine.defaultSettings(for: url, sourceIsHDR: info != nil) }
                catch { clearReferenceView(evictCache: true); self.error = error.localizedDescription; return }
                if sdrFallback { candidate.hdr?.mode = .sdr }
                cameraHDR = (info == nil && candidate.isHDREditing) ? try? probeCameraRAWSource(url, candidate.processing.core) : nil
            } catch {
                clearReferenceView(evictCache: true)
                self.error = error.localizedDescription
                return
            }
        }
        let opening=UUID(); pendingOpenID=opening
        if candidate.isHDREditing && candidate.hdrCameraAIEnabled {
            activateOpen(url, record: restoredRecord, settings: candidate, isHDR: info != nil, cameraHDR: cameraHDR)
            return
        }
        if info != nil || candidate.isHDREditing {
            importing=true
            let snapshot=candidate
            let hdrEdge = snapshot.isHDREditing ? previewLongEdge : nil
            let hdrSource = hdrEdge.map { _ in MacReferenceSource(url, raster: RenderEngine.isRasterInput(url),
                                                               hdrFingerprint: info?.fingerprint) }
            let storedLook=restoredRecord.state?.filmID ?? ""
            let look=snapshot.masterRecipe?.lutURL(forSettingsVersion: snapshot.recipeSettingsVersion) ?? films.first(where:{ $0.id==storedLook || "builtin:\($0.url.lastPathComponent)"==storedLook })?.url
            let gpuMode = desiredEngineGPUMode
            queue.async { [weak self] in
                guard let self else { return }
                do {
                    let engine=try RenderEngine(gpuMode: gpuMode)
                    let neutralSettings = snapshot.neutralGeometrySettings
                    let neutral=try engine.render(url,settings:neutralSettings,lut:nil,edge:hdrEdge ?? 2000)
                    var preview = snapshot
                    if snapshot.isHDREditing { preview.hdr = snapshot.hdr?.previewSettings() }
                    let result=try engine.render(url,settings:preview,lut:look,edge:hdrEdge ?? 2000)
                    if let hdrSource, let hdrEdge, let neutral, neutral.hdr != nil {
                        self.geometryReferenceCache = (MacNeutralReferenceKey(source: hdrSource, settings: neutralSettings, edge: hdrEdge), neutral)
                    }
                    DispatchQueue.main.async {
                        guard self.pendingOpenID==opening else { return }
                        self.importing=false
                        self.activateOpen(url,record:restoredRecord,settings:snapshot,isHDR:info != nil,cameraHDR:cameraHDR,
                                          neutral:neutral,result:result,hdrEdge:hdrEdge,hdrSource:hdrSource)
                    }
                } catch {
                    DispatchQueue.main.async {
                        guard self.pendingOpenID==opening else { return }
                        self.importing=false
                        self.clearReferenceView(evictCache: true)
                        self.error=error.localizedDescription
                    }
                }
            }
            return
        }
        importing=false
        activateOpen(url,record:restoredRecord,settings:candidate,isHDR:false,cameraHDR:cameraHDR,sdrFallback:sdrFallback)
    }

    private func recoverUnusableRecordOnOpen(_ url: URL, message: String, session: AdjustmentTransferSession) -> MacPhotoEditRecord? {
        let formatted = L10n.format("无法恢复调整：%@", message)
        let confirmed: Bool
        if let prompt = confirmUnusableRecordReset {
            confirmed = prompt(url, formatted)
        } else if let app = NSApp, app.windows.contains(where: \.isVisible) {
            let alert = NSAlert()
            alert.alertStyle = .warning
            alert.messageText = L10n.text("重置全部调整？")
            alert.informativeText = "\(formatted)\n\n\(L10n.text("恢复当前照片的全部调整，不改写原始照片。"))"
            let resetButton = alert.addButton(withTitle: L10n.text("重置全部调整"))
            if #available(macOS 11.0, *) { resetButton.hasDestructiveAction = true }
            alert.addButton(withTitle: L10n.text("取消"))
            confirmed = alert.runModal() == .alertFirstButtonReturn
        } else {
            confirmed = false
        }
        guard confirmed else {
            saveError = formatted
            return nil
        }
        do {
            let cleared = try session.resetToUnmodified(url)
            saveError = nil
            adjustmentHistoryRevision &+= 1
            return cleared
        } catch {
            saveError = L10n.format("无法恢复调整：%@", String(describing: error.localizedDescription))
            return nil
        }
    }

    private func activateOpen(_ url: URL,record restoredRecord: MacPhotoEditRecord,settings candidate: Adjustments,
                              isHDR: Bool,cameraHDR: HDRSourceInfo?,neutral stagedNeutral: RenderedImage? = nil,result stagedResult: RenderedImage? = nil,
                              hdrEdge: Int? = nil,hdrSource: MacReferenceSource? = nil,sdrFallback: Bool = false) {
        RenderEngine.warmDefaultLensDatabase()
        resetAITask()
        cancelViewportResize()
        clearMasterRecipePreviews()
        committedEdit = restoredRecord
        let restored = restoredRecord.state
        editRevision = UUID()
        scheduler.setInteracting(false)
        sourceRevision = UUID()
        file = url; sourceIsHDR=isHDR; rawHDRSource=cameraHDR; neutral=stagedNeutral; result=stagedResult
        rawSourceSupportsDetail = stagedResult?.supportsRawDetail ?? (candidate.isHDREditing ? cameraHDR?.supportsRawDetail : nil)
        if let cameraHDR {
            probedCameraRAWCache = (referenceSource(url), candidate.processing.core, cameraHDR)
        } else {
            probedCameraRAWCache = nil
        }
        pendingSDRFallbackNotice = sdrFallback
        sourceUsesSDRFallback = sdrFallback
        error=nil; previewOutdated=false; statusState = .none
        pendingImportEvent = true
        updatingMetadata = true
        settings = candidate
        if let masterRecipeID = restored?.masterRecipeID {
            settings.masterRecipeID = masterRecipeID
        }
        let filmID = restored?.filmID ?? ""
        if settings.masterRecipeID != nil {
            selectedFilmID = ""
        } else {
            selectedFilmID = films.first(where: { $0.id == filmID || "builtin:\($0.url.lastPathComponent)" == filmID })?.id ?? filmID
        }
        updatingMetadata = false
        normalizeAdjustmentNavigation()
        dirty = false
        saveStatusKey = restored == nil ? "" : "已恢复上次调整"
        processingMigrationReceipt = try? editStore?.processingMigration(for: url)
        clearSaveStatusLater()
        if let stagedResult {
            clearOpeningPreview()
            invalidateScheduledRenders()
            acceptedOriginalSource=referenceSource(url)
            if let hdrEdge, let hdrSource, hdrSource == acceptedOriginalSource, let stagedNeutral,
               stagedResult.hdr != nil {
                let work = renderWork(file: url, preview: settings, edge: hdrEdge, pass: .exact, verifiedSource: hdrSource)
                exactPreviewCache.useScope(work.previewScope)
                exactPreviewCache.store(neutral: stagedNeutral, result: stagedResult, for: work)
            }
            if isRecordModified(restoredRecord), restoredRecord.state == editState(settings: settings),
               settings.hdr?.missingResourceMessage == nil {
                completedEditPreview = (restoredRecord, stagedResult.image)
            }
            statusState = .preview(stagedResult.image.width,stagedResult.image.height,original:false)
            pendingImportEvent=false; onUsage(.photoImported)
            if settings.isHDREditing {
                if inspectorExpansionMode.allowsToolCoExpansion {
                    var nav = adjustmentNavigation
                    var expansion = inspectorExpansion
                    expansion.ensureToolExpanded(.exposure, navigation: &nav, isHDREditing: true)
                    inspectorExpansion = expansion
                    adjustmentNavigation = nav
                } else {
                    adjustmentNavigation.selectTool(.exposure)
                }
            }
        } else {
            seedOpeningPreviewIfEligible(for: url, candidate: settings)
            schedule(immediate: true)
        }
        if settings.isHDREditing { error = settings.hdr?.missingResourceMessage }
        reloadEditSnapshots()
        startProcessingMigrationIfNeeded()
    }

    static func extractOpeningPreview(for url: URL, maxPixelSize: Int = 1600) -> CGImage? {
        let raster = RenderEngine.isRasterInput(url)
        let options: [CFString: Any] = [
            kCGImageSourceCreateThumbnailFromImageIfAbsent: raster,
            kCGImageSourceCreateThumbnailFromImageAlways: raster,
            kCGImageSourceCreateThumbnailWithTransform: true,
            kCGImageSourceThumbnailMaxPixelSize: maxPixelSize,
            kCGImageSourceShouldCache: false
        ]
        let sourceOptions: [CFString: Any] = [kCGImageSourceShouldCache: false]
        if let source = CGImageSourceCreateWithURL(url as CFURL, sourceOptions as CFDictionary),
           let thumb = CGImageSourceCreateThumbnailAtIndex(source, 0, options as CFDictionary) {
            return thumb
        }
        if RenderEngine.isX3fInput(url) {
            return X3FEmbeddedPreview.createThumbnail(at: url, maxPixelSize: maxPixelSize)
        }
        return nil
    }

    private func seedOpeningPreviewIfEligible(for url: URL, candidate: Adjustments) {
        guard !candidate.isHDREditing && candidate.geometrySettings.isIdentity else {
            clearOpeningPreview()
            return
        }
        let hasVisualAdjustments = MacEditorAdjustmentRules.isModified(
            scope: .all,
            snapshot: editState(settings: candidate),
            context: adjustmentContext
        )
        let seeded = PhotoThumbnails.shared.cachedPreview(for: url, allowUnedited: !hasVisualAdjustments)
        openingPreview = seeded?.image
        openingPreviewTask?.cancel()
        openingPreviewTask = nil
        guard !hasVisualAdjustments, seeded?.isEdited != true else { return }

        let expectedRevision = sourceRevision
        openingPreviewTask = Task.detached(priority: .userInitiated) { [weak self] in
            guard !Task.isCancelled,
                  let image = EditorModel.extractOpeningPreview(for: url),
                  !Task.isCancelled else { return }
            DispatchQueue.main.async { [weak self] in
                guard let self,
                      self.sourceRevision == expectedRevision,
                      self.result == nil,
                      self.error == nil,
                      !self.aiState.isRunning,
                      !self.aiRequiresExplicitRetry else { return }
                if let existing = self.openingPreview,
                   max(image.width, image.height) <= max(existing.width, existing.height) {
                    return
                }
                self.openingPreview = image
            }
        }
    }
    func autoExposure() {
        guard let file, result != nil, !importing, !autoExposing, !exporting, geometryDraft == nil else { return }
        let snapshot = settings, revision = editRevision
        let source = sourceRevision, opening = pendingOpenID
        let gpuMode = desiredEngineGPUMode
        autoExposing = true
        queue.async { [weak self] in
            let result = Result { try RenderEngine(gpuMode: gpuMode).autoExposure(file, settings: snapshot) }
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                self.autoExposing = false
                guard self.file == file, self.sourceRevision == source, self.pendingOpenID == opening,
                      self.editRevision == revision, self.settings == snapshot else { return }
                switch result {
                case .success(let ev): self.settings.set(.exposure, to: ev)
                case .failure(let error): self.error = error.localizedDescription
                }
            }
        }
    }

    func chooseLookImport() {
        importLUT()
    }

    func switchToNeutralLook() {
        guard !settings.isHDREditing, (missingFilm || missingMasterRecipe), !exporting, !importing, !lookLibraryBusy else { return }
        ParameterValueField.cancelPendingInputs()
        if geometryDraft == nil, case .prepared(let prepared) = prepareReset(scope: .tool(.film)), commitReset(prepared) {
            schedule(forceExact: true)
            return
        }
        var next = settings
        if next.masterRecipeID != nil {
            if !next.clearMasterRecipe(isRaw: adjustmentContext.isRaw) {
                next.masterRecipeID = nil
                next.masterRecipeSettingsVersion = 3
            }
        }
        next.lutID = nil
        updatingMetadata = true
        settings = next
        selectedFilmID = ""
        updatingMetadata = false
        edited()
        schedule(forceExact: true)
    }

    func importLUT() {
        guard !lookLibraryBusy, !exporting, geometryDraft == nil else { return }
        let panel = NSOpenPanel()
        panel.title = L10n.text("导入外观")
        panel.allowedContentTypes = ["cube", "vlt", "rlook", "dcp", "xmp"].map { UTType(filenameExtension: $0) ?? .data }
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = true
        if panel.runModal() == .OK {
            importLooks(panel.urls, dcpOptionsPrompt: dcpOptionsPrompt())
        }
    }

    func importLook(_ url: URL) {
        importLooks([url], dcpOptionsPrompt: dcpOptionsPrompt())
    }

    func importLooks(
        _ urls: [URL],
        dcpOptionsPrompt: MacDCPOptionsPrompt? = nil,
        xmpLookPrompt: MacXmpLookPrompt? = nil,
        xmpParametricRoutePrompt: MacXmpParametricRoutePrompt? = nil
    ) {
        guard !urls.isEmpty else { return }
        let previewPhoto = file.map { LUTPreviewSource(localURL: $0) }
        let resolveXmpLookPrompt = xmpLookPrompt ?? defaultXmpLookPrompt()
        let resolveXmpParametricPrompt = xmpParametricRoutePrompt ?? defaultXmpParametricRoutePrompt()
        var routedPresetDraft: XmpPresetImportDraft?
        changeLookLibrary { library in
            var selectedID: String?
            var imported = 0
            var failures: [String] = []
            lookURL: for url in urls {
                do {
                    let access = url.startAccessingSecurityScopedResource()
                    defer { if access { url.stopAccessingSecurityScopedResource() } }
                    if url.pathExtension.lowercased() == "xmp" {
                        let backend = RawLabCoreBackends.xmpImport
                        let inspection = try (backend?.inspectFile(at: url) ?? XmpImportNative.inspect(fileAt: url))
                        switch inspection.report.kind {
                        case .enhancedProfile:
                            let conversion = try (backend?.convertEnhancedProfileFile(at: url) ?? XmpImportNative.convertEnhancedProfile(fileAt: url))
                            let completion = DispatchSemaphore(value: 0)
                            var confirmed = false
                            resolveXmpLookPrompt(url, conversion) { accepted in
                                confirmed = accepted
                                completion.signal()
                            }
                            completion.wait()
                            guard confirmed else { continue }
                            selectedID = try library.importEnhancedProfileXmp(from: url, conversion: conversion).id
                            imported += 1
                        case .parametricPreset:
                            guard inspection.report.presetPayload != nil else {
                                throw XmpImportError.nothingMappable
                            }
                            let completion = DispatchSemaphore(value: 0)
                            var routeToPresets = false
                            resolveXmpParametricPrompt(url, inspection) { accepted in
                                routeToPresets = accepted
                                completion.signal()
                            }
                            completion.wait()
                            if routeToPresets {
                                routedPresetDraft = XmpPresetImportDraft(sourceURL: url, inspection: inspection)
                            }
                            continue
                        case .unknown:
                            throw XmpImportError.nothingMappable
                        }
                        continue
                    }
                    do {
                        selectedID = try library.importLook(from: url).id
                    } catch {
                        if let dcpError = error as? DCPCompilerError,
                           [.missingToneCurve, .automaticBlack].contains(dcpError),
                           let dcpOptionsPrompt {
                            var currentError = dcpError
                            var previousOptions: DCPImportOptions?
                            while true {
                                let completion = DispatchSemaphore(value: 0)
                                var chosen: DCPImportOptions?
                                dcpOptionsPrompt(url, currentError) { value in
                                    chosen = value
                                    completion.signal()
                                }
                                completion.wait()
                                guard let chosen else { continue lookURL }
                                let options = DCPImportOptions(
                                    toneCurveJSON: chosen.toneCurveJSON ?? previousOptions?.toneCurveJSON,
                                    omitAutomaticBlack: chosen.omitAutomaticBlack || previousOptions?.omitAutomaticBlack == true)
                                do {
                                    selectedID = try library.importLook(from: url, dcpOptions: options).id
                                    break
                                } catch let nextError as DCPCompilerError
                                            where [.missingToneCurve, .automaticBlack].contains(nextError) && nextError != currentError {
                                    currentError = nextError
                                    previousOptions = options
                                }
                            }
                        } else {
                            guard (error as? LookLibraryError)?.needsCompatibility == true else { throw error }
                            guard let draft = try LUTCompatibility.inspect(url) else { throw error }
                            let completion = DispatchSemaphore(value: 0)
                            var confirmed: LUTCompatibility?
                            DispatchQueue.main.async {
                                LUTCompatibilityDialog.present(source: url, draft: draft, photo: previewPhoto) { value in
                                    confirmed = value
                                    completion.signal()
                                }
                            }
                            completion.wait()
                            guard let confirmed else { continue }
                            selectedID = try library.importLook(from: url, compatibility: confirmed).id
                        }
                    }
                    imported += 1
                } catch {
                    failures.append(L10n.format("%@：%@", url.lastPathComponent, error.localizedDescription))
                }
            }
            let report = failures.isEmpty ? nil :
                L10n.format("已导入 %@ 个外观，%@ 个文件导入失败：\n", String(describing: imported), String(describing: failures.count)) + failures.joined(separator: "\n")
            return (selectedID, report)
        } onFinished: { [weak self] in
            if let draft = routedPresetDraft {
                self?.openXmpPresetImport(draft)
            }
        }
    }

    func openXmpPresetImport(_ draft: XmpPresetImportDraft) {
        pendingXmpPresetImport = draft
        if adjustmentSheet == nil {
            requestAdjustmentSheet(.presets)
        }
    }

    private func defaultXmpLookPrompt() -> MacXmpLookPrompt {
        { source, conversion, finish in
            DispatchQueue.main.async {
                XmpLookImportDialog.presentEnhancedProfile(source: source, conversion: conversion, finish: finish)
            }
        }
    }

    private func defaultXmpParametricRoutePrompt() -> MacXmpParametricRoutePrompt {
        { source, inspection, finish in
            DispatchQueue.main.async {
                XmpLookImportDialog.presentParametricRouting(source: source, inspection: inspection, finish: finish)
            }
        }
    }

    private func dcpOptionsPrompt() -> MacDCPOptionsPrompt {
        { source, reason, finish in
            DispatchQueue.main.async {
                DCPImportOptionsDialog.present(source: source, reason: reason, finish: finish)
            }
        }
    }

    func renameLook(id: String, name: String) {
        changeLookLibrary { try $0.rename(id: id, to: name); return (nil, nil) }
    }

    func removeLook(id: String) {
        changeLookLibrary { try $0.remove(id: id); return (nil, nil) }
    }

    func removeUnreadableLook(_ look: LookLibrary.UnreadableLook) {
        changeLookLibrary { try $0.remove(look); return (nil, nil) }
    }

    func renameLookPanel(_ film: Film) {
        guard let id = film.managedID, !lookLibraryBusy, !exporting else { return }
        let alert = NSAlert()
        alert.messageText = L10n.text("重命名外观")
        alert.addButton(withTitle: L10n.text("保存"))
        alert.addButton(withTitle: L10n.text("取消"))
        let field = NSTextField(string: film.name)
        field.frame = NSRect(x: 0, y: 0, width: 320, height: 24)
        alert.accessoryView = field
        alert.window.initialFirstResponder = field
        if alert.runModal() == .alertFirstButtonReturn { renameLook(id: id, name: field.stringValue) }
    }

    func removeLookPanel(_ film: Film) {
        guard let id = film.managedID, !lookLibraryBusy, !exporting else { return }
        let alert = NSAlert()
        alert.messageText = L10n.format("移除“%@”？", String(describing: film.name))
        alert.informativeText = L10n.text("将移除 RawLab 保存的外观副本，原始文件不会被删除。")
        alert.addButton(withTitle: L10n.text("移除"))
        alert.addButton(withTitle: L10n.text("取消"))
        if alert.runModal() == .alertFirstButtonReturn { removeLook(id: id) }
    }

    private func changeLookLibrary(
        _ operation: @escaping (LookLibrary) throws -> (selectedID: String?, report: String?),
        onFinished: (() -> Void)? = nil
    ) {
        guard !lookLibraryBusy, !exporting else { return }
        guard let library = lookLibrary else { error = LookLibraryError.invalidRegistry.localizedDescription; return }
        lookLibraryBusy = true
        lookImportReport = nil
        let source = sourceRevision, revision = editRevision
        // 与渲染共用串行队列，移除外观时不会删除正在读取的文件。
        queue.async { [weak self] in
            do {
                let previousLooks = Dictionary(uniqueKeysWithValues: library.looks.map { ($0.id, library.url(for: $0)) })
                let change = try operation(library)
                let currentLooks = Dictionary(uniqueKeysWithValues: library.looks.map { ($0.id, library.url(for: $0)) })
                let invalidatedLookIDs = Set(previousLooks.compactMap { id, url in
                    currentLooks[id] == url ? nil : id
                })
                let updated = library.looks.map { Film(name: $0.name, url: library.url(for: $0), managedID: $0.id, colorNotice: $0.colorNotice, isCompatibility: $0.isCompatibility) }
                let unreadable = library.unreadableLooks
                let filmScan = invalidatedLookIDs.isEmpty ? nil : self?.editStore?.scanPathsReferencingFilms(invalidatedLookIDs)
                DispatchQueue.main.async {
                    guard let self else { return }
                    self.unreadableLooks = unreadable
                    if let filmScan {
                        self.applyFilmInvalidationScan(filmScan, forLookIDs: invalidatedLookIDs)
                    } else if !invalidatedLookIDs.isEmpty {
                        self.invalidateEditedThumbnails(forLookIDs: invalidatedLookIDs)
                    }
                    self.films = self.films.filter { $0.managedID == nil } + updated
                    self.pruneRecentLooks()
                    self.lookLibraryBusy = false
                    self.error = nil
                    if let selectedID = change.selectedID, self.sourceRevision == source, self.editRevision == revision {
                        self.selectedFilmID = selectedID
                    }
                    else if !self.selectedFilmID.isEmpty && !self.films.contains(where: { $0.id == self.selectedFilmID }) {
                        if let file = self.file { self.invalidateEditedThumbnail(for: file) }
                        self.schedule()
                    }
                    self.lookImportReport = change.report
                    onFinished?()
                }
            } catch {
                DispatchQueue.main.async {
                    guard let self else { return }
                    self.lookLibraryBusy = false
                    self.error = error.localizedDescription
                    if !self.selectedFilmID.isEmpty && !self.films.contains(where: { $0.id == self.selectedFilmID }),
                       let file = self.file {
                        self.invalidateEditedThumbnail(for: file)
                    }
                }
            }
        }
    }

    func export(png: Bool) {
        export(format: png ? .png : .jpeg)
    }

    func export(format: ExportFormat) {
        guard canExport, let file else { return }
        let panel = NSSavePanel()
        panel.allowedContentTypes = [format.contentType]
        let lookName = settings.masterRecipe?.title ?? selectedFilm?.name ?? "neutral"
        panel.nameFieldStringValue = file.deletingPathExtension().lastPathComponent + "-" +
            lookName + "." + format.suffix
        let showJpegQuality = format.supportsJpegQuality
        let showSizeEstimate = format.supportsJpegSizeEstimation
        let showSharpening = format != .renderedDNG
        let showTiffCompression = format == .tiff
        let showColorSpace = !settings.isHDREditing && format.supportsExportColorSpace
        let showPrivacyOptions = format != .renderedDNG
        let accessoryHeight = 110
            + (showJpegQuality ? (showSizeEstimate ? 104 : 84) : 0)
            + (showSharpening ? 58 : 0)
            + (showTiffCompression ? 58 : 0)
            + (showColorSpace ? 54 : 0)
            + (showPrivacyOptions ? 102 : 0)
        let sizePicker = NSHostingView(
            rootView: ExportSizeAccessory(
                model: self,
                format: format,
                showOutputSharpening: showSharpening,
                showTiffCompression: showTiffCompression,
                showColorSpace: showColorSpace,
                showPrivacyOptions: showPrivacyOptions
            ).padding(12).frame(width: 360)
        )
        sizePicker.frame = NSRect(x: 0, y: 0, width: 360, height: accessoryHeight)
        panel.accessoryView = sizePicker
        defer { clearExportSizeEstimate() }
        guard panel.runModal() == .OK, let output = panel.url else { return }
        export(to: output,format:format)
    }

    func export(to output: URL,format: ExportFormat? = nil) {
        guard canExport, let file else { return }
        exporting = true
        let settings = settings, lut = settings.masterRecipe?.lutURL(forSettingsVersion: settings.recipeSettingsVersion) ?? selectedFilm?.url, longEdge = exportLongEdge
        let resolvedFormat = format ?? ExportFormat.forOutput(output)
        let sharpening: OutputSharpening = resolvedFormat == .renderedDNG ? .off : exportOutputSharpening
        let compression: TiffCompression = resolvedFormat == .tiff ? exportTiffCompression : .deflate
        let colorSpace: ExportColorSpace = (!settings.isHDREditing && resolvedFormat.supportsExportColorSpace) ? exportColorSpace : .sRGB
        let jpegQuality = resolvedFormat.supportsJpegQuality ? ExportJPEGQuality.clamped(exportJpegQuality) : ExportJPEGQuality.defaultQuality
        let includeLocation = resolvedFormat != .renderedDNG && exportIncludeLocation
        let includeSerialNumbers = resolvedFormat != .renderedDNG && exportIncludeSerialNumbers
        let generation = aiGeneration
        let readerLease = aiModelAccessTracker.beginReader()
        queue.async { [weak self] in
            defer { readerLease.end() }
            guard let self else { return }
            do {
                let activeEngine = try self.ensureEngine()
                _ = try activeEngine.render(file, settings: settings, lut: lut, edge: nil, output: output,
                                            interactive: false, exportLongEdge: longEdge, exportFormat: format,
                                            outputSharpening: sharpening, tiffCompression: compression,
                                            exportColorSpace: colorSpace,
                                            jpegQuality: jpegQuality,
                                            includeLocation: includeLocation,
                                            includeSerialNumbers: includeSerialNumbers)
                DispatchQueue.main.async {
                    DiagnosticCenter.recordBreadcrumb(
                        category: "export",
                        stage: "exportCompleted",
                        message: "Single photo export succeeded",
                        context: ["format": resolvedFormat.suffix]
                    )
                    self.exporting = false; self.statusState = .exported(output.lastPathComponent)
                    self.onUsage(.exportCompleted)
                }
            } catch {
                DispatchQueue.main.async {
                    DiagnosticCenter.appErrorDiagnostics.record(
                        error as NSError,
                        operation: .photoExport,
                        stage: "exportFile",
                        context: ["format": resolvedFormat.suffix]
                    )
                    self.exporting = false
                    self.error = error.localizedDescription
                    if self.file == file, self.settings == settings, self.aiGeneration == generation {
                        self.handleAIFailure(error)
                    }
                }
            }
        }
    }
}
